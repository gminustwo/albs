// The Legend of Zelda: A Link Between Worlds on one screen: the top screen's picture fills the window at the view's
// aspect, and the touch screen is never shown as such. What it holds is drawn again into the top screen from its own
// draws (pica.c's overlay, which this decides on): its menus (the file select, Items, Gear, its dialogs) in the middle
// of the view while they are open, and in play, on a button (the 3DS's ZL: the pad's Back, the keyboard's M), the whole
// touch screen (the map, the pins, Gear and Items) pulled up over the view. A pointer moved by the right stick (or the
// mouse) touches anything shown there: no touch-only function is out of reach.
//
// The runtime's interface is msr2ds's compositor's (albw.h): the view's layout and squeeze, the pad's menus layout, and
// the touch screen's hooks.
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <chrono>
#include <mutex>
#include <string>
#include <vector>
#include "albw.h"
#include "albw/presentation.h"
#include "albw/cheats.h"
#include "cpu.h"
#include "coop_net.h"

extern "C" int albw_overlay_visible(void);   // overlay_host.cpp
extern "C" void albw_minimap_switch(void);   // overlay_host.cpp: the minimap on or off, the setting saved
extern "C" void input_sticks(int* lx, int* ly, int* rx, int* ry);   // input.c: the pad's sticks (-32768..32767, up +)
extern "C" unsigned albw_state_loads(void);   // state.c: the save states loaded so far
extern "C" uint32_t k_region_state(uint32_t addr);   // kernel.c: 0 outside the game's memory

namespace P = ALBW::Presentation;

namespace {

void ApplyCheats();   // (the CHEATS tab's, below: each presented frame)
bool Dimmed();       // (the touch screen dimmed by the game: its dialogs and cutscenes; below)
void OverlayPlace(float place[4]);         // (the touch screen's menu's place in the top screen's buffer; below)
float StripShift(const float place[4]);    // (the Items and Gear screens' Close bar moved along, buffer pixels; below)
constexpr float kStripTop = 200.f;         // (that bar and its text: below this touch-screen line)
bool BellMoved();                          // (the map's bell beside the touch screen; below)
bool MapRowHidden();                       // (the map's own row of buttons left out; below)
bool HudLayoutNow();                       // (in play, or a menu of play's on the touch screen; below)
bool SkipShown();                          // (a cutscene's Skip button; below)
// The map pulled up in play: its bottom row (Irene's bell, Gear, Items: plates from touch-screen line 205 down) is not
// drawn, and the bell's picture goes beside the touch screen's upper right in a ring of its own, where touching it
// touches the bell (2026-12-10, the user's zelda3.png); Gear and Items keep LT and RT (LB and RB with the map up)
constexpr uint32_t kBell = 0x967a08bb;
constexpr float kRowTop = 205.f, kBellX = 343.f, kBellY = 34.f, kBellR = 22.f, kBellFromX = 29.f, kBellFromY = 227.f;

double Seconds() {
    using namespace std::chrono;
    return duration<double>(steady_clock::now().time_since_epoch()).count();
}

// ---- the scene, from the files the game loads (layered_fs.cpp): logged as the player moves ----
std::mutex scene_lock;
std::string scene_name;
std::atomic<int> scene_kind{ALBW_SCENE_BOOT};
// What the player is at, for Discord Rich Presence (albw_presence, below): the title and the file select have an area of
// the game's behind them (the Sanctuary's), where nobody plays yet
enum Phase { PhaseTitle, PhaseFiles, PhaseGame };
std::atomic<int> phase{PhaseTitle};

// ---- the view ----
float view_aspect = 0.f;   // the view's aspect, easing to the wanted one; 0: not yet
double last_now = 0.0;

// The view's aspect for a window: with widescreen, the window's own between 16:10 and 32:9 (ultrawide and 16:10 as the
// settings allow, else 16:9); in 4:3 mode 4:3; without either, the 3DS's 5:3.
// The new game's opening (Demo1, Link's nightmare): its red smoke is one backdrop made for the 3DS's view and a margin,
// and in a view wider than 16:9 it ended in a straight edge at the right (2026-12-09, the user's clip at 42 s). There the
// view is at most 16:9 (albw_scene_note).
std::atomic<bool> scene_narrow{false};
// Octoball Derby's batting (BattingNow below, each presented frame): the game's own framing and its own places for the HUD
std::atomic<bool> batting{false};

float ViewAspectWanted(float ww, float wh) {
    if (P::aspect_4_3.load(std::memory_order_relaxed)) return P::FourThreeAspect;
    if (!P::widescreen.load(std::memory_order_relaxed)) return P::NativeAspect;
    if (wh <= 0.f) return P::WideAspect;
    const float lo = P::fill_16_10.load(std::memory_order_relaxed) ? P::TallAspect : P::WideAspect;
    const float hi = P::ultrawide.load(std::memory_order_relaxed) && !scene_narrow.load(std::memory_order_relaxed) ? P::UltraAspect : P::WideAspect;
    return std::clamp(ww / wh, lo, hi);
}

void Layout(float ww, float wh, float top[4]) {
    const float aspect = P::view_aspect.load(std::memory_order_relaxed);
    float w = ww, h = std::floor(ww / aspect);
    if (h > wh) { h = wh; w = std::floor(wh * aspect); }
    top[0] = std::floor((ww - w) / 2);
    top[1] = std::floor((wh - h) / 2);
    top[2] = w;
    top[3] = h;
}
float last_top[4];   // the view's place in the window as last laid out (albw_panel_touch)

// ---- the touch screen's frame, told by the textures it draws with (pica.c tex_key: their content, the same for every
// player and session; PWR_ALBW_OVSIG=1 logs a frame's keys as they change) ----
std::mutex keys_lock;
uint32_t frame_keys[64];
int frame_key_count;
bool frame_covered;   // (solid black over all of it, drawn last: pica.c pica_touch_cover_draw)

// In play the touch screen holds the map in its scroll (its frame's pieces), the rupees, the pins, the zoom, the B
// button's slot and the Gear and Items buttons. Its scroll's pieces are drawn there only.
constexpr uint32_t kPlayKeys[] = {0x3625a3c8, 0x03059b48, 0x063ed1f0, 0x4fe11039, 0x839b75b6, 0x9d6a02b8};
// ...and in a dungeon, instead of the scroll, the dungeon's map and its floors in a stone window (the game's layout
// Gm_MainSystemDungeonMapB, one for every dungeon and boss's room; its texture DungeonMapBase_00, 256x256 ETC1A4, in no
// other screen's layouts, the same in the European release). Not known as play's, it was taken for a menu and stayed
// over the view from the dungeon's door on (2026-12-11, the user's state in the House of Gales)
constexpr uint32_t kDungeonMap = 0xeafc8b52;
// The title's: its backdrop and "Press A" in the game's font (the text alone shown in the view, below the logo: the
// title's prompt, below)
constexpr uint32_t kTitleBackdrop = 0xe23c07a2, kFont = 0x7a9729cc, kFontJapan = 0xda019ec5, kFurigana = 0x95a18b9a;
// (the Japanese game's font is a sheet of its own, and the small kana over its kanji another)
constexpr bool IsFont(uint32_t key) { return key == kFont || key == kFontJapan || key == kFurigana; }
// The story told in paintings (the title left alone, Demo10: "There is a legend oft told in Hyrule Kingdom."): the painting
// on the top screen, its text alone on a dark canvas on the touch screen (the text's card in the view: the intro, below)
constexpr uint32_t kStoryCanvas = 0x41fec81d;
// A plain fill over the whole touch screen (an 8x8 I4 texture): in the cutscenes, alone, the touch screen black (the
// new game's opening, 2026-12-09: a black box over the middle of the view)
constexpr uint32_t kBlankFill = 0xdc38d7a7;

// Play with nothing on the touch screen to use (FrameGame): not a menu, though it is none of play's screens either.
// - Octoball Derby's (the game's layout Gm_StadiumB, its only one on the touch screen): a card that says what the stick does
//   ("Stance"; its picture SlidePadCaption, 64x128 ETC1A4, in no other layout: its key as the game loads it, either way
//   round), up for the whole minigame. Taken for a menu, it covered the view (2026-12-12, issue #7). Now it is a small hint in
//   the view's corner (CardShown, below).
// - a screen painted over in solid black with something left under it: the cucco minigame's, whose map's marker of Link is
//   still drawn first. Taken for a menu, the black covered the view (2026-12-12, the user's state).
constexpr uint32_t kStanceCard[2] = {0x823d81bf, 0x1ab1c1bf}, kFilePlate = 0xe165542a;
constexpr uint32_t kCardFrame[4] = {0x9c4ee7b0, 0x320323c9, 0xea979e4a, 0xf1bae89e};

enum Frame { FrameNone, FramePlay, FrameTitle, FrameMenu, FrameStory, FrameGame };
Frame FrameKind() {
    std::lock_guard<std::mutex> g(keys_lock);
    if (frame_key_count <= 0) return FrameNone;
    int play = 0, other = 0, blank = 0, story = 0;
    bool card = false, files = false;
    for (int i = 0; i < frame_key_count; i++) {
        const uint32_t k = frame_keys[i];
        bool known = false;
        if (k == kDungeonMap) return FramePlay;
        for (uint32_t p : kPlayKeys) if (p == k) { play++; known = true; }
        if (k == kBlankFill) { blank++; known = true; }
        if (k == kStoryCanvas) { story++; known = true; }
        card |= k == kStanceCard[0] || k == kStanceCard[1];
        files |= k == kFilePlate;
        if (!known && k != kTitleBackdrop && !IsFont(k)) other++;
    }
    if (play >= 3) return FramePlay;
    if (blank == frame_key_count) return FrameNone;   // (nothing shown there)
    if (!other) return story ? FrameStory : FrameTitle;
    if (card) return FrameGame;
    if (frame_covered) return files ? FrameNone : FrameGame;   // (the file select faded out: not play)
    return FrameMenu;
}
// Octoball Derby's card, up in the view for the first seconds of a turn at bat, then slid out past its top (on the touch
// screen it stays up the whole time). How far in it is, 0 out to 1.
constexpr double kCardFor = 8.0, kCardSlide = .35;
double CardIn() {
    static std::mutex lock;
    static double since = -1.0, seen = -100.0;
    if (P::original.load(std::memory_order_relaxed) || FrameKind() != FrameGame) return 0.0;
    {
        std::lock_guard<std::mutex> g(keys_lock);
        if (frame_covered) return 0.0;
    }
    std::lock_guard<std::mutex> g(lock);
    const double now = Seconds();
    if (now - seen > 1.0) since = now;   // (a new turn)
    seen = now;
    const double out = std::clamp((now - since - kCardFor) / kCardSlide, 0.0, 1.0);
    return 1.0 - out * out;
}
bool CardShown() { return CardIn() > 0.0; }

// ---- the map: the touch screen in play, pulled up over the view ----
std::atomic<bool> map_panel{false};
bool MapPanelShown() { return map_panel.load(std::memory_order_relaxed) && FrameKind() == FramePlay; }

// ---- the pointer: touch-screen pixels (x across 320, y down 240), shown while moved lately ----
std::atomic<float> pointer_x{160.f}, pointer_y{120.f};
std::atomic<double> pointer_moved{-100.0};
std::atomic<bool> pointer_down{false};
bool OverlayShown();
bool ItemGoingIn();   // (below: the game's own Items board as an item goes in)
bool PointerShown() { return OverlayShown() && (Seconds() - pointer_moved.load(std::memory_order_relaxed) < 4.0 || pointer_down.load()); }

}  // namespace

// ---- the scene (layered_fs.cpp, as the game reads a file whole) ----
// An area's stage file read whole (layered_fs.cpp): World/Byaml/<area>_stage.byaml. The log says where the player went,
// by the game's own area names (FieldDark18: Lorule's field, its area 18) and what they are.
namespace {
const char* AreaKind(const std::string& n) {
    static const struct { const char* prefix; const char* what; } kinds[] = {
        {"FieldLight", "Hyrule"}, {"FieldDark", "Lorule"}, {"IndoorLight", "a house in Hyrule"}, {"IndoorDark", "a house in Lorule"},
        {"CaveLight", "a cave in Hyrule"}, {"CaveDark", "a cave in Lorule"}, {"AttractionLight", "a minigame in Hyrule"},
        {"AttractionDark", "a minigame in Lorule"}, {"CrossBattle", "a StreetPass battle"}, {"Demo", "a cutscene"},
        {"DungeonEast", "Eastern Palace"}, {"DungeonWind", "House of Gales"}, {"DungeonHera", "Tower of Hera"},
        {"DungeonCastle", "Hyrule Castle"}, {"DungeonDark", "Dark Palace"}, {"DungeonWater", "Swamp Palace"},
        {"DungeonDokuro", "Skull Woods"}, {"DungeonHagure", "Thieves' Hideout"}, {"DungeonKame", "Turtle Rock"},
        {"DungeonSand", "Desert Palace"}, {"DungeonIce", "Ice Ruins"}, {"DungeonGanon", "Lorule Castle"},
        {"DungeonBoss", "a boss's room"}, {"EnemyAttackL", "Treacherous Tower (Advanced)"},
        {"EnemyAttackM", "Treacherous Tower (Intermediate)"}, {"EnemyAttackS", "Treacherous Tower (Beginner)"}};
    for (const auto& k : kinds) if (n.rfind(k.prefix, 0) == 0) return k.what;
    return "an area";
}
}  // namespace
extern "C" void albw_scene_note(const char* path) {
    static const char kStages[] = "World/Byaml/", kTail[] = "_stage.byaml";
    if (path && *path == '/') path++;
    if (!path || std::strncmp(path, kStages, sizeof kStages - 1)) return;
    std::string name = path + sizeof kStages - 1;
    if (name.size() <= sizeof kTail - 1 || name.compare(name.size() - (sizeof kTail - 1), sizeof kTail - 1, kTail)) return;
    name.resize(name.size() - (sizeof kTail - 1));
    std::lock_guard<std::mutex> guard(scene_lock);
    if (name != scene_name) {
        std::fprintf(stderr, "[state] area: %s (%s)\n", name.c_str(), AreaKind(name));
        scene_name = name;
    }
    int files = PhaseFiles;
    phase.compare_exchange_strong(files, PhaseGame);   // (a file chosen: its area loads)
    scene_kind.store(name.rfind("Demo", 0) == 0 ? ALBW_SCENE_DEMO : ALBW_SCENE_COURSE, std::memory_order_relaxed);
    scene_narrow.store(name == "Demo1", std::memory_order_relaxed);
}
extern "C" int albw_scene(void) { return scene_kind.load(std::memory_order_relaxed); }
extern "C" int albw_scene_name(char* out, int size) {
    std::lock_guard<std::mutex> guard(scene_lock);
    if (size > 0) std::snprintf(out, static_cast<size_t>(size), "%s", scene_name.c_str());
    return static_cast<int>(scene_name.size());
}

// ---- Discord Rich Presence's two lines (discord.cpp, every 2 s on the main thread) ----
// Where Link is comes from the game's scene manager, not from the stage read last (albw_scene_note): a save state changes
// the area without reading its stage.
namespace {
constexpr uint32_t kSceneMgr = 0x00709DF8u;             // *: +0x18 s8 the course, +0x1C s32 its area, from 0 (neighbours.cpp)
constexpr const char* kCourses[] = {                    // in the game's order (its course names, at 0x120398)
    "Exploring Hyrule", "Exploring Lorule",             // FieldLight, FieldDark
    "In a house in Hyrule", "In a house in Lorule",     // IndoorLight, IndoorDark
    "In a cave in Hyrule", "In a cave in Lorule",       // CaveLight, CaveDark
    nullptr, "In a StreetPass battle", "Watching a cutscene",                              // Dummy7, CrossBattle, Demo
    "In the Eastern Palace", "In the House of Gales", "In the Tower of Hera",              // DungeonEast, Wind, Hera
    "In Hyrule Castle", "In the Dark Palace", "In the Swamp Palace", "In Skull Woods",     // DungeonCastle, Dark, Water, Dokuro
    "In the Thieves' Hideout", "In the Ice Ruins", "In the Desert Palace", "In Turtle Rock",   // DungeonHagure, Ice, Sand, Kame
    "In Lorule Castle", "In the Throne Room",           // DungeonGanon, DungeonBoss
    "Playing a minigame in Hyrule", "Playing a minigame in Lorule",                        // AttractionLight, AttractionDark
    "In the Treacherous Tower", "In the Treacherous Tower", "In the Treacherous Tower",    // EnemyAttackS, M, L
};
constexpr const char* kTowers[] = {"Beginner", "Intermediate", "Advanced"};
bool AreaNow(int* course, int* number) {   // (the area's number from 1, as in its name)
    const uint32_t sm_at = albw_addr(kSceneMgr);
    const uint32_t sm = sm_at && k_region_state(sm_at) ? rd32(sm_at) : 0;
    if (sm < 0x00100000u || !k_region_state(sm) || !k_region_state(sm + 0x1F)) return false;
    *course = static_cast<int8_t>(g_mem[sm + 0x18]);
    *number = static_cast<int32_t>(rd32(sm + 0x1C)) + 1;
    return true;
}
// A fissure's crossing (pica_sw.c: its swirl's curved layer about the camera, seen this picture): the time it was last seen
std::atomic<double> crossing_at{-10.0};
// Octoball Derby's batting (FieldDark38, seen from behind the batter): the game's own framing, no camera zoom. Zoomed out, the
// view reached past the top of its sky, where nothing is drawn: the touch screen's wood, drawn in the same buffer, showed
// there (2026-12-12, the user's state: a dark slab over the castle, at a zoom of 0.6)
bool BattingNow() {
    int course = 0, number = 0;
    return AreaNow(&course, &number) && course == 1 && number == 38;
}
// The overworld areas that hold a place the game names on its map (LocationNameUpper in World/Byaml/Field*_stage.byaml)
struct Landmark { int course, number; const char* near_to; };
constexpr Landmark kLandmarks[] = {
    {0, 3, "Near Death Mountain"}, {0, 11, "Near the Sanctuary"}, {0, 14, "Near the Witch's House"},
    {0, 16, "Near Kakariko Village"}, {0, 18, "Near Hyrule Castle"}, {0, 20, "Near the Eastern Palace"},
    {0, 27, "Near Link's house"}, {0, 31, "Near the Desert Palace"}, {0, 35, "Near the House of Gales"},
    {1, 1, "Near Skull Woods"}, {1, 3, "Near the Treacherous Tower"}, {1, 4, "Near Death Mountain"},
    {1, 5, "Near the Ice Ruins"}, {1, 12, "Near the Graveyard"}, {1, 16, "Near Thieves' Town"},
    {1, 18, "Near Lorule Castle"}, {1, 20, "Near the Dark Palace"}, {1, 21, "Near the Blacksmith"},
    {1, 27, "Near the Vacant House"}, {1, 31, "Near Misery Mire"}, {1, 33, "Near the Swamp Palace"},
    {1, 35, "Near Turtle Rock"},
};
}  // namespace
// pica_sw.c: a fissure's swirl drawn this picture
// coop.cpp: a fissure is being crossed (its swirl fills the view: no names over it)
extern "C" int albw_crossing_now(void) { return Seconds() - crossing_at.load(std::memory_order_relaxed) < .5; }
extern "C" void albw_crossing_note(void) { crossing_at.store(Seconds(), std::memory_order_relaxed); }
// an area in words: a course's ("In the Eastern Palace"), or the place it is near in the overworld
extern "C" void albw_area_name(int course, int number, char* out, int size) {
    constexpr int kCount = static_cast<int>(sizeof kCourses / sizeof *kCourses);
    const char* name = course >= 0 && course < kCount && kCourses[course] ? kCourses[course] : "Playing";
    for (const auto& l : kLandmarks) if (l.course == course && l.number == number) name = l.near_to;
    std::snprintf(out, static_cast<size_t>(size), "%s%s", name, course == 0 && std::strncmp(name, "Near", 4) == 0 ? ", Hyrule"
                  : course == 1 && std::strncmp(name, "Near", 4) == 0 ? ", Lorule" : "");
}
extern "C" void albw_presence(char* details, int details_size, char* state, int state_size) {
    const char* first = "Playing";   // (no area known: never seen)
    const char* second = "";
    const int at = phase.load(std::memory_order_relaxed);
    if (at == PhaseTitle) first = "On the title screen";
    else if (at == PhaseFiles) first = "Choosing a file";
    else {
        int course = 0, number = 0;
        if (AreaNow(&course, &number)) {
            constexpr int kCount = static_cast<int>(sizeof kCourses / sizeof *kCourses), kTower = kCount - 3;
            if (course >= 0 && course < kCount && kCourses[course]) first = kCourses[course];
            if (course >= kTower && course < kCount) second = kTowers[course - kTower];
            for (const auto& l : kLandmarks) if (l.course == course && l.number == number) second = l.near_to;
        }
    }
    std::snprintf(details, static_cast<size_t>(details_size), "%s", first);
    std::snprintf(state, static_cast<size_t>(state_size), "%s", second);
}

// ---- the single screen (video.c) ----
extern "C" void albw_single_layout(float ww, float wh, float top[4], float panel[4]) {
    Layout(ww, wh, top);
    panel[0] = panel[1] = panel[2] = panel[3] = 0.f;   // the touch screen is never shown as such
}
extern "C" void albw_set_single(int on) { P::enabled.store(on != 0, std::memory_order_relaxed); }
extern "C" int albw_single(void) { return P::enabled.load(std::memory_order_relaxed); }
extern "C" int albw_panel_visible(void) { return 0; }
// The mouse on the touch screen's menu or map over the view: its place in touch-screen pixels (video.c, single layout),
// through the view's place in the window and the menu's in the top screen's buffer (albw_overlay_place)
extern "C" int albw_overlay_place(float place[4], float* dim);
extern "C" int albw_panel_touch(float mx, float my, float ww, float wh, int* fx, int* fy) {
    (void)ww; (void)wh;
    if (!OverlayShown() || last_top[2] < 1.f || last_top[3] < 1.f) return 0;
    float place[4];
    OverlayPlace(place);
    if (place[2] <= 0.f || place[3] <= 0.f) return 0;
    const float sx = (mx - last_top[0]) / last_top[2] * 400.f, sy = (my - last_top[1]) / last_top[3] * 240.f;   // the top screen's pixels
    const float by = 400.f - sx, bx = 240.f - sy;                                                          // its buffer's (turned)
    const float ty = 240.f - (bx - place[0]) / place[2];
    float tx = 320.f - (by - place[1]) / place[3];
    if (const float dy = StripShift(place); dy != 0.f && ty >= kStripTop) tx = 320.f - (by - place[1] - dy) / place[3];   // (the Close bar, moved)
    if (BellMoved()) {   // (the bell beside the touch screen; its row not drawn, nothing to touch there)
        if (std::hypot(tx - kBellX, ty - kBellY) <= kBellR) {
            *fx = static_cast<int>(kBellFromX);
            *fy = static_cast<int>(kBellFromY);
            return 1;
        }
        if (ty >= kRowTop) return 0;
    }
    if (ty >= kRowTop && MapRowHidden()) return 0;   // (the map's row, not drawn)
    if (tx < 0.f || tx >= 320.f || ty < 0.f || ty >= 240.f) return 0;
    *fx = static_cast<int>(tx);
    *fy = static_cast<int>(ty);
    return 1;
}
// In play: the map not pulled up, no menu over the view, the settings closed (video.c's mouse: nothing to touch)
extern "C" int albw_world_in_play(void) {
    const Frame k = FrameKind();
    return (k == FramePlay || k == FrameGame) && !OverlayShown() && !albw_overlay_visible();
}
extern "C" int albw_beams_held(void) { return 0; }
extern "C" int albw_menu_live(void) { return 0; }

extern "C" void albw_world_scale(float* sx, float* sy) {
    *sx = P::ViewScaleV();   // clip x is the screen's vertical (the 3DS's top screen is turned)
    *sy = P::ViewScale();    // (the camera zoom is the game's own camera's: below, ZoomOut)
}
extern "C" void albw_world_shift(float* ox, float* oy) { *ox = 0.f; *oy = 0.f; }

extern "C" int albw_original(void) { return P::original.load(std::memory_order_relaxed) ? 1 : 0; }   // (3DS mode: video.c's layouts)
extern "C" int albw_wide_culling(void) { return P::wide_culling.load(std::memory_order_relaxed) ? 1 : 0; }   // (the renderer, per draw)
extern "C" float albw_view_floor(void) { return P::ViewFloor(); }   // (the narrowest view at its full height: pica_world_gain)

extern "C" void albw_ui_scale(float* sx, float* sy) {
    *sx = P::ViewScaleV();
    *sy = P::ViewScale();
}

// Each presented frame: the view's aspect eased to the one wanted (~0.3 s), the pad's layout for the scene. Nothing is
// drawn over the top screen here (pica.c draws the touch screen's menus into it).
extern "C" void albw_compose(const uint8_t* bottom, double now_s, unsigned buttons, float ww, float wh, AlbwFrame* out) {
    (void)bottom; (void)buttons;
    const Frame kind = FrameKind();
    {   // the log: where the player is, on each change, after it has held for half a second
        static int shown = -1, pending = -1;
        static double since;
        const int where = kind == FramePlay ? (MapPanelShown() ? 1 : 0) : kind == FrameMenu ? 2 : kind == FrameTitle ? 3 : kind == FrameStory ? 5 : kind == FrameGame ? 6 : 4;
        if (where != pending) { pending = where; since = now_s; }
        if (pending != shown && now_s - since >= .5) {
            static const char* const names[] = {"in play", "in play, the map pulled up", "a menu on the touch screen",
                                                "the title", "elsewhere (nothing on the touch screen)",
                                                "the story in paintings (its text in the view)",
                                                "in play, nothing to use on the touch screen (a minigame)"};
            shown = pending;
            std::fprintf(stderr, "[state] %s\n", names[shown]);
        }
        if (pending == shown) {   // (what the player is at, held as long: albw_presence)
            static unsigned loads = 0;
            if (loads != albw_state_loads()) { loads = albw_state_loads(); phase = PhaseGame; }   // (a state: in the game)
            if (kind == FrameTitle || kind == FrameStory) phase = PhaseTitle;
            else if (kind == FramePlay || kind == FrameGame) phase = PhaseGame;
            else if (kind == FrameMenu) { int title = PhaseTitle; phase.compare_exchange_strong(title, PhaseFiles); }
        }
    }
    ApplyCheats();
    batting = BattingNow();
    const float want = ViewAspectWanted(ww, wh);
    const double dt = last_now > 0.0 ? std::clamp(now_s - last_now, 0.0, 0.1) : 0.0;
    last_now = now_s;
    if (view_aspect <= 0.f || dt <= 0.0) view_aspect = want;
    else if (view_aspect != want) {
        const float step = static_cast<float>(dt / 0.3) * std::fabs(want - view_aspect) + 0.002f;
        view_aspect = view_aspect < want ? std::min(want, view_aspect + step) : std::max(want, view_aspect - step);
    }
    P::view_aspect.store(view_aspect, std::memory_order_relaxed);
    {   // the camera zoom (DISPLAY's Camera zoom): in play and through play's menus on the touch screen (Items, Gear, the
        // map's), eased (~0.3 s); the game's own framing in cutscenes, the title and the file select. (Back to the
        // game's framing as a menu opened and out again as it closed, the game behind them zoomed in and out: a
        // "heartbeat", 2026-12-10, the user.) Through a fissure's crossing (its swirl about the camera: pica_sw.c, which
        // notes it each picture) the game's own framing at once: zoomed out, the swirl's pieces the port does not size
        // back (its curved layers it does) were drawn smaller than the rest, a pattern of boxes over the view as the swirl
        // took over the room (2026-12-16, the user's clip at 0:41 and state, 21:9 at zoom 0.6); at the game's own
        // framing it goes over smoothly. Eased back out after it.
        const bool crossing = Seconds() - crossing_at.load(std::memory_order_relaxed) < .5;
        const bool zoomed = (kind == FramePlay || HudLayoutNow()) && !SkipShown() && !batting.load(std::memory_order_relaxed) && !P::original.load(std::memory_order_relaxed) && !crossing;
        const float want_zoom = zoomed ? std::clamp(P::zoom.load(std::memory_order_relaxed), .5f, 2.f) : 1.f;
        static float zoom = 1.f;
        static bool was_crossing = false;
        if (crossing != was_crossing) { was_crossing = crossing; std::fprintf(stderr, "[state] %s\n", crossing ? "a fissure's crossing: the camera zoom at the game's own" : "the fissure's crossing over"); }
        zoom = dt > 0.0 && !crossing ? zoom + (want_zoom - zoom) * (1.f - std::exp(-8.f * static_cast<float>(dt))) : want_zoom;
        if (std::fabs(want_zoom - zoom) < .001f) zoom = want_zoom;
        static float told = 1.f;
        if (zoom == want_zoom && std::fabs(zoom - told) > .001f) { told = zoom; std::fprintf(stderr, "[settings] camera zoom %.2f%s\n", zoom, zoomed ? "" : " (out of play: the game's own)"); }
        P::world_zoom.store(zoom, std::memory_order_relaxed);
    }
    // the pad's layout: an Xbox or PlayStation pad chooses with its bottom face button where the game waits for a
    // choice (the title, the files, the menus on the touch screen, its dialogs and cutscenes in play: the game dims its
    // touch screen for them), and plays with the game's layout in play. The button symbols follow the menus' layout in
    // the menus only: a dialog over play names play's buttons ("Swing it with (B)": the sword is play's B, a PlayStation
    // pad's Cross; it showed Circle, the menus' back, 2026-12-10, the user at Dampe's)
    const bool play = kind == FramePlay || kind == FrameGame;
    const int menu = !play || OverlayShown() || Dimmed();
    albw_buttons_state(menu, (!play && !ItemGoingIn()) || OverlayShown());
    float top[4];
    Layout(ww, wh, top);
    std::memcpy(last_top, top, sizeof top);
    out->top[0] = top[0]; out->top[1] = top[1]; out->top[2] = top[2]; out->top[3] = top[3];
    out->panel[0] = out->panel[1] = out->panel[2] = out->panel[3] = 0.f;
    out->quads = nullptr;
    out->count = 0;
}

// ---- the touch screen's hooks of msr2ds's compositor: nothing here ----
extern "C" void albw_bottom_frame(void) {}
extern "C" int albw_skip_bottom_draw(int) { return 0; }
extern "C" void albw_trigger(int) {}
extern "C" void albw_trigger_hold(int, int) {}
extern "C" int albw_touch_active(void) { return 0; }
extern "C" void albw_touch_toggle(void) {}
extern "C" void albw_touch_step(int, int) {}
extern "C" void albw_touch_finger(int) {}
extern "C" void albw_touch_close(void) {}
// Each frame (video.c): the settings keep the game's input while they show and until every button and the stick are
// let go after they close (overlay.cpp SetVisible), so the button that closed them goes no further.
extern "C" void albw_touch_frame(float, float, int any_held) {
    if (P::block_game_input.load(std::memory_order_relaxed) && !any_held && !albw_overlay_visible()) {
        P::block_game_input = false;
        std::fprintf(stderr, "[input] the game has the controls again (the settings closed, nothing held)\n");
    }
}
extern "C" int albw_input_blocked(void) { return P::block_game_input.load(std::memory_order_relaxed); }
extern "C" int albw_station_map(void) { return 0; }
extern "C" unsigned albw_gui_atlas(int, const uint8_t**, uint32_t*, uint32_t*) { return 0; }

// ---- the touch screen's menu drawn on the top screen (pica.c sets it each frame it draws one) ----
namespace { std::atomic<int> overlay_menu{0}; }
extern "C" void albw_overlay_menu_set(int on) { overlay_menu.store(on, std::memory_order_relaxed); }
extern "C" int albw_overlay_menu_shown(void) { return overlay_menu.load(std::memory_order_relaxed); }
namespace {
// (the title's prompt, the story's text and a minigame's hint are drawn the same way, but there is nothing on them to touch:
// no pointer, the mouse touches nothing)
bool OverlayShown() {
    if (!overlay_menu.load(std::memory_order_relaxed)) return false;
    const Frame k = FrameKind();
    return k != FrameTitle && k != FrameStory && k != FrameGame;
}
}

// ---- the HUD's edges in a wider view (pica_sw.c pica_top_ui_scale): clip units from the middle, the view's own, or with
// "HUD within 16:9" its middle 16:9's ----
extern "C" void albw_ui_edges(float* ex, float* ey) {
    *ex = 1.f;
    *ey = 1.f;
    const float aspect = P::view_aspect.load(std::memory_order_relaxed);
    if (P::hud_within_16_9.load(std::memory_order_relaxed) && aspect > P::WideAspect) *ey = P::WideAspect / aspect;
}

// pica.c: the touch screen's frame, told by its textures' keys
extern "C" void albw_overlay_textures(const uint32_t* keys, int count, int covered) {
    std::lock_guard<std::mutex> g(keys_lock);
    frame_covered = covered != 0;
    frame_key_count = std::min(count, 64);
    std::memcpy(frame_keys, keys, sizeof(uint32_t) * static_cast<size_t>(frame_key_count));
    static const bool log = std::getenv("PWR_ALBW_FRAMEKEYS") != nullptr;   // (a test: the touch screen's keys when they change)
    if (log) {
        std::vector<uint32_t> now(frame_keys, frame_keys + frame_key_count);
        std::sort(now.begin(), now.end());
        now.erase(std::unique(now.begin(), now.end()), now.end());
        static std::vector<uint32_t> last;
        if (now != last) {
            last = now;
            std::fprintf(stderr, "framekeys:");
            for (const uint32_t k : now) std::fprintf(stderr, " %08x", k);
            std::fputc('\n', stderr);
        }
    }
}

// ---- the touch screen on the top screen (pica.c draws it again from the game's own draws) ----
// Its menus whenever they show (any frame but play's and the title's prompt), and in play the map when pulled up.
// PWR_ALBW_OVERLAY=1 shows it always, =0 never (tests).
extern "C" int albw_overlay_wanted(void) {
    static int force = -2;
    if (force == -2) { const char* e = std::getenv("PWR_ALBW_OVERLAY"); force = e ? std::atoi(e) : -1; }
    if (force >= 0) return force;
    if (P::original.load(std::memory_order_relaxed)) return 0;   // (3DS mode: the touch screen is shown)
    switch (FrameKind()) {
    case FrameMenu: return ItemGoingIn() ? 0 : 1;
    case FrameTitle: case FrameStory: return 1;   // (its prompt, its text alone: albw_overlay_hidden_texture)
    case FramePlay: return MapPanelShown() ? 1 : 0;
    case FrameGame: return CardShown() ? 1 : 0;
    default: return 0;
    }
}
extern "C" int albw_overlay_menu_texture(uint32_t) { return 0; }
// ---- the title's prompt ----
// The title's "Press A" (the game's own text, in its font, with the pad's button in it: font_glyphs.cpp) is the only thing
// on the touch screen at the title but its wood backdrop. It is drawn in the view, as msr2ds draws its title's prompt
// (2026-12-10, the user: "pull the 'Press a to start' from the bottom screen like we did on msr2ds"): the text alone,
// across the view's middle, between the logo's subtitle and the copyright line (3DS lines 168 and 218: its middle 47
// lines above the top screen's bottom, kept at the logo's place in a squeezed view), at 80% of the touch screen's size
// ("Touch-screen menus' size" scales it too), on a card of the backdrop's dark wood, rounded and soft-edged, as opaque as
// "Behind the menus" says (msr2ds's card), eased in as the text comes and out as it goes. Placed by the text's box as
// the touch screen's last frame drew it (a language's longer text stays centered).
// The story's text (two or three lines, the same font) likewise, as a caption: its card's bottom a few lines above the
// view's, over the painting's lower edge, smaller than the prompt so most of the painting stays clear, the card coming and
// going with the text's own fade. (2026-12-12, the user's state: taken for a menu, it lay over the painting's middle on its
// canvas, and the painting was drawn at the camera zoom.)
namespace {
constexpr float kTitleScale = .8f, kTitleGap = 73.f;   // (the gap's middle: 120 - 73 lines from the top screen's bottom)
// The card round the text (touch-screen pixels): 10 each side; up and down the text's box as drawn, its glyphs' cells, which
// hold 4 lines above the letters and 7 below (room for descenders: "Press" has none), a line more above and 2 less below
constexpr float kTitlePadX = 10.f, kTitlePadTop = 1.f, kTitlePadBottom = -2.f;
constexpr float kStoryScale = .65f, kStoryBottom = 5.f;   // (the card's bottom: lines above the top screen's bottom)
std::mutex title_lock;
float title_box[4] = {123.f, 196.f, 112.f, 130.f};      // the text's box (touch-screen pixels: x0, x1, y0, y1), as last drawn
float title_now[4];
bool title_frame, title_text, title_text_now;           // a frame of the title's; its text drawn (the last frame, this one)
float story_alpha, story_alpha_now;                     // the story's text's opacity (the last frame, this one)
bool TitleShown() { return !P::original.load(std::memory_order_relaxed) && FrameKind() == FrameTitle; }
bool StoryShown() { return !P::original.load(std::memory_order_relaxed) && FrameKind() == FrameStory; }
void TitleCard(float box[4]) {   // (title_lock held)
    box[0] = title_box[0] - kTitlePadX;
    box[1] = title_box[1] + kTitlePadX;
    box[2] = title_box[2] - kTitlePadTop;
    box[3] = title_box[3] + kTitlePadBottom;
}
}  // namespace
// pica.c overlay_replay: a card drawn under the touch screen's draws, 0 none (its box in touch-screen pixels: x0, x1
// across, y0, y1 down; its color, alpha included): the title prompt's
extern "C" int albw_overlay_card(float box[4], float color[4]) {
    const bool title = TitleShown(), story = StoryShown();
    std::lock_guard<std::mutex> g(title_lock);
    static float alpha;
    static double last;
    const double now = Seconds();
    const float dt = static_cast<float>(std::clamp(now - last, 0.0, .1));
    last = now;
    alpha = title && title_text ? std::min(1.f, alpha + dt / .25f) : std::max(0.f, alpha - dt / .15f);
    if (!title) alpha = 0.f;
    const float shown = story ? (title_text ? story_alpha : 0.f) : alpha * alpha * (3.f - 2.f * alpha);
    // (the story's over bright paintings, its text a pale tan: hard to read on less)
    const float a = shown * std::clamp(P::menu_backdrop.load(std::memory_order_relaxed), story ? .85f : 0.f, 1.f);
    if (!(a > 0.f)) return 0;
    TitleCard(box);
    color[0] = .19f; color[1] = .055f; color[2] = .01f; color[3] = a;   // (the backdrop's wood: 48-56, 12-16, 0)
    return 1;
}
// ---- the file select ----
// Its list ("Select a file": the three files' plates, each with its number, the name and the hearts) is shown over the
// game's picture without the rest of the touch screen: no header, no frame or backdrop, the picture not darkened, the
// plates above the top screen's own panel of the file chosen (where it is, its items, its rupees: the game's, at the top
// screen's bottom), so both show at once (2026-12-09, the user). The other screens of the file select (Start with this
// file?, Copy, Delete, a new file's) stay whole over the darkened picture, as every menu of the touch screen. The list is
// the file select's frame (the plates' numbered diamond among its textures) with all three files' numbers, no file chosen
// (its seven paintings of the sages not shown), and the back button out of sight (left of the touch screen: it slides in
// with the other screens). The top screen's ticker over the file select ("You can select Hero Mode if you select a new
// file.") is left out (pica_sw.c pica_top_ui_scale: albw_top_ui_hidden).
namespace {
constexpr uint32_t kDiamond = 0xe165542a, kBackButton = 0x91896374, kSage = 0x4de14689, kMenuBackdrop = 0xe23c07a2;
constexpr uint32_t kNumbers[3] = {0xfe093e56, 0x66759ec7, 0xec450e20};
constexpr uint32_t kHeader[3] = {0x47eb78e4, 0x2f055f70, 0x2c0fa6d4};   // the header's plate, its ends and its line
constexpr uint32_t kTicker[2] = {0xbec71f06, 0x4f417f91};               // the top screen's ticker: its band, its marks
constexpr float kHeaderBottom = 28.f;   // the header's text and plate: above this (touch-screen pixels)
bool HasKey(uint32_t k) {   // (keys_lock held)
    for (int i = 0; i < frame_key_count; i++) if (frame_keys[i] == k) return true;
    return false;
}
bool FileSelect() {
    if (FrameKind() != FrameMenu) return false;
    std::lock_guard<std::mutex> g(keys_lock);
    return HasKey(kDiamond);
}
std::atomic<bool> back_seen{true}, back_seen_now{false};   // the back button on the touch screen (the last frame's draws)
bool FileList() {
    if (FrameKind() != FrameMenu || back_seen.load(std::memory_order_relaxed)) return false;
    std::lock_guard<std::mutex> g(keys_lock);
    return HasKey(kDiamond) && HasKey(kNumbers[0]) && HasKey(kNumbers[1]) && HasKey(kNumbers[2]) && !HasKey(kSage);
}
// The Items and Gear screens (2026-12-09, the user's marked screenshots zelda1 and zelda2): only their panels and the
// Close bar over the game's picture. Left out: the wood behind them (the frame's strips, e281d0be; the Gear screen's
// wood grain, a9d6226e), the dark strip behind the Close bar (91b40f6b), and on the Items screen the rupee count (its
// rupee and digits in the upper right). The strip below the Close bar ("Equip your items.", "View your gear.") lies
// below the touch screen's bottom, which the replays now keep to (pica.c overlay_scissor). Told by their textures: the
// Items screen's item plates (a98b17d5) with its X and Y slots' frames (2093a6f0); the Gear screen's wood grain.
constexpr uint32_t kItemPlate = 0xa98b17d5, kXYFrame = 0x2093a6f0, kGearWood = 0xa9d6226e, kWoodFrame = 0xe281d0be,
                   kCloseStrip = 0x91b40f6b, kRupee = 0xf897ddec;
constexpr uint32_t kItemBoard[2] = {0x0d887fcb, 0xbb842864};   // the Items screen's board (its upper and lower halves)
// ...and a piece of the Items screen the player opens (83629260) the game's own showing of the board lacks: as an item
// goes into it (the lamp, "Equip it on the Touch Screen"), the board alone with the item flying in, no X and Y slots
constexpr uint32_t kItemsOpened = 0x83629260;
// ...and the Gear screen's red board (its upper and lower halves, 64 x 64 ETC1A4 each): drawn from the screen's first frame,
// a frame before the wood grain, when the board alone was taken for another menu and shown large in the view's middle
// for that frame (2026-12-11, the user's clip at 7 s: LT, "it momentarily flashes the lower screen up")
constexpr uint32_t kGearBoard[2] = {0x4b02e1f7, 0x4e9d139f};
enum class Equip { None, Items, Gear };
Equip EquipScreen() {
    if (FrameKind() != FrameMenu) return Equip::None;
    std::lock_guard<std::mutex> g(keys_lock);
    if (HasKey(kGearWood) || (HasKey(kGearBoard[0]) && HasKey(kGearBoard[1]))) return Equip::Gear;
    if (HasKey(kItemPlate) && HasKey(kXYFrame)) return Equip::Items;
    if (HasKey(kItemBoard[0]) && HasKey(kItemBoard[1]) && HasKey(kItemsOpened)) return Equip::Items;   // (no items yet: its board alone)
    return Equip::None;
}
// The game showing the Items board itself as an item goes in (the lamp's, the bottom screen's own animation while its
// message shows on top): nothing to touch there. Pulled up over the view as the Items screen, it covered the right of
// the picture, and the message was laid out as the Items screen's description beside it, its text small at the left
// and its frame across the view (2026-12-10, the user's clip at 39 s: "we don't need the gear screen up"): left where
// it is (on the touch screen, not shown), the message laid out as in play, the button symbols play's.
bool ItemGoingIn() {
    if (FrameKind() != FrameMenu || EquipScreen() != Equip::None) return false;
    std::lock_guard<std::mutex> g(keys_lock);
    return HasKey(kItemBoard[0]) && HasKey(kItemBoard[1]);
}
// The port's HUD layout (pica_sw.c, albw_hud_anchor below) applies in play, and over the touch screen's menus in play
// (Items, Gear and the game's others), where the game draws its HUD as in play and it stays where it is in play (drawn
// at the 3DS's places there, it moved back behind the Items and Gear screens, 2026-12-09, the user's clip at 1:37); not
// on the title or the file select, whose top screen is not the HUD
bool HudLayoutNow() {
    if (P::original.load(std::memory_order_relaxed)) return false;
    if (batting.load(std::memory_order_relaxed)) return false;   // (its score, at the lower left, is not the hearts')
    const Frame k = FrameKind();
    return k == FramePlay || k == FrameGame || (k == FrameMenu && !FileSelect());
}
// A cutscene's Skip button (Start shows it on the touch screen, the rest of it the black the cutscenes leave there): the
// button alone over the picture, the black left out and nothing darkened (it came up as a black box over the new game's
// opening, 2026-12-09, the user's clip), and A or Start touches it (albw_injected_touch)
constexpr uint32_t kSkipButton = 0x2e188e0b;
bool SkipShown() {
    if (FrameKind() != FrameMenu) return false;
    std::lock_guard<std::mutex> g(keys_lock);
    return HasKey(kBlankFill) && HasKey(kSkipButton);
}
// (the bell drawn in its row in the touch screen's last frame: not on the weathervanes' map Irene's bell opens, where the
// bell has slid out below the screen and the row is that map's own button)
std::atomic<bool> bell_row{false}, bell_row_now{false};
// (the map's own row of buttons, its plates each narrower than 200 pixels, drawn in the last frame: the map itself, where
// B puts the touch screen away; elsewhere with it up (Irene's weathervane map: a Cancel bar across) B is the game's)
std::atomic<bool> map_row{false}, map_row_now{false};
// Irene's map of the weathervanes (the bell), told by its weathervane buttons (the game's layouts Gm_WarpBtnD and L: their
// five pictures, Lorule's and Hyrule's): the row at its bottom is its own (Cancel; a place touched, Cancel and the button
// that flies there, as narrow as the map's own row: taken for that, they were left out, and B put the whole touch screen
// away), and its last two pictures, a shine, come only once a place is chosen: the touch screen is put away then
// (albw_injected_touch; it lay over Irene and stayed up where she landed: 2026-12-12, the user).
constexpr uint32_t kWarpButton[6] = {0xced19793, 0x1a3b2f42, 0x5c06b467, 0x81a4543d, 0x59afb475, 0xe65898eb};
constexpr uint32_t kWarpShine[4] = {0x7496ddcc, 0xcff821d2, 0x6a178bc3, 0x24f3c841};
bool WarpChosen() {
    if (FrameKind() != FramePlay) return false;
    std::lock_guard<std::mutex> g(keys_lock);
    for (const uint32_t k : kWarpShine) if (HasKey(k)) return true;
    return false;
}
bool WarpMap() {
    if (WarpChosen()) return true;
    std::lock_guard<std::mutex> g(keys_lock);
    for (const uint32_t k : kWarpButton) if (HasKey(k)) return true;
    return false;
}
bool MapRow() { return map_row.load(std::memory_order_relaxed) && !WarpMap(); }
bool BellMoved() {
    return bell_row.load(std::memory_order_relaxed) && MapPanelShown() && !WarpMap() && !P::original.load(std::memory_order_relaxed);
}
// The map's own row of buttons (Gear, Items, the bell once Irene gives it) left out with the map pulled up over the view:
// LT, RT and Back do what they do (until 2026-12-10 only with the bell there: before it, Gear and Items showed under the
// map, the user's state). Not the weathervanes' map's Cancel bar (not the map's row: map_row).
bool MapRowHidden() {
    return (map_row.load(std::memory_order_relaxed) || bell_row.load(std::memory_order_relaxed)) && MapPanelShown() && !WarpMap() &&
           !P::original.load(std::memory_order_relaxed);
}
// The Items and Gear screens beside their description (2026-12-09, the user's clip at 1:37 and 1:43: the description,
// the top screen's panel in its middle, was hidden behind the menu): the menu at one side of the view and the panel at
// the other (Gear: the menu at the left, Items: at the right), both at one scale that fits them side by side with a
// margin each side and between; the Close bar and its text stay in the view's middle (StripShift). The panel's frame
// lies at y -0.878..0.828 and x -0.499..0.981 in the top screen's clip units (x up, y from the right). Narrower than
// they fit at 55% (16:9 at full size fits them at 65%), the menu stays in the middle over the panel.
constexpr float kPanelY0 = -.878f, kPanelY1 = .828f, kPanelX0 = -.499f, kPanelX1 = .981f;
constexpr float kSplitMargin = 8.f;   // top-screen buffer pixels along its 400 (the view's width)
float PlaceHeight(int place);          // (below: how tall the HUD's pieces in a place stack, clip units)
struct Split { int side; float s; };  // side 1: the menu at the left (Gear), -1: at the right (Items), 0: not split
Split EquipSplit() {
    static const bool off = std::getenv("PWR_ALBW_NO_SPLIT") != nullptr;   // (a test: as before)
    const Equip e = EquipScreen();
    if (off || e == Equip::None || P::original.load(std::memory_order_relaxed)) return {0, 1.f};
    float sx = 1.f, sy = 1.f;
    albw_ui_scale(&sx, &sy);
    const float size = std::clamp(P::panel_scale.load(std::memory_order_relaxed), .5f, 1.f);
    const float menu_w = 320.f * .9f * size * sy, panel_w = (kPanelY1 - kPanelY0) * 200.f * sy;
    const float s = std::min(1.f, (400.f - 3.f * kSplitMargin) / (menu_w + panel_w));
    if (s < .55f) return {0, 1.f};
    return {e == Equip::Gear ? 1 : -1, s};
}
}  // namespace
// pica_sw.c pica_top_ui_scale: the description panel's scale and place there (clip units), 0 when not split
extern "C" int albw_equip_panel(float* k, float* oy, float* ox) {
    const Split sp = EquipSplit();
    if (!sp.side) return 0;
    float sx = 1.f, sy = 1.f;
    albw_ui_scale(&sx, &sy);
    // up and down: where the game has it, between the Close bar (in the view's middle, under it) and the view's top, or
    // on the Items screen the hearts and the energy gauge at the upper left; smaller if it would not fit there
    float place[4];
    OverlayPlace(place);
    const float bar_top = (place[0] + (240.f - 212.f) * place[2]) / 120.f - 1.f;   // (the Close bar's top: touch line 212)
    const float floor_x = bar_top + 6.f / 120.f;
    float ceil_x = 1.f - 4.f / 120.f;
    if (sp.side < 0) {   // (on the Items screen, under what the HUD's upper left holds: by default the hearts and the gauge)
        const float held = PlaceHeight(P::HudTopLeft);
        if (held > 0.f) ceil_x -= held + 4.f / 120.f;
    }
    const float h = (kPanelX1 - kPanelX0) * sx, cx = (kPanelX0 + kPanelX1) * .5f, cy = (kPanelY0 + kPanelY1) * .5f;
    // Gear: the description smaller beside the menu, a gap between, and up and down in the view's middle (at the right
    // edge, it sat far from the middle of the view: 2026-12-10, the user); Items: at the left edge, under the hearts
    const float fit = sp.side > 0 ? .85f * sp.s : sp.s;
    const float s = std::clamp((ceil_x - floor_x) / h, .3f, fit), hh = h * .5f * s;
    const float tx = std::clamp(sp.side > 0 ? 0.f : cx * sx * s, floor_x + hh, std::max(floor_x + hh, ceil_x - hh));
    const float half = (kPanelY1 - kPanelY0) * .5f * sy * s, m = kSplitMargin / 200.f;
    // across: beside the menu, a gap between (Items' too: at the view's left edge it sat far from the menu, 2026-12-10,
    // the user's zelda7.png)
    const float menu_right = place[1] / 200.f - 1.f;                        // (clip y: the buffer's along runs right to left)
    const float menu_left = (place[1] + 320.f * place[3]) / 200.f - 1.f;
    const float ty = sp.side > 0 ? menu_right - 2.f * m - half : std::min(1.f - m - half, menu_left + 2.f * m + half);   // (its middle)
    *k = s;
    *oy = ty - cy * sy * s;
    *ox = tx - cx * sx * s;
    return 1;
}
// pica.c pica_overlay_skip: a draw of the touch screen moved on its own (top-screen buffer pixels: the return along the
// 400, dx across the 240): the Items and Gear screens' Close bar and its text, in the view's middle while the menu is at a
// side; the map's bell, beside the touch screen's upper right (BellMoved)
extern "C" float albw_overlay_draw_shift(uint32_t key, float, float, float y0, float, float* dx) {
    *dx = 0.f;
    float place[4];
    if (key == kBell && BellMoved()) {
        OverlayPlace(place);
        *dx = (kBellFromY - kBellY) * place[2];   // (up the touch screen: up the buffer's 240)
        return (kBellFromX - kBellX) * place[3];  // (right on the touch screen: down the buffer's 400)
    }
    if (y0 < kStripTop) return 0.f;
    OverlayPlace(place);
    return StripShift(place);
}
// ...and the ring the bell sits in there (touch-screen pixels: its middle and radius), drawn first
extern "C" int albw_overlay_slot_ring(float ring[3]) {
    if (!BellMoved()) return 0;
    ring[0] = kBellX;
    ring[1] = kBellY;
    ring[2] = kBellR;
    return 1;
}
// Draws of the touch screen left out of it on the top screen (its box in touch-screen pixels): the file list's all but its
// plates (above); the Items and Gear screens' wood
extern "C" int albw_overlay_hidden_texture(uint32_t key, float x0, float x1, float y0, float y1, int) {
    static std::vector<uint32_t> test;
    static int read = 0;
    if (!read) {
        read = 1;
        if (const char* e = std::getenv("PWR_ALBW_OVSKIP")) {   // (a test: these keys left out)
            for (const char* p = e; *p;) {
                char* end;
                const unsigned long k = std::strtoul(p, &end, 16);
                if (end == p) break;
                test.push_back(static_cast<uint32_t>(k));
                p = *end == ',' ? end + 1 : end;
            }
        }
    }
    if (std::find(test.begin(), test.end(), key) != test.end()) return 1;
    if (TitleShown() || StoryShown()) return !IsFont(key);   // (the title's prompt, the story's text alone, the backdrop left out)
    if (key == kBlankFill && SkipShown()) return 1;
    if (CardShown())   // (the card alone, its frame, picture and text: not the wood round it, the map's marker of Link, the game's dim)
        return key != kStanceCard[0] && key != kStanceCard[1] && !IsFont(key) &&
               std::find(std::begin(kCardFrame), std::end(kCardFrame), key) == std::end(kCardFrame);
    if (y0 >= kRowTop && key != kBell && MapRowHidden()) return 1;   // (the map's bottom row)
    if (FileList()) {
        if (key == kMenuBackdrop || key == kBackButton || std::find(std::begin(kHeader), std::end(kHeader), key) != std::end(kHeader)) return 1;
        if ((y0 + y1) * .5f < kHeaderBottom || x1 <= 0.f || x0 >= 320.f) return 1;   // the header's text; anything out of sight
    }
    if (const Equip e = EquipScreen(); e != Equip::None) {
        // (the Gear screen's own wood grain, its boxes and frames, is kept: left out, the screen lost its design,
        // 2026-12-10, the user's zelda6.png)
        if (key == kWoodFrame || key == kCloseStrip) return 1;
        if (e == Equip::Items && (key == kRupee || IsFont(key)) && x0 > 250.f && y1 < 34.f) return 1;   // the rupee count
    }
    return 0;
}
// pica.c overlay_replay: a bar the touch screen's bottom edge cuts, drawn down to its middle and mirrored below it (its
// middle line in touch-screen lines): the Items and Gear screens' Close bar (a4258a8b, the touch screen's whole width,
// from about line 212 to past the bottom, 240)
extern "C" int albw_overlay_mirror_bottom(uint32_t key, float x0, float x1, float y0, float y1, float* axis) {
    constexpr uint32_t kCloseBar = 0xa4258a8b;
    if (key != kCloseBar || x1 - x0 < 250.f || !(y0 > 190.f && y0 < 236.f) || !(y1 > 240.f) || EquipScreen() == Equip::None) return 0;
    *axis = (y0 + y1) * .5f;
    return 1;
}
// pica.c: a draw across the whole touch screen kept, by its texture's key (none: the map's window is kept by its scissor)
extern "C" int albw_overlay_whole_kept(uint32_t) { return 0; }
// pica_sw.c pica_top_ui_scale: the top screen's 2D left out (its texture's key and box in clip units: x up the screen, y
// from the right): the file select's ticker; albw_top_ui_hiding first says whether anything may be (the key is a hash of
// the texture: not made for every draw)
// ...and in play and over its menus, the top screen's strip pointing down to the touch screen ("Equip your items.",
// "View your gear.": its two bands, arrows and text, at the screen's bottom) and the frame round the whole screen
// (2026-12-09, the user: "remove the background popups ... and the box that appears above it"); in play it comes up
// for a moment as Items or Gear opens (the user's clip at 1:40), its text with it (the font's at the screen's bottom,
// after one of its bands in that frame: a dialog's text there has none)
namespace {
// (and Irene's weathervane map's "Where do you want to go?": its band and its two ends, a dark fill and text inside;
// behind the map its ends stuck out at its sides, and with the map put away it stayed alone: 2026-12-10, the user's clip
// at 34 and 42 s)
constexpr uint32_t kEquipTop[7] = {0x0ad232ea, 0x8e9b045d, 0x0aaa61d5, 0xce6f327e, 0xd679ff32, 0xb062767a, 0x00c81e93};
constexpr uint32_t kRupeeCount[2] = {0xb0f2a040, 0x4f7f6d7c};   // the top screen's rupee count: its frame, its reels
unsigned equip_strip_frame = ~0u;
}
extern "C" int albw_top_ui_hiding(void) { return FileSelect() || HudLayoutNow() ? 1 : 0; }
extern "C" int albw_top_ui_hidden(uint32_t key, float x0, float x1, float y0, float y1) {
    (void)y0; (void)y1;
    extern unsigned g_pica_ui_frame;   // (pica_sw.c: the touch screen's frames)
    if (FileSelect()) {   // the ticker: its band and marks, and its text (the font's, in the band)
        if (key == kTicker[0] || key == kTicker[1]) return 1;
        if (IsFont(key) && x0 > .75f) return 1;
    }
    if (HudLayoutNow()) {
        // the game's rolling rupee count (its wooden frame, reels and rupee, sliding in at the upper right as the rupees
        // change): the rupees are at the lower left already (2026-12-10, the user: "remove it from the game"). Its reels
        // and rupee only within its frame (this frame's or the one before's): the other counts (the monster parts'
        // boxes) turn the same reels, and they were left empty (2026-12-10, the user's clip at 7 s).
        static float frame_box[4];
        static unsigned frame_at = ~0u - 8;
        if (key == kRupeeCount[0]) {
            frame_box[0] = x0; frame_box[1] = x1; frame_box[2] = y0; frame_box[3] = y1;
            frame_at = g_pica_ui_frame;
            return 1;
        }
        if ((key == kRupeeCount[1] || key == kRupee) && (frame_at == g_pica_ui_frame || frame_at + 1 == g_pica_ui_frame)) {
            constexpr float m = .03f;
            if (x0 >= frame_box[0] - m && x1 <= frame_box[1] + m && y0 >= frame_box[2] - m && y1 <= frame_box[3] + m) return 1;
        }
        if (std::find(std::begin(kEquipTop), std::end(kEquipTop), key) != std::end(kEquipTop)) {
            equip_strip_frame = g_pica_ui_frame;
            return 1;
        }
        const bool strip = equip_strip_frame == g_pica_ui_frame || equip_strip_frame + 1 == g_pica_ui_frame;   // (a band this frame or the one before)
        if (IsFont(key) && ((x1 < -.7f && EquipScreen() != Equip::None) || (x1 < -.5f && strip))) return 1;   // the strip's text
        if (key == kBlankFill && x1 < -.5f && strip) return 1;                                                // (its dark fill)
    }
    return 0;
}

// Placed in the middle of the top screen's buffer (240 across, 400 along), 90% of its height at the HUD tab's size 1
// ("Touch-screen menus' size": PlayerSettings::panel_scale), at its own shape in the view (the squeeze the top screen's
// 2D takes: albw_ui_scale), over the game's picture darkened as "Behind the menus" says (menu_backdrop). The file list
// (above): its plates (touch-screen lines 16 to 232) from 8 pixels below the top screen's top to just above the game's
// panel of the file chosen (from line 178), the picture as it is; the darkening eased in and out (0.2 s) as it comes and
// goes.
// The Items and Gear screens (EquipSplit): the menu at the left (its left edge a margin in from the view's) or right.
namespace {
constexpr float kCardScale = .28f, kCardMargin = 7.f;   // (Octoball Derby's card: 41 of the view's 240 lines, so many from its edges)
void OverlayPlace(float place[4]) {
    float sx = 1.f, sy = 1.f;
    albw_ui_scale(&sx, &sy);
    const float size = std::clamp(P::panel_scale.load(std::memory_order_relaxed), .5f, 1.f);
    if (TitleShown()) {   // the title's prompt (above): its card's middle at the gap's, across the view's middle
        float card[4];
        {
            std::lock_guard<std::mutex> g(title_lock);
            TitleCard(card);
        }
        const float mx = (card[0] + card[1]) * .5f, my = (card[2] + card[3]) * .5f;
        place[2] = kTitleScale * size * sx;
        place[3] = kTitleScale * size * sy;
        place[0] = 120.f - kTitleGap * sx - (240.f - my) * place[2];
        place[1] = 200.f - (320.f - mx) * place[3];
        return;
    }
    if (StoryShown()) {   // the story's text: its card's bottom above the view's, across the view's middle
        float card[4];
        {
            std::lock_guard<std::mutex> g(title_lock);
            TitleCard(card);
        }
        place[2] = kStoryScale * size * sx;
        place[3] = kStoryScale * size * sy;
        place[0] = kStoryBottom * sx - (240.f - card[3]) * place[2];
        place[1] = 200.f - (320.f - (card[0] + card[1]) * .5f) * place[3];
        return;
    }
    if (CardShown()) {   // a minigame's hint (above): its card (touch-screen pixels 43 to 277, 46 to 194) in the view's upper right
        place[2] = kCardScale * size * sx;
        place[3] = kCardScale * size * sy;
        const float down = static_cast<float>(CardIn());   // (its height and margin: so far up as it goes out)
        place[0] = 240.f - kCardMargin * sx - (240.f - 46.f) * place[2] + (1.f - down) * (kCardMargin * sx + 148.f * place[2] + 2.f);
        place[1] = kCardMargin * sy - (320.f - 277.f) * place[3];
        return;
    }
    const bool list = FileList();
    const Split sp = list ? Split{0, 1.f} : EquipSplit();
    const float k = (list ? 0.75f : 0.9f) * size * sp.s;
    place[2] = k * sx;                  // across: 240 -> 240 * k
    place[3] = k * sy;                  // along: the touch screen's 320 at the top screen's scale, squeezed to its shape
    place[0] = list ? 232.f - 224.f * place[2] : (240.f - 240.f * place[2]) * .5f;
    place[1] = sp.side > 0 ? 400.f - kSplitMargin - 320.f * place[3] : sp.side < 0 ? kSplitMargin : (400.f - 320.f * place[3]) * .5f;
}
// ...the Close bar's shift: from the menu's middle to the view's (the buffer's along: 0 the view's right, 400 its left)
float StripShift(const float place[4]) {
    if (!EquipSplit().side) return 0.f;
    return 200.f - (place[1] + 160.f * place[3]);
}
}  // namespace
extern "C" int albw_overlay_place(float place[4], float* dim) {
    const bool list = FileList();
    OverlayPlace(place);
    {
        static float shown = -1.f;
        static double last;
        const double now = Seconds();
        // (nothing darkened behind play's menus on the touch screen (Items, Gear, the map's, the shops'...): the game
        // behind them is left as it is, as on the 3DS's top screen, 2026-12-10, the user: "don't do anything weird with
        // the game in the background"; the title's and the file select's keep "Behind the menus")
        const float want = list || SkipShown() || HudLayoutNow() || CardShown() || TitleShown() || StoryShown() ? 0.f : std::clamp(P::menu_backdrop.load(std::memory_order_relaxed), 0.f, 1.f);
        if (shown < 0.f || now - last > .5) shown = want;
        else {
            const float step = static_cast<float>((now - last) / .2);
            shown = shown < want ? std::min(want, shown + step) : std::max(want, shown - step);
        }
        last = now;
        *dim = shown;
    }
    return 1;
}
extern "C" void albw_overlay_frame_begin(void) {
    back_seen_now = false; bell_row_now = false; map_row_now = false;
    const bool title = TitleShown() || StoryShown();
    std::lock_guard<std::mutex> g(title_lock);
    title_frame = title;
    title_text_now = false;
    story_alpha_now = 0.f;
}
extern "C" void albw_overlay_draw_seen(uint32_t key, float x0, float x1, float y0, float y1) {
    if (IsFont(key) && x1 > 0.f && x0 < 320.f && y1 > 0.f && y0 < 240.f) {   // (the title's prompt: its text's box)
        std::lock_guard<std::mutex> g(title_lock);
        if (title_frame) {
            if (!title_text_now) { title_now[0] = x0; title_now[1] = x1; title_now[2] = y0; title_now[3] = y1; }
            else {
                title_now[0] = std::min(title_now[0], x0); title_now[1] = std::max(title_now[1], x1);
                title_now[2] = std::min(title_now[2], y0); title_now[3] = std::max(title_now[3], y1);
            }
            title_text_now = true;
        }
    }
    if (key == kBackButton && x1 > 0.f && x0 < 320.f) back_seen_now = true;
    if (key == kBell && y0 >= kRowTop && y0 < 235.f) bell_row_now = true;
    if (key == 0xa4258a8bu && y0 >= kRowTop && y0 < 235.f && x1 - x0 < 200.f) map_row_now = true;
}
extern "C" void albw_overlay_draw_alpha(uint32_t key, float alpha) {   // (the story's card fades with its text)
    if (!IsFont(key)) return;
    std::lock_guard<std::mutex> g(title_lock);
    story_alpha_now = std::max(story_alpha_now, alpha);
}
extern "C" void albw_overlay_frame_end(void) {
    back_seen = back_seen_now.load();
    bell_row = bell_row_now.load();
    map_row = map_row_now.load();
    {
        std::lock_guard<std::mutex> g(title_lock);
        static bool told;
        story_alpha = story_alpha_now;
        if (title_text_now) {
            std::memcpy(title_box, title_now, sizeof title_box);
            if (!told && FrameKind() == FrameTitle) {
                told = true;
                std::fprintf(stderr, "[state] the title's prompt in the view (its text at touch x %.0f..%.0f, y %.0f..%.0f)\n",
                             title_box[0], title_box[1], title_box[2], title_box[3]);
            }
        }
        title_text = title_frame && title_text_now;
    }
    static int was = -1;
    const int list = FileList() ? 1 : 0;
    if (list != was && (list || was == 1)) std::fprintf(stderr, "[state] %s\n", list ? "the file select's list of files (its plates alone over the picture)" : "the file select's list left");
    was = list;
}
extern "C" int albw_overlay_focus_box(float[4]) { return 0; }
// pica.c: the pointer, a ring on the touch screen's menu or map (touch-screen pixels: its middle and radius)
extern "C" int albw_overlay_focus_ring(float ring[3]) {
    if (!PointerShown()) return 0;
    if (pointer_x.load(std::memory_order_relaxed) >= 320.f && !BellMoved()) return 0;   // (left where the bell was: nothing there now)
    ring[0] = pointer_x.load(std::memory_order_relaxed);
    ring[1] = pointer_y.load(std::memory_order_relaxed);
    ring[2] = pointer_down.load(std::memory_order_relaxed) ? 5.f : 7.f;
    return 1;
}

// ---- the touch screen's HUD in play on the top screen (pica.c hud_replay) ----
// The rupees (the touch screen's upper right: the green rupee and its count, in the game's font) are drawn again in the
// top screen's upper left, as tall as the hearts in its lower left and as far in from the corner, at their own shape in
// the view (pica.c: the 2D's squeeze). (Not the lower right: the game's own action prompt, "A Touch", is there; nor
// the upper right, where the game rolls its own rupee count for a moment as it changes.) Not while the game dims its touch screen (its dialogs and cutscenes: the 8x8
// black it dims with is among the frame's textures), nor with the touch screen over the view. PWR_ALBW_HUD_ON_TOP=0: off.
namespace {
constexpr uint32_t kRupeeIcon = 0xf897ddec, kDim = 0xdc38d7a7;
constexpr float kHudPx = 19.f, kHudBottom = 4.f, kHudSide = 9.f;   // the group's box (its glyphs' padding in it: the digits as tall as the hearts) and margins (top-screen pixels)
// The HUD's places (the HUD tab's grid, P::hud_place): pieces in one place stack from the view's edge in HudPiece order,
// each by the height it last had (clip units, up the view), noted as it is placed (pica_sw.c the hearts and the
// counters, albw_hud_anchor the rupees and the items); one not placed for a quarter second is not there (the counters
// come and go; the items are not drawn behind the Items screen)
constexpr float kStackGap = 5.f / 120.f;
std::atomic<float> piece_h[P::HudPieces];
std::atomic<double> piece_at[P::HudPieces];
int PieceAt(int piece) {
    if (piece < 0 || piece >= P::HudPieces) return P::HudHidden;
    const int v = P::hud_place[piece].load(std::memory_order_relaxed);
    return v >= P::HudTopLeft && v < P::HudBottomRight ? v : P::HudHidden;
}
bool PieceShown(int piece) { return Seconds() - piece_at[piece].load(std::memory_order_relaxed) < .25; }
// how far from its place's edge a piece goes: the heights of those before it there, a gap after each
float StackBefore(int piece) {
    const int at = PieceAt(piece);
    float d = 0.f;
    for (int i = 0; i < piece; i++)
        if (PieceAt(i) == at && PieceShown(i)) d += piece_h[i].load(std::memory_order_relaxed) + kStackGap;
    return d;
}
bool Dimmed() {
    std::lock_guard<std::mutex> g(keys_lock);
    for (int i = 0; i < frame_key_count; i++) if (frame_keys[i] == kDim) return true;
    return false;
}
// The game's talk window (pica_sw.c: its frame, drawn across the screen in pieces), where it was last drawn in the view
// (clip x, up the view): the pieces the port places at the bottom go above it, those at the top below it, while it is
// there. A shop's choices leave the touch screen lit, so the rupees stay, and at the lower left they lay over the
// window's text ("0055" over "600 Rupees for it?", #9).
std::atomic<float> dialog_lo{0.f}, dialog_hi{0.f};
std::atomic<double> dialog_at{-1.0};
bool DialogNow(float* lo, float* hi) {
    if (Seconds() - dialog_at.load(std::memory_order_relaxed) > .15) return false;
    *lo = dialog_lo.load(std::memory_order_relaxed);
    *hi = dialog_hi.load(std::memory_order_relaxed);
    return true;
}
float PlaceHeight(int place) {
    float d = 0.f;
    for (int i = 0; i < P::HudPieces; i++)
        if (PieceAt(i) == place && PieceShown(i)) d += (d > 0.f ? kStackGap : 0.f) + piece_h[i].load(std::memory_order_relaxed);
    return d;
}
}  // namespace
// pica.c: the touch screen dimmed by the game too (its 8x8 black among its last frame's textures): its menu then goes
// under the top screen's dim
extern "C" int albw_touch_dimmed(void) { return Dimmed() ? 1 : 0; }
// pica_sw.c: where a piece of the HUD goes (P::HudPlace; -1 left out), and the height it has there (clip units)
extern "C" int albw_hud_place(int piece) { return PieceAt(piece); }
extern "C" void albw_hud_note(int piece, float h) {
    if (piece < 0 || piece >= P::HudPieces || !(h > 0.f)) return;
    piece_h[piece].store(h, std::memory_order_relaxed);
    piece_at[piece].store(Seconds(), std::memory_order_relaxed);
}
// ...how far from its place's edge it goes (those before it there)
extern "C" float albw_hud_stack(int piece) { return StackBefore(piece); }
// ...and the height of all that is in a place now (0: nothing)
extern "C" float albw_hud_height(int place) { return PlaceHeight(place); }
// pica_sw.c: a talk window's frame drawn this frame, its lower and upper edges in the view (clip x)
extern "C" void albw_dialog_note(float lo, float hi) {
    dialog_lo.store(lo, std::memory_order_relaxed);
    dialog_hi.store(hi, std::memory_order_relaxed);
    dialog_at.store(Seconds(), std::memory_order_relaxed);
}
extern "C" int albw_course_shown(void) { return 0; }   // (msr2ds's and 3DNewLand's camera: none here)
extern "C" int albw_map_shown(void) { return 0; }      // (3DNewLand's world maps: none here)
extern "C" int albw_course_hud_on_top(void) {
    // PWR_ALBW_HUD_ON_TOP=0: off; =2: also while the game dims its touch screen (a test: the rupees over a dialog)
    static const char* const e = std::getenv("PWR_ALBW_HUD_ON_TOP");
    static const bool off = e && *e == '0', always = e && *e == '2';
    return !off && P::show_hud.load(std::memory_order_relaxed) && !P::original.load(std::memory_order_relaxed) &&
           (FrameKind() == FramePlay || always) && (always || !Dimmed()) ? 1 : 0;
}
// "Show the HUD" off (the HUD tab): in play, with no dialog or cutscene (the game dims its touch screen for those, and
// shows no HUD then), the top screen's 2D that goes to the view's sides is left out (pica_sw.c pica_top_ui_scale: the
// hearts and the energy gauge at the left, the action prompt at the lower right, the counters at the upper right; a
// dialog stays in the middle), and the rupees are not drawn there (albw_course_hud_on_top)
// "Hearts and energy size" (the HUD tab, half by default: 2026-12-09, the user): the scale pica_sw.c gives the top
// screen's 2D at the view's left side in play and behind its menus (HudLayoutNow); 1 elsewhere
extern "C" int albw_hud_fading_in(void);
extern "C" float albw_hud_size_now(void) {
    if (!HudLayoutNow() && !albw_hud_fading_in()) return 1.f;
    return std::clamp(P::hearts_size.load(std::memory_order_relaxed), .5f, 1.f);
}
// ...and whether the port's layout places it now (pica_sw.c pica_top_ui_scale: each piece at its place, albw_hud_place)
extern "C" int albw_hud_layout(void) {
    if (!HudLayoutNow()) return 0;
    return EquipScreen() != Equip::None ? 2 : 1;   // (2: the Items or Gear screen, its description panel placed too)
}
// ...and while the touch screen holds nothing yet, as the game fades in: a piece of the HUD it knows is placed all the same
extern "C" int albw_hud_fading_in(void) { return FrameKind() == FrameNone && !P::original.load(std::memory_order_relaxed) ? 1 : 0; }
extern "C" int albw_hud_hidden(void) {
    return !P::show_hud.load(std::memory_order_relaxed) && !P::original.load(std::memory_order_relaxed) &&
           FrameKind() == FramePlay && !Dimmed() ? 1 : 0;
}
// pica.c hud_replay: its size (box[1] - box[0]: the groups' height in the top screen's clip units, up the screen)
extern "C" int albw_hud_reference(float box[4]) {
    box[0] = 0.f;
    box[1] = kHudPx / 120.f;
    box[2] = box[3] = 0.f;
    return 1;
}
// ...the group of a touch-screen draw (its texture's key, its box in clip units: x up, y from the right), -1 none: the
// rupee and its count (the font's draws) in the upper right; and with "Equipped items" (the HUD tab) the X and Y slots
// down its right side (1, 2: each ring, its item, its button badge and count, by where they are on the touch screen;
// the places are albw-native's, platform.c item_slots; the wood behind them, larger, left out). The sword on B is not
// shown (2026-12-09, the user), nor are the slots while the Items or Gear screen comes in (its plates and frames where
// the rings were: square plates in the HUD for a moment, the user's clip at 1:40).
namespace {
struct Slot { float x, y, r; };
constexpr Slot kSlots[3] = {{289.f, 72.f, 36.f}, {289.f, 137.f, 36.f}, {299.f, 191.f, 22.f}};   // X, Y, B (touch-screen pixels, y down)
constexpr float kSlotScale = .6f;   // a slot's size on the top screen: 60% of the touch screen's (the X ring ~30 pixels)
constexpr float kBadgeOver = 8.f;   // how far a slot's button badge stands above its ring (touch-screen pixels, its shadow too)
}
// The minimap (#35): of the touch screen's draws, the map's own. 1: its ground (drawn see-through and cut to the map's
// window), 2: what lies on it, 0: neither. The overworld's map is the draw under a scissor (the map's window) that covers
// it, then the frame's edges under the same scissor; the marks on it (Link, the cross, pins, weathervanes) come after it
// uncut, each within the window. A dungeon's: the paper, its rooms, then the marks, none of them cut; its window is the
// rooms' own square. Not Irene's weathervane map. The window in clip units (x up, y from the right).
extern "C" int albw_hud_map(int draw, uint32_t key, const float b[4], const uint32_t scissor[3], float window[4]) {
    static bool on, ground;
    static int last = 1 << 30;
    static bool dungeon;
    if (draw <= last) {   // (a frame's first)
        on = P::corner_map.load(std::memory_order_relaxed) && PieceAt(P::HudMap) >= 0 && FrameKind() == FramePlay && !WarpMap();
        ground = false;
        std::lock_guard<std::mutex> g(keys_lock);
        dungeon = HasKey(kDungeonMap);
        if (HasKey(kItemPlate) || HasKey(kXYFrame) || HasKey(kGearWood)) on = false;   // (Items or Gear coming in)
    }
    last = draw;
    if (!on) return 0;
    if (dungeon) {
        if (key == kDungeonMap) {
            window[0] = -.658f; window[1] = .842f; window[2] = -.563f; window[3] = .563f;
            ground = true;
            return 1;
        }
    } else if ((scissor[0] & 3) == 3) {
        const int x0 = scissor[1] & 0x3ff, y0 = scissor[1] >> 16 & 0x3ff, x1 = scissor[2] & 0x3ff, y1 = scissor[2] >> 16 & 0x3ff;
        if (x1 - x0 < 228 && y1 - y0 < 304) {
            const float w[4] = {x0 / 120.f - 1.f, (x1 + 1) / 120.f - 1.f, y0 / 160.f - 1.f, (y1 + 1) / 160.f - 1.f};
            if (!ground && b[0] <= w[0] && b[1] >= w[1] && b[2] <= w[2] && b[3] >= w[3]) {
                std::memcpy(window, w, sizeof w);
                ground = true;
                return 1;
            }
            return ground && std::find(std::begin(kPlayKeys), std::end(kPlayKeys), key) != std::end(kPlayKeys) ? 2 : 0;
        }
    }
    constexpr float past = 8.f / 120.f;   // (a mark at the map's edge: half of it)
    if (!ground || IsFont(key) || std::find(std::begin(kPlayKeys), std::end(kPlayKeys), key) != std::end(kPlayKeys)) return 0;
    return b[0] >= window[0] - past && b[1] <= window[1] + past && b[2] >= window[2] - past && b[3] <= window[3] + past ? 2 : 0;
}
extern "C" float albw_hud_map_opacity(void) { return std::clamp(P::corner_map_opacity.load(std::memory_order_relaxed), .2f, 1.f); }
extern "C" int albw_hud_group(uint32_t key, const float b[4]) {
    if ((key == kRupeeIcon || IsFont(key)) && b[0] > .7f && b[3] < -.55f) return PieceAt(P::HudRupees) < 0 ? -1 : 0;
    if (PieceAt(P::HudItems) < 0) return -1;
    {
        std::lock_guard<std::mutex> g(keys_lock);
        if (HasKey(kItemPlate) || HasKey(kXYFrame) || HasKey(kGearWood)) return -1;
    }
    // the box in touch-screen pixels (x across 320, y down 240)
    const float tx0 = 320.f - (b[3] + 1.f) * 160.f, tx1 = 320.f - (b[2] + 1.f) * 160.f;
    const float ty0 = 240.f - (b[1] + 1.f) * 120.f, ty1 = 240.f - (b[0] + 1.f) * 120.f;
    if (tx1 - tx0 > 66.f || ty1 - ty0 > 66.f || tx1 - tx0 < .5f || ty1 - ty0 < .5f) return -1;   // (the wood, the panels)
    const float cx = (tx0 + tx1) * .5f, cy = (ty0 + ty1) * .5f;
    for (int i = 0; i < 2; i++)
        if (std::hypot(cx - kSlots[i].x, cy - kSlots[i].y) < kSlots[i].r) return 1 + i;
    return -1;
}
// ...its scale of its own (0: the reference's height, the rupees')
extern "C" float albw_hud_group_scale(int group) {
    if (group == 4) return std::clamp(P::corner_map_size.load(std::memory_order_relaxed), .25f, .8f);   // (the minimap)
    return group >= 1 && group <= 2 ? kSlotScale : 0.f;
}
// ...and where it goes: its bottom edge (clip x) and right edge (clip y, from the right) in the top screen, at its
// place (the HUD tab's grid): kHudBottom from the view's top or bottom edge past what stacks there before it, kHudSide
// in from its left or right edge, or in its middle. The X and Y slots go as one row, X then Y.
namespace {
void PlaceBox(int piece, float w, float h, float* bottom, float* right) {
    float ux = 1.f, uy = 1.f;
    albw_ui_scale(&ux, &uy);
    float ex = 1.f, ey = 1.f;
    albw_ui_edges(&ex, &ey);   // (with "HUD within 16:9", the middle 16:9's edge)
    const int at = PieceAt(piece), col = at % 3;
    const float stack = StackBefore(piece), side = kHudSide / 200.f * uy;
    *bottom = at < 3 ? ex - kHudBottom / 120.f - stack - h : -ex + kHudBottom / 120.f + stack;
    *right = col == 0 ? ey - side - w : col == 2 ? -ey + side : -w * .5f;
    float lo = 0.f, hi = 0.f;   // a talk window there: above it at the bottom, below it at the top (#9)
    if (DialogNow(&lo, &hi)) {
        if (at >= 3 && hi < 0.f) *bottom = std::max(*bottom, hi + kHudBottom / 120.f + stack);
        else if (at < 3 && lo > 0.f) *bottom = std::min(*bottom, lo - kHudBottom / 120.f - stack - h);
    }
}
}  // namespace
extern "C" void albw_hud_anchor(int group, const float ref[4], float h, float wy, float* dx0, float* dy0) {
    (void)ref;
    float ux = 1.f, uy = 1.f;
    albw_ui_scale(&ux, &uy);
    if (group == 1 || group == 2) {   // the slots in a row, X then Y (by default at the view's upper right: 2026-12-10,
        // the user, "put the weapons on the top right")
        const float ring = 2.f * 25.f * kSlotScale / 120.f;                // the X ring's height (clip)
        const float ring_w = 2.f * 25.f * kSlotScale / 200.f * uy;         // ...and width (clip, across)
        const float pitch = 70.f * kSlotScale / 200.f * uy;                // slot to slot (clip, across)
        // the row as high as its badges reach: placed by the rings alone, the view's top edge cut the letters off (#9)
        const float row = ring + kBadgeOver * kSlotScale / 120.f;
        float bottom = 0.f, right = 0.f;
        PlaceBox(P::HudItems, pitch + ring_w, row, &bottom, &right);
        *dx0 = bottom + ring * .5f - h * .5f;   // (each slot's middle on the row's)
        *dy0 = right + static_cast<float>(2 - group) * pitch;   // (Y's right edge the row's, X's a pitch in)
        albw_hud_note(P::HudItems, row);
        return;
    }
    if (group == 4) {   // the minimap: by default under the equipped items
        PlaceBox(P::HudMap, wy, h, dx0, dy0);
        albw_hud_note(P::HudMap, h);
        return;
    }
    PlaceBox(P::HudRupees, wy, h, dx0, dy0);
    albw_hud_note(P::HudRupees, h);
}

// ---- the touch screen's controls on buttons (input.c, each VBlank) ----
// - ZL (the pad's Back, the keyboard's M) pulls the touch screen up over the view in play (the map, the pins, the zoom,
//   Gear and Items), and puts it away, as it is let go without another button (Back + RB, Back + LB, Back + Start are
//   the port's); B puts it away too. While it is up the game gets no buttons: the sticks move the pointer, A or ZR (L3,
//   C) touches where it points (held: a finger held, to drag a pin), and L and R (LB, RB) touch Gear and Items.
// - Gear (the pad's LT, the keyboard's N) touches the touch screen's Gear button in play; the game's own Select (RT,
//   Backspace) opens its Items screen.
// - Over a menu of the touch screen (Items, Gear, the file select...) the game keeps its buttons; the right stick
//   moves the pointer and ZR touches.
// The mouse touches either directly (video.c, albw_panel_touch).
namespace {
constexpr uint32_t kA = 1u << 0, kB = 1u << 1, kSelect = 1u << 2, kStart = 1u << 3, kZL = 1u << 14, kZR = 1u << 15, kGear = 1u << 13, kMinimap = 1u << 12;   // (input.c's B_GEAR, B_MINIMAP)
constexpr uint32_t kChord = 0xF0Fu;   // A, B, Select, Start, R, L, X, Y: a button pressed with ZL (Back) makes it a chord
constexpr uint32_t kDpad = 0xF0u, kCircle = 0xF0000000u;
// video.c: one of the port's gamepad combos went off (Back + RB, Back + LB, Back + Start). Its last button never reaches
// the game and Back is let go there at once, so ZL came up alone and pulled the map up after each quick save
// (2026-12-11, the user's log): the combo makes Back's press a chord.
std::atomic<bool> zl_chord_note{false};
}
extern "C" void albw_pad_combo_fired(void) { zl_chord_note = true; }
extern "C" int albw_footer_input(uint32_t*, uint32_t, int*, int*, int*, int*, int*) { return 0; }
extern "C" int albw_injected_touch(uint32_t* buttons, int* x, int* y) {
    static bool zl_was = true, b_was = true, b_held, zl_chord, gear_was = true;
    static double last = 0.0;
    const double now = Seconds();
    const double dt = last > 0.0 ? std::clamp(now - last, 0.0, 0.05) : 0.0;
    last = now;
    const uint32_t b = *buttons;
    const bool zl = (b & kZL) != 0, back = (b & kB) != 0, gear = (b & kGear) != 0;
    *buttons &= ~(kZL | kZR | kGear | kMinimap);   // (the game, made for the 3DS of 2011, has no ZL or ZR; Gear and the minimap are the port's)
    const Frame kind = FrameKind();
    const bool original = P::original.load(std::memory_order_relaxed), settings = albw_overlay_visible() != 0;
    static bool minimap_was = true;
    const bool minimap = (b & kMinimap) != 0;
    if (minimap && !minimap_was && kind == FramePlay && !original && !settings) {
        albw_minimap_switch();
    }
    minimap_was = minimap;
    // ZL (the pad's Back) acts as it is let go, unless another button came with it: Back + RB and Back + LB save and load
    // states, Back + Start opens the settings, and none of them pulls the map up
    if (zl && !zl_was) zl_chord = false;
    if (zl && ((b & kChord) || settings)) zl_chord = true;
    if (zl_chord_note.exchange(false)) zl_chord = true;
    const bool zl_tap = !zl && zl_was && !zl_chord;
    // the map pulled up / put away
    bool shown = map_panel.load(std::memory_order_relaxed);
    if (kind != FramePlay || original || settings) {
        if (shown && kind != FramePlay && kind != FrameNone) {
            map_panel = false;
            shown = false;
            std::fprintf(stderr, "[input] the touch screen put away (a menu)\n");
        }
    } else {
        if (zl_tap && !shown && Dimmed()) {   // (someone talking, or the game paused: the map came up dark over it, 2026-12-12)
            std::fprintf(stderr, "[input] the touch screen left alone (ZL: the pad's Back): a dialog or the pause\n");
        } else if (zl_tap) {
            shown = !shown;
            std::fprintf(stderr, "[input] the touch screen %s (ZL: the pad's Back)\n", shown ? "pulled up" : "put away");
        } else if (shown && back && !b_was && MapRow()) {
            shown = false;
            b_held = true;
            std::fprintf(stderr, "[input] the touch screen put away (B)\n");
        }
        if (shown && WarpChosen()) {
            shown = false;
            std::fprintf(stderr, "[input] the touch screen put away (a weathervane chosen: Irene flies there)\n");
        }
        map_panel = shown;
    }
    zl_was = zl;
    b_was = back;
    if (!back) b_held = false;
    if (b_held) *buttons &= ~kB;
    // Gear (the pad's LT, the keyboard's N) in play: a touch on the touch screen's Gear button. Not with the map up, nor
    // the game's Select (RT: its Items screen): there the triggers leave the map alone, LB and RB touch Gear and Items
    // (2026-12-11, the user: "when on the map screen disable the ability to use L2/R2 to switch to the other menus")
    static double tap_until;
    static int tap_x, tap_y;
    const bool map_up = shown && kind == FramePlay && !original && !settings;
    if (map_up) *buttons &= ~kSelect;
    if (gear && !gear_was && map_up) std::fprintf(stderr, "[input] the Gear control (LT) left alone: the map is up\n");
    if (gear && !gear_was && kind == FramePlay && !original && !settings && !shown) {
        tap_x = 112;
        tap_y = 225;
        tap_until = now + 0.12;
        std::fprintf(stderr, "[input] the touch screen's Gear (the Gear control: LT)\n");
    }
    gear_was = gear;
    // a cutscene's Skip button up (SkipShown): A or Start touches it (2026-12-09, the user: Start or A goes straight on)
    static bool skip_keys_was = true;
    const bool skip_keys = (b & (kA | kStart)) != 0;
    if (skip_keys && !skip_keys_was && !original && !settings && SkipShown()) {
        tap_x = 160;   // (on the touch screen: "Skip" at x 140 to 180 in the button, y 88 to 152)
        tap_y = 120;
        tap_until = now + 0.12;
        std::fprintf(stderr, "[input] the cutscene's Skip touched (A or Start)\n");
    }
    skip_keys_was = skip_keys;
    // the pointer, while the touch screen shows over the view
    const bool overlay = OverlayShown() && !original && !settings;
    const bool modal = overlay && shown && kind == FramePlay;   // (the map up: the pad is the pointer's)
    if (!overlay && now < tap_until) {   // (Gear touched in play, the map not up: the game keeps its buttons)
        pointer_down = false;
        *x = tap_x;
        *y = tap_y;
        return 1;
    }
    if (!overlay) { pointer_down = false; return 0; }
    int lx = 0, ly = 0, rx = 0, ry = 0;
    input_sticks(&lx, &ly, &rx, &ry);
    auto axis = [](int v) {   // past a dead zone, the rest eased in
        const float f = static_cast<float>(v) / 32768.f, d = .18f;
        const float a = std::fabs(f) < d ? 0.f : (std::fabs(f) - d) / (1.f - d);
        return std::copysign(a * a, f);
    };
    float mx = axis(rx), my = axis(ry);
    if (modal && mx == 0.f && my == 0.f) { mx = axis(lx); my = axis(ly); }
    if (modal) {   // the D-pad and the circle pad's keys step it too
        if (b & (1u << 4 | 1u << 28)) mx = std::max(mx, .5f);
        if (b & (1u << 5 | 1u << 29)) mx = std::min(mx, -.5f);
        if (b & (1u << 6 | 1u << 30)) my = std::max(my, .5f);
        if (b & (1u << 7 | 1u << 31)) my = std::min(my, -.5f);
    }
    if (mx != 0.f || my != 0.f) {
        constexpr float speed = 260.f;   // touch-screen pixels a second, the stick all the way
        pointer_x = std::clamp(pointer_x.load() + mx * speed * static_cast<float>(dt), 0.f, BellMoved() ? kBellX + kBellR : 319.f);
        pointer_y = std::clamp(pointer_y.load() - my * speed * static_cast<float>(dt), 0.f, 239.f);
        pointer_moved = now;
    }
    // with the touch screen up, L and R (the pad's LB and RB) touch its Gear and Items buttons (their places in the
    // first hours' layout and the later one, where Irene's bell is left of them)
    static bool l_was, r_was;
    const bool l = (b & (1u << 9)) != 0, r = (b & (1u << 8)) != 0;
    const bool own_map = MapRow();   // (the map itself: not Irene's weathervane map)
    if (modal && own_map && ((l && !l_was) || (r && !r_was))) {
        tap_x = l && !l_was ? 112 : 240;
        tap_y = 225;
        tap_until = now + 0.12;
        std::fprintf(stderr, "[input] the touch screen's %s (%s)\n", tap_x == 112 ? "Gear" : "Items", tap_x == 112 ? "L" : "R");
    }
    l_was = l; r_was = r;
    if (now < tap_until) {
        *buttons &= ~(kA | kB | kDpad | kCircle | (1u << 2) | (1u << 3) | (1u << 8) | (1u << 9) | (1u << 10) | (1u << 11));
        *x = tap_x;
        *y = tap_y;
        return 1;
    }
    const bool touch = (b & kZR) || (modal && (b & kA));
    if (modal) *buttons &= ~(kA | (own_map ? kB : 0u) | kDpad | kCircle | (1u << 2) | (1u << 3) | (1u << 8) | (1u << 9) | (1u << 10) | (1u << 11));   // (B the game's off the map itself: Cancel)
    pointer_down = touch;
    if (touch) {
        pointer_moved = now;
        float px = pointer_x.load(), py = pointer_y.load();
        if (BellMoved()) {   // (the bell beside the touch screen; its row not drawn)
            if (std::hypot(px - kBellX, py - kBellY) <= kBellR) { px = kBellFromX; py = kBellFromY; }
            else if (px >= 320.f || py >= kRowTop) return 0;
        } else if (px >= 320.f || (py >= kRowTop && MapRowHidden())) return 0;
        *x = static_cast<int>(px);
        *y = static_cast<int>(py);
        return 1;
    }
    return 0;
}

// ---- the map up: the game stopped, as while Items or Gear is open (#36) ----
// The game stops play with its world's node in the task tree: of the node's word at +0x44, bit 0 leaves its own update out
// and bit 1 its children's (Items and the pause set both and clear them as they close; the map lives elsewhere, and goes on). The
// same two bits are set here as the tree's walk comes to that node, with a bit of the port's beside them (the walk looks at
// those two alone), so a stop of ours is known for one after a save state too, whatever was up as it was made. Not in an online
// room (the others play on). A touch on the touch screen's row of buttons or its slots (Gear, Items, the bell: each the
// game's own, some answered by the world) lets it go first.
namespace {
const GameAddr kWalk{0x00490BD8u}, kWorldUpdate{0x001E30D0u};
constexpr uint32_t kStopped = 3u, kOurs = 1u << 30;
uint32_t world_node;                        // (the game's thread: the hooks')
std::atomic<double> stop_not_until{0.0};    // (a touch lets it go for so long)
bool StopWanted() {
    if (!P::map_pauses.load(std::memory_order_relaxed) || !MapPanelShown() || P::original.load(std::memory_order_relaxed)) return false;
    if (Seconds() < stop_not_until.load(std::memory_order_relaxed) || WarpMap() || Dimmed()) return false;
    return !CoopNet::Active() || CoopNet::GetStatus().phase != CoopNet::InRoom;
}
void WorldUpdateHook(CPU* c) { world_node = c->r[5]; }   // (called from the walk: r5 the node)
void WalkHook(CPU* c) {
    const uint32_t node = c->r[0], flags = rd32(node + 0x44);
    if (node != world_node && !(flags & kOurs)) return;
    if (StopWanted()) {
        if (flags & kStopped) return;   // (stopped: ours already, or the game's own)
        wr32(node + 0x44, flags | kStopped | kOurs);
        std::fprintf(stderr, "[state] the game stopped: the map is up\n");
    } else if (flags & kOurs) {
        const bool menu = FrameKind() == FrameMenu;   // (Items or Gear open: the stop is the game's by now)
        wr32(node + 0x44, flags & ~(kOurs | (menu ? 0u : kStopped)));
        std::fprintf(stderr, "[state] the game goes on%s\n", menu ? " to its menu" : "");
    }
}
void InstallMapStop() {
    // (the walk's first instructions as this game has them: push {r4-r6, lr}; mov r5, r0; ldr r0, [r0, #0x44])
    if (!kWalk || !kWorldUpdate || rd32(kWalk) != 0xE92D4070u || rd32(kWalk + 4) != 0xE1A05000u || rd32(kWalk + 8) != 0xE5900044u) {
        std::fprintf(stderr, "albw: the game's tasks are not walked where this game walks them: it goes on while the map is up\n");
        return;
    }
    rt_add_call_hook(kWalk, WalkHook);
    rt_add_call_hook(kWorldUpdate, WorldUpdateHook);
}
}  // namespace
// input.c: a touch the game gets, the pointer's, a button's or the mouse's
extern "C" void albw_touch_note(int x, int y) {
    bool own = y >= kRowTop;
    for (const Slot& s : kSlots) own |= std::hypot(static_cast<float>(x) - s.x, static_cast<float>(y) - s.y) < s.r;
    if (own) stop_not_until.store(Seconds() + .6, std::memory_order_relaxed);
}

// touch_controls.cpp (#45): what the game shows, which says what the touch controls are (albw.h). Where nothing of the touch
// screen's is up before a file is played (the title, the story in paintings, the opening) the game waits for A
extern "C" int albw_touchpad_mode(void) {
    if (P::original.load(std::memory_order_relaxed)) return ALBW_TOUCH_3DS;
    switch (FrameKind()) {
    case FrameTitle: case FrameStory: return ALBW_TOUCH_TAP;
    case FrameNone: if (phase.load(std::memory_order_relaxed) != PhaseGame) return ALBW_TOUCH_TAP; break;
    case FrameMenu:
        if (ItemGoingIn()) return ALBW_TOUCH_TALK;
        return EquipScreen() != Equip::None ? ALBW_TOUCH_EQUIP : ALBW_TOUCH_MENU;
    case FramePlay: if (MapPanelShown()) return ALBW_TOUCH_MAP; break;
    default: break;
    }
    float lo, hi;   // (a talk window; a shop's leaves the touch screen lit)
    return Dimmed() || DialogNow(&lo, &hi) ? ALBW_TOUCH_TALK : ALBW_TOUCH_PLAY;
}

// input.c: the right stick is the pointer's (1: over a menu), the sticks both are (2: the touch screen pulled up), or
// neither (0)
extern "C" int albw_pointer_stick(void) {
    if (!OverlayShown() || P::original.load(std::memory_order_relaxed) || albw_overlay_visible()) return 0;
    return MapPanelShown() ? 2 : 1;
}

// ---- the game's cheats and fixes (main.c): none yet for this game ----
// ---- the CHEATS tab ----
// Invincible rewrites two instructions while it is on (the originals back when off), as the community's Action Replay
// code for the North American game does: Link's damage state read as 2 and the branch past the hit taken always
// (0x292878, 0x53F420; the running release's: release.h). The functions holding them run on the interpreter
// (rt_code_patchable), which reads the words as memory has them, so a switch takes effect at once. Max rupees keeps the
// rupee count (the file's, u16 at the game's PlayerData (*0x70FB60) +0x10 -> +0x4FC, 0x168B5FA8 in the North American
// game; the Maiamai found, at most 100, is at +0xC) at 9999 while the counts there look like the game's. Infinite energy
// keeps the purple gauge (f32 at PlayerData +0x28 -> +0x3F70, 0x168B9FC8: each frame the game adds 1 and clamps it to its
// full, 900 in a save from the end of the game; an item takes 75) full: when turned on, and after a save state, it is set
// far above so the game clamps it to its own full, which is then held. (The Action Replay code's energy patch, 0x54627C,
// changes only a computation of the gauge's share here: the gauge still drained.) Each applied once a presented frame.
namespace {
struct CodeCheat { uint32_t flag, address, original, replacement; };
constexpr CodeCheat kCodeCheats[] = {
    {ALBW::Cheats::Invincible, 0x292878, 0xE5D4007Fu, 0xE3A00002u},       // ldrb r0, [r4, #0x7f] -> mov r0, #2
    {ALBW::Cheats::Invincible, 0x53F420, 0x0A00000Du, 0xEA00000Du},       // beq -> b
};
constexpr uint32_t kPlayerData = 0x0070FB60u;   // (the game's PlayerData: its counts are found through it, wherever the heap put them)
constexpr uint32_t kCountsAt = 0x10, kRupeesOff = 0x4FC, kMaiamaiOff = 0x508, kGaugeAt = 0x28, kEnergyOff = 0x3F70;
bool cheats_ok;
uint16_t Rd16(uint32_t a) { uint16_t v; std::memcpy(&v, g_mem + a, 2); return v; }
// PlayerData's +`at` pointer plus `off`, when everything on the way is mapped memory; 0 otherwise (no game yet)
uint32_t PlayerField(uint32_t at, uint32_t off, uint32_t size) {
    const uint32_t pd_at = Rel(kPlayerData);
    const uint32_t pd = pd_at && k_region_state(pd_at) ? rd32(pd_at) : 0;
    if (pd < 0x00100000u || !k_region_state(pd + at)) return 0;
    const uint32_t base = rd32(pd + at);
    if (base < 0x00100000u || !k_region_state(base + off) || !k_region_state(base + off + size - 1)) return 0;
    return base + off;
}
// Straight movement (the CONTROLS tab, off by default; #44): the game adds 5 degrees to the stick's direction wherever it
// turns it into Link's (0x54C998, 0x54CB00), so up went up and a little left, right went right and a little up. It keeps
// them in one word, set as it starts and never again (0x5E333C): 0 there, or the game's own. The word is part of a save
// state, so it is looked at each frame; any other value there is not this word, and is left alone.
void StraightStick() {
    constexpr uint32_t kOwn = 0x038E38E4;   // (5 of 360 degrees, of a whole turn's 2^32)
    const uint32_t at = Rel(0x00710DBCu);
    if (!at || !k_region_state(at)) return;
    const bool on = P::straight_stick.load(std::memory_order_relaxed);
    const uint32_t now = rd32(at);
    static bool own_seen = false;   // (0 before the game has set it)
    if (now == kOwn) own_seen = true;
    if (!own_seen || (now != kOwn && now != 0) || now == (on ? 0 : kOwn)) return;
    wr32(at, on ? 0 : kOwn);
    static int told = 0;
    if (told != (on ? 1 : 0)) { told = on ? 1 : 0; std::fprintf(stderr, "[settings] straight movement %s\n", on ? "on: the stick's direction as it is" : "off: the game's own 5 degrees"); }
}
void ApplyCheats() {
    {   // PWR_ALBW_PLAYERDBG=1: the player's data each second (a test)
        static int dbg = -1; static double last;
        if (dbg < 0) dbg = std::getenv("PWR_ALBW_PLAYERDBG") != nullptr;
        if (dbg && Seconds() - last >= 1.0) {
            last = Seconds();
            const uint32_t pd = k_region_state(Rel(0x0070FB60u)) ? rd32(Rel(0x0070FB60u)) : 0;
            const uint32_t pl = pd && k_region_state(pd) ? rd32(pd + 0x10) : 0, ac = pd && k_region_state(pd) ? rd32(pd + 0x14) : 0;
            std::fprintf(stderr, "playerdbg: PlayerData %08x player %08x action %08x", pd, pl, ac);
            if (pl && k_region_state(pl + 0x598)) std::fprintf(stderr, " hp %u of %u", g_mem[pl + 0x598], g_mem[pl + 0x599]);
            if (ac && k_region_state(ac + 0x42)) std::fprintf(stderr, " action id %d", static_cast<int16_t>(rd16(ac + 0x42)));
            const uint32_t cm = k_region_state(Rel(0x00708998u)) ? rd32(Rel(0x00708998u)) : 0;
            std::fprintf(stderr, " camera mgr %08x\n", cm);
        }
    }
    StraightStick();
    if (!cheats_ok) return;
    const uint32_t on = ALBW::Cheats::enabled.load(std::memory_order_relaxed);
    static uint32_t told;
    for (const auto& c : kCodeCheats) {   // (the release's address and words: release.h)
        const uint32_t at = Rel(c.address);
        const uint32_t want = albw_word(c.address, (on & c.flag) ? c.replacement : c.original);
        if (rd32(at) != want) wr32(at, want);
    }
    if (const uint32_t kEnergy = PlayerField(kGaugeAt, kEnergyOff, 4)) {   // the energy gauge
        static float full = 0.f;
        static uint32_t seen_loads = ~0u;
        const bool want = (on & ALBW::Cheats::InfiniteEnergy) != 0;
        float v;
        std::memcpy(&v, g_mem + kEnergy, 4);
        const bool plausible = v >= 0.f && v <= 100000.f;
        if (!want || !plausible) full = 0.f;
        else if (full == 0.f || seen_loads != albw_state_loads()) {   // (just turned on, or a state loaded: the game's own full again)
            seen_loads = albw_state_loads();
            const float above = 100000.f;
            std::memcpy(g_mem + kEnergy, &above, 4);
            full = -1.f;   // (learned from the next frames)
        } else if (full < 0.f) {
            if (v < 100000.f) full = v;   // the game clamped it
        } else {
            if (v > full && v < 100000.f) full = v;
            if (v < full) std::memcpy(g_mem + kEnergy, &full, 4);
        }
    }
    const uint32_t kRupees = PlayerField(kCountsAt, kRupeesOff, 2), kMaiamai = kRupees ? kRupees + (kMaiamaiOff - kRupeesOff) : 0;
    {   // PWR_ALBW_SET_RUPEES=<count>[,<seconds>] (a test): the rupees set once that long after the start (10 s), the
        // game's count rolling to it (its counts at the HUD's upper right: the HUD tab's Counters)
        static int want = -2;
        static double after, t0;
        if (want == -2) {
            want = -1;
            t0 = Seconds();
            if (const char* e = std::getenv("PWR_ALBW_SET_RUPEES")) {
                want = std::atoi(e);
                const char* c = std::strchr(e, ',');
                after = c ? std::atof(c + 1) : 10.0;
            }
        }
        if (want >= 0 && kRupees && Seconds() - t0 > after) {
            const uint16_t v = static_cast<uint16_t>(want);
            std::memcpy(g_mem + kRupees, &v, 2);
            std::fprintf(stderr, "test: the rupees set to %u\n", static_cast<unsigned>(v));
            want = -1;
        }
    }
    if ((on & ALBW::Cheats::MaxRupees) && kRupees) {
        const uint16_t rupees = Rd16(kRupees), maiamai = Rd16(kMaiamai);
        if (rupees < 9999 && maiamai <= 100) {
            const uint16_t v = 9999;
            std::memcpy(g_mem + kRupees, &v, 2);
        }
    }
    if ((on ^ told) & (ALBW::Cheats::Invincible | ALBW::Cheats::InfiniteEnergy | ALBW::Cheats::MaxRupees)) {
        std::fprintf(stderr, "[cheats] invincible %s, infinite energy %s, max rupees %s\n", (on & ALBW::Cheats::Invincible) ? "on" : "off",
                     (on & ALBW::Cheats::InfiniteEnergy) ? "on" : "off", (on & ALBW::Cheats::MaxRupees) ? "on" : "off");
        told = on;
    }
}
}  // namespace
extern "C" void albw_sm3dl_cheats_reset(void) {}
extern "C" void albw_sm3dl_cheats_install(void) {
    uint32_t words[std::size(kCodeCheats)];
    int n = 0;
    for (const auto& c : kCodeCheats) {
        const uint32_t at = Rel(c.address);
        if (!at || rd32(at) != albw_word(c.address, c.original)) {
            std::fprintf(stderr, "[cheats] the game's code is not as expected at 0x%06X: Invincible and Infinite energy are off\n", at);
            return;
        }
        words[n++] = at;
    }
    rt_code_patchable(words, static_cast<uint32_t>(n));
    cheats_ok = true;
}
// ---- the whole view drawn: the game's culling set up for it ----
// The game draws only what lies within its culling volume (the field's ground in pieces, its actors): four planes it
// builds each frame at 0x3FB1D0 from the corners of its cameras' frusta (r1 and r2: the two eyes' projections for the
// stereoscopic 3D, turned for the top screen as the shaders get them: (0, cot, z, 0), (-cot / aspect, 0, z, 0), ...),
// put back into the world through the view (0x421398 makes a plane of three corners). The projection the picture is
// drawn with is another, and widening it (below) left this volume at the 3DS's 5:3: at 21:9 the field's pieces beyond
// it stayed out, black wedges at the view's sides coming and going as Link walked (2026-12-09, the user's clip). With
// widescreen (and "Draw only the 3DS's view" off) the planes are built from copies of the two projections made G times
// wider across (G: the view's aspect over the 3DS's, and 4% more so a piece is in before it shows), so the game culls
// for the whole view; the picture keeps the game's own projection (the renderer's squeeze shows the rest). The copies
// go below the stack pointer (the function and those it calls use less than 0x200 bytes of stack). Its other volumes
// (a 4:3 camera's, any not at 5:3) are left alone. PWR_ALBW_WIDE_CULLING=0: off (a test).
namespace {
const GameAddr kBuildCulling{0x3FB1D0};   // (the North American game's; the running release's: release.h)
float Fs(uint32_t w) { float f; std::memcpy(&f, &w, 4); return f; }
uint32_t Ws(float f) { uint32_t w; std::memcpy(&w, &f, 4); return w; }
float WideGain() {   // G: how many times wider than the 3DS's the view is (1: not wider, or the 3DS's view kept)
    if (!P::enabled.load(std::memory_order_relaxed) || P::original.load(std::memory_order_relaxed) ||
        !P::wide_culling.load(std::memory_order_relaxed)) return 1.f;
    const float native = 400.f / 240.f, view = P::view_aspect.load(std::memory_order_relaxed);
    return view > native + .01f ? view / native : 1.f;
}
// Z: how many times wider the camera is made by the camera zoom (DISPLAY's Camera zoom below 1: the camera pulled
// back), 1 when not; ZoomIn: how many times closer (above 1)
float ZoomOut() {
    if (!P::enabled.load(std::memory_order_relaxed) || P::original.load(std::memory_order_relaxed)) return 1.f;
    const float z = P::world_zoom.load(std::memory_order_relaxed);
    return z > 0.f && z < .999f ? 1.f / z : 1.f;
}
float ZoomFactor() {   // the frustum's scale: 1/zoom (wider below 1, narrower above)
    if (!P::enabled.load(std::memory_order_relaxed) || P::original.load(std::memory_order_relaxed)) return 1.f;
    const float z = P::world_zoom.load(std::memory_order_relaxed);
    return z > .3f && z < 3.f ? 1.f / z : 1.f;
}
bool TurnedProjection(uint32_t a) {   // a world camera's projection at the 3DS's 5:3, turned for the top screen
    if (a < 0x00100000u || !k_region_state(a) || !k_region_state(a + 63)) return false;
    const float p01 = Fs(rd32(a + 4)), p10 = Fs(rd32(a + 0x10));
    return Fs(rd32(a)) == 0.f && Fs(rd32(a + 0x14)) == 0.f && p01 > 0.f && p10 < 0.f && std::fabs(p01 / -p10 - 400.f / 240.f) < .01f;
}
std::atomic<uint32_t> culling_widened{0};
// the world camera as the game last culled with it: its place and the way back from what it looks at (r3: its turned
// axes and its place, 3 x 4), and how many times it was seen (neighbours.cpp; on the game's thread, as that)
float world_cam[6];
unsigned world_cam_seen;
std::mutex world_view_lock;   // (the whole of it, for the names over the other players: coop.cpp, on the overlay's thread)
float world_view[12], world_view_cot;
void WidenCulling(CPU* c) {
    const float g = WideGain(), z = ZoomOut(), across = g * z, up = z;
    if (TurnedProjection(c->r[1]) && c->r[3] >= 0x00100000u && k_region_state(c->r[3]) && k_region_state(c->r[3] + 47)) {
        float m[12];
        for (uint32_t i = 0; i < 12; i++) m[i] = Fs(rd32(c->r[3] + 4 * i));
        const float len = m[2] * m[2] + m[6] * m[6] + m[10] * m[10];
        if (std::fabs(len - 1.f) < .01f) {
            for (int i = 0; i < 3; i++) { world_cam[i] = m[4 * i + 3]; world_cam[3 + i] = m[4 * i + 2]; }
            world_cam_seen++;
            std::lock_guard<std::mutex> g(world_view_lock);
            std::memcpy(world_view, m, sizeof m);
            world_view_cot = Fs(rd32(c->r[1] + 4));
        }
    }
    if (!(across > 1.f) || !TurnedProjection(c->r[1]) || !TurnedProjection(c->r[2])) return;
    const float k = 1.f / (across * 1.04f), kv = up > 1.f ? 1.f / (up * 1.04f) : 1.f;
    uint32_t copy = (c->r[13] - 0x400u) & ~15u;
    for (int m = 1; m <= 2; m++, copy += 64) {
        for (uint32_t i = 0; i < 64; i += 4) wr32(copy + i, rd32(c->r[m] + i));
        wr32(copy + 0x10, Ws(Fs(rd32(copy + 0x10)) * k));   // -cot / aspect: the half width wider
        wr32(copy + 0x18, Ws(Fs(rd32(copy + 0x18)) * k));   // its shift (an eye's): the middle where it was
        if (kv < 1.f) {                                     // the zoom: the half height too
            wr32(copy + 0x04, Ws(Fs(rd32(copy + 0x04)) * kv));
            wr32(copy + 0x08, Ws(Fs(rd32(copy + 0x08)) * kv));
        }
        c->r[m] = copy;
    }
    if (!culling_widened.fetch_add(1)) std::fprintf(stderr, "albw: the game culls for the whole view (%.2f times the 3DS's width)\n", across);
}
// The camera zoom (DISPLAY's Camera zoom, 0.5 to 1.5, in play; 0.7 by default): the game's own world camera made 1/zoom as wide and as
// tall, so the game draws the world (and its effects, shadows and passes) as for a camera pulled back or brought closer,
// and culls for it (WidenCulling, which takes the zoom too). Each frame the game gives the camera its frustum at the near
// plane as arguments, s0-s3 = top, bottom, left, right: to 0x494EAC, which keeps them, and to 0x57EFC0, which builds the
// projection the world's shaders get (c86-c89: 20 degrees up the screen at 5:3; near 0.2, far 5000). A 5:3 frustum is
// scaled about its middle on entry to both; others (the menus' cameras, a 4:3 one) are left alone. The renderer draws
// what the game drew: the aspect stays the 3DS's, so nothing is undone (pica_sw.c pica_world_gain).
// (A test, PWR_ALBW_WIDE_CAMERA=1: the picture's projection widened to the view's aspect too, which the renderer undoes
// across: not needed for the culling, and a full-screen light pass sized to the game's own view left the sides darker,
// ~170 against ~200, 2026-12-08.)
const GameAddr kSetFrustum{0x494EAC}, kBuildProjection{0x57EFC0};
bool wide_camera_test = false;
void FrustumHook(CPU* c) {
    const float zf = ZoomFactor(), g = wide_camera_test ? WideGain() : 1.f, native = 400.f / 240.f;
    if (zf == 1.f && g == 1.f) return;
    const float t = Fs(c->s[0]), b = Fs(c->s[1]), l = Fs(c->s[2]), r = Fs(c->s[3]);
    if (!(t - b > 0.f) || !(r - l > 0.f) || std::fabs((r - l) / (t - b) - native) > .01f) return;
    const float mid = (l + r) * .5f, half = (r - l) * .5f * g * zf, vmid = (t + b) * .5f, vhalf = (t - b) * .5f * zf;
    c->s[0] = Ws(vmid + vhalf);
    c->s[1] = Ws(vmid - vhalf);
    c->s[2] = Ws(mid - half);
    c->s[3] = Ws(mid + half);
}
}  // namespace
// neighbours.cpp: the world camera's place (3) and the way back from what it looks at (3), and how many times it was seen
extern "C" unsigned albw_world_camera(float out[6]) {
    std::memcpy(out, world_cam, sizeof world_cam);
    return world_cam_seen;
}
// coop.cpp: the world camera's axes and place (3 x 4, as culled with) and the cotangent of half its height, the zoom in it
extern "C" int albw_camera_view(float m[12], float* cot) {
    std::lock_guard<std::mutex> g(world_view_lock);
    std::memcpy(m, world_view, sizeof world_view);
    *cot = world_view_cot / ZoomFactor();
    return world_view_cot > 0.f;
}
// pica_sw.c screen_quad_probe: the camera zoom's frustum scale now (1/zoom; 1 when none), a layer about the camera put back
// at the 3DS's framing by it
extern "C" float albw_zoom_factor(void) { return ZoomFactor(); }
extern "C" void albw_sm3dl_fixes_install(void) {
    { extern void albw_rumble_install(void); albw_rumble_install(); }   // (rumble_glue.cpp: the sound-effect cues)
    { extern void albw_neighbours_install(void); albw_neighbours_install(); }   // (neighbours.cpp: the terrain past the area)
    { extern void albw_coop_install(void); albw_coop_install(); }   // (coop.cpp: the other players' Links)
    { extern void albw_messages_install(void); albw_messages_install(); }   // (font_glyphs.cpp: the delete prompt's buttons)
    InstallMapStop();
    // (the function's first instructions as this game has them: push {r4-r7, lr}; mov r4, r0)
    const char* cull = std::getenv("PWR_ALBW_WIDE_CULLING");
    if (cull && *cull == '0') std::fprintf(stderr, "albw: the game culls for the 3DS's view (PWR_ALBW_WIDE_CULLING=0)\n");
    else if (!kBuildCulling || rd32(kBuildCulling) != 0xE92D40F0u || rd32(kBuildCulling + 4) != 0xE1A04000u)
        std::fprintf(stderr, "albw: the game's culling is not built where this game builds it: it culls for the 3DS's view\n");
    else {
        rt_add_call_hook(kBuildCulling, WidenCulling);
        std::fprintf(stderr, "albw: the game's culling set up for the view as it is (0x%06X)\n", static_cast<uint32_t>(kBuildCulling));
    }
    // (both functions' first instructions as this game has them: add r2, r0, #0x9c (the frustum's place); vldr s0, [r0, #0xa8])
    if (!kSetFrustum || !kBuildProjection || rd32(kSetFrustum) != 0xE280209Cu || rd32(kBuildProjection) != 0xED900A2Au) {
        std::fprintf(stderr, "albw: the camera's frustum is not set where this game sets it: no camera zoom\n");
        return;
    }
    const char* on = std::getenv("PWR_ALBW_WIDE_CAMERA");
    wide_camera_test = on && *on == '1';
    rt_add_call_hook(kSetFrustum, FrustumHook);
    rt_add_call_hook(kBuildProjection, FrustumHook);
    std::fprintf(stderr, "albw: the world camera's frustum hooked for the camera zoom (0x%06X, 0x%06X)%s\n", static_cast<uint32_t>(kSetFrustum),
                 static_cast<uint32_t>(kBuildProjection),
                 wide_camera_test ? "; widened to the view's aspect too (PWR_ALBW_WIDE_CAMERA=1)" : "");
}


// gsp.c, at a memory fill: the top screen's clear color (3DNewLand's world maps changed theirs; this game's is kept)
extern "C" uint32_t albw_top_clear(uint32_t value) { return value; }
