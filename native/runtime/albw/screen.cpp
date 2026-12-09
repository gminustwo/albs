// Super Mario 3D Land on one screen: the top screen's picture fills the window at the view's aspect, and nothing of
// the touch screen is ever shown (its menus are the game's own draws drawn again into the top screen: pica.c's overlay,
// which this decides on). The scene the game is in comes from the stage it loads (layered_fs.cpp, albw_scene_note): the
// title, a world map (CourseSelect), a cutscene (Demo) or a course.
//
// The runtime's interface is msr2ds's compositor's (albw.h): the view's layout and squeeze, the pad's menus layout, and
// the touch screen's hooks, which do nothing here.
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

extern "C" int albw_overlay_visible(void);   // overlay_host.cpp
extern "C" int albw_course_shown(void);      // (below: the touch screen draws a course's HUD)

namespace P = ALBW::Presentation;

namespace {

// ---- the scene, from the stage the game loads ----
std::mutex scene_lock;
std::string scene_name;                    // "CourseSelectW1", "TitleStage"... (the stage file's name to "Stage")
std::atomic<int> scene_kind{ALBW_SCENE_BOOT};
std::atomic<int> scene_area{0};            // the stage file's number (Map1, Map2: the course's areas)

int KindOf(const std::string& name) {
    if (name.rfind("Title", 0) == 0) return ALBW_SCENE_TITLE;
    if (name.rfind("CourseSelect", 0) == 0) return ALBW_SCENE_MAP;
    if (name.rfind("Demo", 0) == 0) return ALBW_SCENE_DEMO;
    return ALBW_SCENE_COURSE;
}

// ---- the view ----
float view_aspect = 0.f;   // the view's aspect, easing to the wanted one; 0: not yet
double last_now = 0.0;

// The view's aspect for a window: with widescreen, the window's own between 16:10 and 32:9 (ultrawide and 16:10 as the
// settings allow, else 16:9), the world drawn for it (the squeeze, albw_world_scale, and the camera's wider field of
// view); in 4:3 mode 4:3 (the 3DS's width, the camera's field of view taller: a quarter more above and below); without
// either, the 3DS's 5:3.
bool MapFrame();   // (below: the touch screen shows a world map)

float ViewAspectWanted(float ww, float wh) {
    if (P::aspect_4_3.load(std::memory_order_relaxed)) return P::FourThreeAspect;
    if (!P::widescreen.load(std::memory_order_relaxed)) return P::NativeAspect;
    if (wh <= 0.f) return P::WideAspect;
    const float lo = P::fill_16_10.load(std::memory_order_relaxed) ? P::TallAspect : P::WideAspect;
    // (a world map as wide as the rest: zoomed in to its 16:9 width, MapZoom)
    const float hi = P::ultrawide.load(std::memory_order_relaxed) ? P::UltraAspect : P::WideAspect;
    return std::clamp(ww / wh, lo, hi);
}

// A world map at the game's own framing in every view: the world's camera, widened for the whole view
// (albw/camera_fov.cpp), draws its scenery to the sides. It had been zoomed in by the view's width over 16:9's, to keep
// the game's clear color (blue) out where the map's sky ends at the first course's end, which in an ultrawide view
// framed Mario too close (2026-12-05, the user: "the level select screen is zoomed in too far"); that corner is the sky's
// color now (albw_top_clear). PWR_ALBW_MAP_ZOOM=1: zoomed as before (a test).
}  // namespace
// gsp.c, at a memory fill: the top screen's clear color on a world map. Super Mario 3D Land clears it pure blue
// (0x0000FFFF, RGBA8), which its sky always covers on the 3DS; past the map's sky, in a view wider than the 3DS's, it
// is the pale blue of the sky's edge (209, 251, 255) instead.
extern "C" uint32_t albw_top_clear(uint32_t value) {
    return value == 0x0000FFFFu && !P::original.load(std::memory_order_relaxed) && MapFrame() ? 0xD1FBFFFFu : value;
}
namespace {
float MapZoom(float aspect) {
    static const bool zoom = std::getenv("PWR_ALBW_MAP_ZOOM") != nullptr;
    return zoom && MapFrame() && aspect > P::WideAspect ? aspect / P::WideAspect : 1.f;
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

}  // namespace

// ---- the scene (layered_fs.cpp, as the game reads a stage file whole) ----
extern "C" void albw_scene_note(const char* path) {
    static const char kStages[] = "StageData/";   // (layered_fs.cpp's paths have no leading slash)
    if (path && *path == '/') path++;
    if (!path || std::strncmp(path, kStages, sizeof kStages - 1)) return;
    std::string file = path + sizeof kStages - 1;
    const size_t stage = file.find("Stage");
    if (stage == std::string::npos) return;
    const std::string name = file.substr(0, stage);
    const char* digits = file.c_str() + stage;
    while (*digits && !(*digits >= '0' && *digits <= '9')) digits++;
    const int area = std::atoi(digits);
    const int kind = KindOf(name);
    std::lock_guard<std::mutex> guard(scene_lock);
    if (name != scene_name || area != scene_area.load()) {
        std::fprintf(stderr, "[state] scene: %s%s, area %d (%s)\n", name.c_str(), "Stage", area,
                     kind == ALBW_SCENE_TITLE ? "title" : kind == ALBW_SCENE_MAP ? "world map" : kind == ALBW_SCENE_DEMO ? "cutscene" : "course");
        scene_name = name;
    }
    scene_area.store(area, std::memory_order_relaxed);
    scene_kind.store(kind, std::memory_order_relaxed);
}

extern "C" int albw_scene(void) { return scene_kind.load(std::memory_order_relaxed); }

extern "C" int albw_scene_name(char* out, int size) {
    std::lock_guard<std::mutex> guard(scene_lock);
    if (size > 0) std::snprintf(out, static_cast<size_t>(size), "%s", scene_name.c_str());
    return static_cast<int>(scene_name.size());
}

// ---- the single screen (video.c) ----
extern "C" void albw_single_layout(float ww, float wh, float top[4], float panel[4]) {
    Layout(ww, wh, top);
    panel[0] = panel[1] = panel[2] = panel[3] = 0.f;   // the touch screen is never shown
}

extern "C" void albw_set_single(int on) { P::enabled.store(on != 0, std::memory_order_relaxed); }
extern "C" int albw_single(void) { return P::enabled.load(std::memory_order_relaxed); }
extern "C" int albw_panel_visible(void) { return 0; }
extern "C" int albw_panel_touch(float, float, float, float, int*, int*) { return 0; }
extern "C" int albw_world_in_play(void) {
    const int k = scene_kind.load(std::memory_order_relaxed);
    return albw_course_shown() || k == ALBW_SCENE_MAP;   // (a course by its HUD: the scene is not read again after a state)
}
extern "C" int albw_beams_held(void) { return 0; }
extern "C" int albw_menu_live(void) { return 0; }

extern "C" void albw_world_scale(float* sx, float* sy) {
    const float zoom = P::world_zoom.load(std::memory_order_relaxed);
    *sx = P::ViewScaleV() * zoom;   // clip x is the screen's vertical (the 3DS's top screen is turned)
    *sy = P::ViewScale() * zoom;
}

// The world's shift with its zoom (a world map's, MapZoom): zoomed about a point near the view's bottom (clip x -0.8; x runs
// up the screen from -1), so what is cut is mostly sky and Mario, low in the map's view, stays whole (zoomed about the
// middle, 32:9's 2x cut him off at the bottom)
extern "C" void albw_world_shift(float* ox, float* oy) {
    const float zoom = P::world_zoom.load(std::memory_order_relaxed);
    *ox = .8f * (zoom - 1.f);   // x' = (x - f) zoom + f, f = -0.8
    *oy = 0.f;
}

extern "C" int albw_original(void) { return P::original.load(std::memory_order_relaxed) ? 1 : 0; }   // (3DS mode: video.c's layouts)
extern "C" int albw_wide_culling(void) { return P::wide_culling.load(std::memory_order_relaxed) ? 1 : 0; }   // (the renderer, per draw)
extern "C" float albw_view_floor(void) { return P::ViewFloor(); }   // (the narrowest view at its full height: pica_world_gain)

extern "C" void albw_ui_scale(float* sx, float* sy) {
    *sx = P::ViewScaleV();
    *sy = P::ViewScale();
}

// Each presented frame: the view's aspect eased to the one wanted (~0.3 s), the pad's layout for the scene. Nothing is
// drawn over the top screen here.
extern "C" void albw_compose(const uint8_t* bottom, double now_s, unsigned buttons, float ww, float wh, AlbwFrame* out) {
    (void)bottom; (void)buttons;
    {   // the log: where the player is, on each change (a course by its HUD, a menu by the touch screen's: right after a
        // save state too, which reads no stage file for the "scene:" lines), after it has held for half a second
        static int shown = -1, pending = -1;
        static double since;
        const int course = albw_course_shown(), menu = albw_overlay_menu_shown();
        const int kind = scene_kind.load(std::memory_order_relaxed);
        const int where = course ? (menu ? 1 : 0) : menu ? 2 : kind == ALBW_SCENE_MAP ? 3 : kind == ALBW_SCENE_TITLE ? 4 :
                          kind == ALBW_SCENE_DEMO ? 5 : kind == ALBW_SCENE_COURSE ? 6 : 7;
        if (where != pending) { pending = where; since = now_s; }
        if (pending != shown && now_s - since >= .5) {
            static const char* const names[] = {"in a course", "a course's pause menu", "a menu", "the world map", "the title",
                                                "a cutscene", "a course, its HUD not shown yet (its start)", "elsewhere"};
            shown = pending;
            std::fprintf(stderr, "[state] %s\n", names[shown]);
        }
    }
    const float want = ViewAspectWanted(ww, wh);
    const double dt = last_now > 0.0 ? std::clamp(now_s - last_now, 0.0, 0.1) : 0.0;
    last_now = now_s;
    if (view_aspect <= 0.f || dt <= 0.0) view_aspect = want;
    else if (view_aspect != want) {
        const float step = static_cast<float>(dt / 0.3) * std::fabs(want - view_aspect) + 0.002f;
        view_aspect = view_aspect < want ? std::min(want, view_aspect + step) : std::max(want, view_aspect - step);
    }
    P::view_aspect.store(view_aspect, std::memory_order_relaxed);
    {   // a world map's zoom (MapZoom), eased as the view's aspect is; otherwise the game's own camera
        static float zoom = 1.f;
        const float want_zoom = MapZoom(view_aspect);
        if (dt <= 0.0) zoom = want_zoom;
        else if (zoom != want_zoom) {
            const float step = static_cast<float>(dt / 0.3) * std::fabs(want_zoom - zoom) + 0.002f;
            zoom = zoom < want_zoom ? std::min(want_zoom, zoom + step) : std::max(want_zoom, zoom - step);
        }
        P::world_zoom.store(zoom, std::memory_order_relaxed);
    }
    // the pad's layout: an Xbox or PlayStation pad chooses with its bottom face button where the game waits for a
    // choice (the title, the files, a world map, the menus the overlay shows), and plays with the game's layout in a
    // course (its bottom button B: jump, its right one A: jump too)
    const int menu = albw_overlay_menu_shown() || !albw_course_shown();
    albw_buttons_state(menu, menu);
    float top[4];
    Layout(ww, wh, top);
    out->top[0] = top[0]; out->top[1] = top[1]; out->top[2] = top[2]; out->top[3] = top[3];
    out->panel[0] = out->panel[1] = out->panel[2] = out->panel[3] = 0.f;
    out->quads = nullptr;
    out->count = 0;
}

// ---- the touch screen's hooks: nothing of it is shown or touched here ----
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
// let go after they close (overlay.cpp SetVisible), so the button that closed them goes no further. Samus Returns'
// touch navigation gave it back; without it here, the game never got its input again (2026-12-05, the user: "I made
// some changes in the menu while the game was playing and i became unable to control mario").
extern "C" void albw_touch_frame(float, float, int any_held) {
    if (P::block_game_input.load(std::memory_order_relaxed) && !any_held && !albw_overlay_visible()) {
        P::block_game_input = false;
        std::fprintf(stderr, "[input] the game has the controls again (the settings closed, nothing held)\n");
    }
}
extern "C" int albw_input_blocked(void) { return P::block_game_input.load(std::memory_order_relaxed); }
extern "C" int albw_station_map(void) { return 0; }

// ---- Samus Returns' interface pictures (video.c asks for its atlases): none here ----
extern "C" unsigned albw_gui_atlas(int, const uint8_t**, uint32_t*, uint32_t*) { return 0; }

// ---- the touch screen's menu drawn on the top screen (pica.c sets it each frame it draws one) ----
namespace { std::atomic<int> overlay_menu{0}; }
extern "C" void albw_overlay_menu_set(int on) { overlay_menu.store(on, std::memory_order_relaxed); }
extern "C" int albw_overlay_menu_shown(void) { return overlay_menu.load(std::memory_order_relaxed); }

// ---- the HUD's edges in a wider view (pica_sw.c pica_top_ui_scale): clip units from the middle, the view's own, or with
// "HUD within 16:9" its middle 16:9's ----
extern "C" void albw_ui_edges(float* ex, float* ey) {
    *ex = 1.f;
    *ey = 1.f;
    const float aspect = P::view_aspect.load(std::memory_order_relaxed);
    if (P::hud_within_16_9.load(std::memory_order_relaxed) && aspect > P::WideAspect) *ey = P::WideAspect / aspect;
}

// pica.c: the touch screen's frame, told by its textures' keys (kept for albw_overlay_wanted; albw_overlay_textures)
namespace { std::mutex keys_lock; uint32_t frame_keys[64]; int frame_key_count; }
extern "C" void albw_overlay_textures(const uint32_t* keys, int count) {
    std::lock_guard<std::mutex> g(keys_lock);
    frame_key_count = std::min(count, 64);
    std::memcpy(frame_keys, keys, sizeof(uint32_t) * static_cast<size_t>(frame_key_count));
}

// ---- the touch screen's menus on the top screen (pica.c draws them again from the game's own draws) ----
// Shown while the touch screen holds something to choose or read: told by the textures its frame draws with (pica.c
// tex_key: their content, the same for every player): the yellow buttons of its menus (the files, the pause menu, the
// first start's menus), its dialog windows (the notices, "The file has been created.") and the file select's backdrop.
// Not the title's prompt and its controls guide (they lay over the title's logo; A or Start goes on). Never its HUD in a course (the course's name, the star medals, the lives, the item stock) or its
// world maps' course list. PWR_ALBW_OVERLAY=1 shows it always, =0 never (tests).
namespace {
constexpr uint32_t kMenuTextures[] = {
    0x4f79fdd0, 0x6f4d42ec, 0x0573b779, 0x4ea50f87, 0x9ff559b7, 0xad45bbfd, 0x171a67a3,   // the menus' buttons
    0xca1f3915, 0xafe5f24b, 0x6eda0dd8,                                                   // dialog windows
    0xc092a841, 0xe581d045,                                                               // the file select's backdrop
};
// The title's controls guide (its circle pad, B and L buttons, the wireless icon): as the curtain opens, the touch screen
// draws the file select's buttons, unseen, under it for three frames, and they were taken for the file select (the
// guide dimmed over the title for a tenth of a second, 2026-12-05). A frame with two of them is not a menu.
constexpr uint32_t kTitleGuide[] = {0xffb245fa, 0xaf0b94e4, 0xebe9c903, 0xdeba7f8d};
bool MenuTexture(uint32_t key) {
    for (uint32_t k : kMenuTextures) if (k == key) return true;
    return false;
}
bool MenuFrame() {   // the touch screen's frame draws a menu (its buttons or a dialog window)
    std::lock_guard<std::mutex> g(keys_lock);
    for (int i = 0; i < frame_key_count; i++) if (MenuTexture(frame_keys[i])) return true;
    return false;
}
std::atomic<bool> map_panel{false};   // a world map's touch screen pulled up (Select; albw_injected_touch)
bool MapPanelShown();                 // (below: with the world map's frame and no menu over it)
}
extern "C" int albw_overlay_wanted(void) {
    static int force = -2;
    if (force == -2) { const char* e = std::getenv("PWR_ALBW_OVERLAY"); force = e ? std::atoi(e) : -1; }
    if (force >= 0) return force;
    if (P::original.load(std::memory_order_relaxed)) return 0;   // (3DS mode: the touch screen is shown)
    if (MapPanelShown()) return 1;
    std::lock_guard<std::mutex> g(keys_lock);
    int guide = 0;
    for (int i = 0; i < frame_key_count; i++)
        for (uint32_t k : kTitleGuide) guide += frame_keys[i] == k;
    if (guide >= 2) return 0;
    for (int i = 0; i < frame_key_count; i++)
        for (uint32_t k : kMenuTextures) if (frame_keys[i] == k) return 1;
    return 0;
}
// Draws of the touch screen left out of its menu on the top screen (pica.c pica_overlay_skip), by their textures' keys,
// boxes (clip units: x from the bottom, -1, to the top, 1; y from the right, -1, to the left, 1) and order. A pause menu
// over a course or a world map shows its buttons and dialogs alone, on the game (2026-12-06, the user: "we don't need
// the top banner with W1-1 the coins and lives", and a world map's pause "pulls up the bottom screen"): everything the
// touch screen draws before the menu's first draw (pica.c: a draw with one of kMenuTextures) is left out (the course's
// HUD: the stocked item's ring and what is in it, the camera's arrows, the corner panel, the top bar's backdrop; a world
// map's tabs and course list), and after it, the course's top bar (x above 0.6: its name, star medals and lives, drawn
// over the menu) but a dialog's window. A world map's "HOME: Return to HOME Menu" line along the touch screen's bottom
// (x below -0.8) is never shown. PWR_ALBW_OVSKIP=<hex key>,... leaves those out instead, in any frame (tests).
namespace {
// the course's HUD on the touch screen, told by its textures' keys: drawn there only (its white corner panel, the camera's
// arrows, its top bar's backdrop, the stocked item's ring). Not its fonts or the star medal and lives icons: a file's
// details (the file select's Copy / Erase screen) draw those too, and it was taken for a course's pause, its details
// left out (2026-12-06, the user's Azahar clip).
constexpr uint32_t kCourseHud[] = {0x42bb2088, 0xb9677785, 0x7a9afa54, 0x43275a89};
bool CourseFrame() {   // the touch screen's frame holds the course's HUD (menus over it or not)
    std::lock_guard<std::mutex> g(keys_lock);
    int found = 0;
    for (int i = 0; i < frame_key_count; i++)
        for (uint32_t k : kCourseHud) found += frame_keys[i] == k;
    return found >= 2;
}
}
// A world map: its touch screen's textures (the worlds' tabs, the course marks), drawn there only
namespace {
constexpr uint32_t kMapTextures[] = {0x249082f4, 0x552492bd, 0x92fff6da, 0x146c412f, 0x96b0a9a9, 0xd14c4afc, 0xb912b655,
                                     0x2102ccb7, 0xa448ef7a};
bool MapFrame() {
    std::lock_guard<std::mutex> g(keys_lock);
    int found = 0;
    for (int i = 0; i < frame_key_count; i++)
        for (uint32_t k : kMapTextures) found += frame_keys[i] == k;
    return found >= 2;
}
}  // namespace
namespace {
bool MapPanelShown() { return map_panel.load(std::memory_order_relaxed) && MapFrame() && !MenuFrame(); }
}
// In a course: its HUD on the touch screen (a pause menu over it or not). Told by the frame, not the stage files read
// (albw_scene): a save state loads none.
extern "C" int albw_course_shown(void) { return CourseFrame() ? 1 : 0; }
extern "C" int albw_map_shown(void) { return MapFrame() ? 1 : 0; }   // (a world map: its touch screen's frame)
extern "C" int albw_overlay_menu_texture(uint32_t key) { return MenuTexture(key) ? 1 : 0; }
namespace {
bool NotebookFocused();                        // (below: the file select's selection on a notebook)
constexpr uint32_t kCornerMarksKey = 0x0a82e8f0;   // the game's selection marks (corners) on the file select
}
extern "C" int albw_overlay_hidden_texture(uint32_t key, float x0, float x1, float y0, float y1, int after_menu) {
    (void)y0; (void)y1;
    static std::vector<uint32_t> test;
    static int read = 0, testing = 0;
    if (!read) {
        read = 1;
        if (const char* e = std::getenv("PWR_ALBW_OVSKIP")) {
            testing = 1;
            for (const char* p = e; *p;) {
                char* end;
                const unsigned long k = std::strtoul(p, &end, 16);
                if (end == p) break;
                test.push_back(static_cast<uint32_t>(k));
                p = *end == ',' ? end + 1 : end;
            }
        }
    }
    if (testing) return std::find(test.begin(), test.end(), key) != test.end();
    if (key == kCornerMarksKey && NotebookFocused()) return 1;   // (the file's marks: round its notebook instead, pica.c)
    const bool map = MapFrame();
    if (!map && !CourseFrame()) return 0;   // (the file select, the title's menus, dialogs elsewhere: whole)
    const bool menu = MenuTexture(key);
    if (map && x1 < -.8f && !menu) return 1;   // the HOME Menu line
    if (MapPanelShown()) return 0;             // the map's touch screen pulled up: the rest of it
    if (!after_menu) return 1;                 // what the menu is drawn over
    return x0 >= .6f && !menu;                 // the course's top bar over it
}

// Placed in the middle of the top screen's buffer (240 across, 400 along), 90% of its height at the HUD tab's size 1
// ("Touch-screen menus' size": PlayerSettings::panel_scale), at its own shape in the view (the squeeze the top screen's
// 2D takes: albw_ui_scale), over the game's picture darkened as "Behind the menus" says (menu_backdrop).
extern "C" int albw_overlay_place(float place[4], float* dim) {
    float sx = 1.f, sy = 1.f;
    albw_ui_scale(&sx, &sy);
    const float k = 0.9f * std::clamp(P::panel_scale.load(std::memory_order_relaxed), .5f, 1.f);
    place[2] = k * sx;                  // across: 240 -> 240 * k
    place[3] = k * sy;                  // along: the touch screen's 320 at the top screen's scale, squeezed to its shape
    place[0] = (240.f - 240.f * place[2]) * .5f;
    place[1] = (400.f - 320.f * place[3]) * .5f;
    *dim = std::clamp(P::menu_backdrop.load(std::memory_order_relaxed), 0.f, 1.f);
    return 1;
}

// ---- the course's touch-screen controls on buttons ----
// In a course the touch screen holds the stocked item's ring (touched: the item drops in) and two arrows that turn the
// camera while one is held (it eases back when let go; a short tap does nothing). Never shown here, they are buttons:
// the game's Select (the pad's Back, Backspace) touches the ring, and the D-pad's Left or Right (the right stick by
// default) holds an arrow down. Only while the touch screen draws the course's HUD (its textures' keys, pica.c tex_key)
// and no menu: elsewhere the buttons are the game's (it pauses on Select as on Start).
namespace {
constexpr uint32_t kSelect = 1u << 2, kRight = 1u << 4, kLeft = 1u << 5;
constexpr int kRingX = 160, kRingY = 128;                  // the stocked item's ring (touch-screen pixels)
constexpr int kTurnRightX = 290, kTurnRightY = 165;        // the arrow pointing right
constexpr int kTurnLeftX = 240, kTurnLeftY = 205;          // the arrow pointing left
bool CourseHud() {
    std::lock_guard<std::mutex> g(keys_lock);
    int found = 0;
    for (int i = 0; i < frame_key_count; i++) {
        for (uint32_t k : kMenuTextures) if (frame_keys[i] == k) return false;
        for (uint32_t k : kCourseHud) found += frame_keys[i] == k;
    }
    return found >= 2;
}
double Seconds() {
    using namespace std::chrono;
    return duration<double>(steady_clock::now().time_since_epoch()).count();
}
}
// The touch screen's course HUD (its stocked item's ring, the course's name, the medals, the lives) drawn on the top screen
// too (pica.c hud_replay): in a course, no menu over it (and there with the top's own HUD shown: its timer places them).
extern "C" int albw_course_hud_on_top(void) {
    static const int off = [] { const char* e = std::getenv("PWR_ALBW_HUD_ON_TOP"); return e && *e == '0'; }();   // (=0: off, a test)
    return !off && !P::original.load(std::memory_order_relaxed) && CourseHud() ? 1 : 0;   // (3DS mode: on the touch screen)
}
// A world map's touch screen (its worlds' tabs and their courses) pulled up on the top screen by Select and put away by
// Select or B (2026-12-06, the user: "on the level select screen I would like the bottom screen to be pulled up when
// you hit select ... put away by hitting select or B"). On a world map the game never gets Select (it paused there, as
// on Start), nor B while the map's touch screen shows and until the B that put it away is let go. A pause menu puts it
// away; so does leaving the map.
namespace {
void MapPanelInput(uint32_t* buttons) {
    constexpr uint32_t kB = 1u << 1;
    static bool select_was = true, b_was = true, b_held;   // (a button held onto the map does nothing)
    const uint32_t b = *buttons;
    const bool select = (b & kSelect) != 0, back = (b & kB) != 0;
    const bool map_frame = MapFrame(), menu = MenuFrame(),
               map = !albw_overlay_visible() && map_frame && !menu && !P::original.load(std::memory_order_relaxed);   // (3DS mode: shown)
    static double off_since;   // (put away by a menu, or a quarter of a second off the map: not by a frame or two between worlds)
    const double now = Seconds();
    if (map_frame || albw_overlay_visible()) off_since = now;
    if (!map) {
        if (map_panel.load(std::memory_order_relaxed) && (menu || now - off_since > .25)) {
            map_panel = false;
            std::fprintf(stderr, "[input] the world map's touch screen put away (%s)\n", menu ? "a menu" : "the map left");
        }
        select_was = select; b_was = back;
        return;
    }
    bool shown = map_panel.load(std::memory_order_relaxed);
    if (select && !select_was) shown = !shown;
    else if (shown && back && !b_was) { shown = false; b_held = true; }
    if (shown != map_panel.load(std::memory_order_relaxed)) {
        map_panel = shown;
        std::fprintf(stderr, "[input] the world map's touch screen %s (%s)\n", shown ? "pulled up" : "put away", select && !select_was ? "Select" : "B");
    }
    if (!back) b_held = false;
    *buttons &= ~kSelect;
    if (shown || b_held) *buttons &= ~kB;
    select_was = select; b_was = back;
}
}  // namespace
// ---- the file select's touch-only buttons on the controller ----
// A file's notebook icon (left of it on the file select) opens its Copy / Erase screen, whose two buttons are touched as
// well; the game moves no cursor to any of them (2026-12-06, the user: "allow me to arrow to the left and then put
// something around that box"). On the file select, Left moves the selection to the selected file's notebook (the game's
// corner marks left out from the file meanwhile, marks of the same color drawn round the notebook: pica.c), A touches
// it, Right or B goes back to the file, Up and Down go on to the game (the selection follows to a file with a notebook).
// On Copy / Erase, Copy is selected as it opens, Left and Right choose, A touches; B is the game's own (back). Their
// places come from the touch screen's draws as last drawn (pica.c reports each with its box in touch-screen pixels),
// told by their textures: the game's corner marks, the notebook, the Copy and Erase icons and the buttons under them.
namespace {
struct SeenDraw { uint32_t key; float x0, x1, y0, y1; };   // (touch-screen pixels: x across, y down)
std::mutex seen_lock;
std::vector<SeenDraw> seen_cur, seen_last;
constexpr uint32_t kCornerMarks = kCornerMarksKey, kNotebook = 0x760e3712, kCopyIcon = 0x30d31362, kEraseIcon = 0x7e51bbde,
                   kMenuButton = 0x4f79fdd0;
enum FileFocus { FocusNone, FocusNotebook, FocusCopy, FocusErase };
std::atomic<int> file_focus{FocusNone};
struct FileScreen { int kind = 0; float sel[4], notebook[4], copy[4], erase[4]; bool has_notebook = false; };   // kind 1 files, 2 Copy / Erase
FileScreen ReadFileScreen() {
    FileScreen s;
    std::lock_guard<std::mutex> g(seen_lock);
    const SeenDraw *copy_icon = nullptr, *erase_icon = nullptr;
    float sel[4] = {1e9f, -1e9f, 1e9f, -1e9f};
    bool marks = false;
    for (const SeenDraw& d : seen_last) {
        if (d.key == kCopyIcon) copy_icon = &d;
        if (d.key == kEraseIcon) erase_icon = &d;
        if (d.key == kCornerMarks) {
            marks = true;
            sel[0] = std::min(sel[0], d.x0); sel[1] = std::max(sel[1], d.x1); sel[2] = std::min(sel[2], d.y0); sel[3] = std::max(sel[3], d.y1);
        }
    }
    auto box = [](const SeenDraw& d, float* o) { o[0] = d.x0; o[1] = d.x1; o[2] = d.y0; o[3] = d.y1; };
    if (copy_icon && erase_icon) {   // Copy / Erase: the buttons the icons lie on
        bool c = false, e = false;
        for (const SeenDraw& d : seen_last) {
            if (d.key != kMenuButton) continue;
            auto in = [&](const SeenDraw* i) { const float cx = (i->x0 + i->x1) * .5f, cy = (i->y0 + i->y1) * .5f; return cx >= d.x0 && cx <= d.x1 && cy >= d.y0 && cy <= d.y1; };
            float* o = !c && in(copy_icon) ? s.copy : !e && in(erase_icon) ? s.erase : nullptr;
            if (!o) continue;
            (o == s.copy ? c : e) = true;
            // the button as it shows: its quad less its texture's clear margins and the shadow below (measured on Copy)
            const float w = d.x1 - d.x0, h = d.y1 - d.y0;
            o[0] = d.x0 + .068f * w; o[1] = d.x1 - .068f * w; o[2] = d.y0 + .015f * h; o[3] = d.y1 - .26f * h;
        }
        if (c && e) s.kind = 2;
        return s;
    }
    if (!marks) return s;
    s.kind = 1;
    std::memcpy(s.sel, sel, sizeof sel);
    for (const SeenDraw& d : seen_last) {   // the selected file's notebook: on its line
        const float cy = (d.y0 + d.y1) * .5f;
        if (d.key == kNotebook && cy >= sel[2] && cy <= sel[3]) { box(d, s.notebook); s.has_notebook = true; break; }
    }
    return s;
}
// the box the selection is drawn round (touch-screen pixels), with the screen as it is
bool FocusBox(const FileScreen& s, int focus, float* o) {
    if (focus == FocusNotebook && s.kind == 1 && s.has_notebook) { std::memcpy(o, s.notebook, 4 * sizeof(float)); return true; }
    if (focus == FocusCopy && s.kind == 2) { std::memcpy(o, s.copy, 4 * sizeof(float)); return true; }
    if (focus == FocusErase && s.kind == 2) { std::memcpy(o, s.erase, 4 * sizeof(float)); return true; }
    return false;
}
// returns -1 off these screens, else whether the touch (x, y) is down
int FileMenuInput(uint32_t* buttons, int* x, int* y) {
    constexpr uint32_t kA = 1u << 0, kB = 1u << 1, kRight = 1u << 4 | 1u << 28, kLeft = 1u << 5 | 1u << 29;
    static uint32_t was = ~0u;   // (a button held onto these screens does nothing)
    static uint32_t used;        // buttons that did something here: the game gets none of them until they are let go
    static double touch_until;
    static float touch_x, touch_y;
    static int last_kind;
    const double now = Seconds();
    const uint32_t b = *buttons, pressed = b & ~was;
    was = b;
    used &= b;
    *buttons &= ~used;
    if (now < touch_until) { *x = static_cast<int>(touch_x); *y = static_cast<int>(touch_y); return 1; }
    const FileScreen s = albw_overlay_visible() || !albw_overlay_menu_shown() || P::original.load(std::memory_order_relaxed)
                             ? FileScreen{} : ReadFileScreen();   // (3DS mode: the touch screen is shown, touched)
    int focus = file_focus.load(std::memory_order_relaxed);
    if (s.kind != last_kind) {   // a screen came: Copy / Erase with Copy, anything else with none
        focus = s.kind == 2 ? FocusCopy : FocusNone;
        last_kind = s.kind;
    }
    if (!s.kind) { file_focus = FocusNone; return -1; }
    float box[4];
    if (focus == FocusNotebook && !FocusBox(s, focus, box)) focus = FocusNone;   // (the selection went to a file without one)
    uint32_t take = 0;   // (this frame's presses used here)
    if (s.kind == 1) {
        if (focus == FocusNone) {
            if ((pressed & kLeft) && s.has_notebook) { focus = FocusNotebook; take = pressed & kLeft; }
        } else {
            take = pressed & (kA | kB | kLeft | kRight);   // (Up and Down: the game's)
            if (pressed & (kRight | kB)) focus = FocusNone;
            else if ((pressed & kA) && FocusBox(s, focus, box)) {
                touch_x = (box[0] + box[1]) * .5f; touch_y = (box[2] + box[3]) * .5f; touch_until = now + 0.12;
                std::fprintf(stderr, "[input] a file's notebook (Copy / Erase) touched at %.0f, %.0f (A)\n", touch_x, touch_y);
            }
        }
    } else {
        take = pressed & (kA | kLeft | kRight);   // (B: the game's back)
        if (pressed & kLeft) focus = FocusCopy;
        if (pressed & kRight) focus = FocusErase;
        if ((pressed & kA) && FocusBox(s, focus, box)) {
            touch_x = (box[0] + box[1]) * .5f; touch_y = (box[2] + box[3]) * .5f; touch_until = now + 0.12;
            std::fprintf(stderr, "[input] %s touched at %.0f, %.0f (A)\n", focus == FocusCopy ? "Copy" : "Erase", touch_x, touch_y);
        }
    }
    used |= take;
    *buttons &= ~used;
    file_focus.store(focus, std::memory_order_relaxed);
    if (now < touch_until) { *x = static_cast<int>(touch_x); *y = static_cast<int>(touch_y); return 1; }
    return 0;
}
}  // namespace
// pica.c: the touch screen's draws as it draws them again (not the pictures between): each with its texture's key and its
// box in touch-screen pixels, a frame at a time
extern "C" void albw_overlay_frame_begin(void) { std::lock_guard<std::mutex> g(seen_lock); seen_cur.clear(); }
extern "C" void albw_overlay_draw_seen(uint32_t key, float x0, float x1, float y0, float y1) {
    std::lock_guard<std::mutex> g(seen_lock);
    if (seen_cur.size() < 512) seen_cur.push_back({key, x0, x1, y0, y1});
}
extern "C" void albw_overlay_frame_end(void) {
    std::lock_guard<std::mutex> g(seen_lock);
    seen_last.swap(seen_cur);
    static const bool log = std::getenv("PWR_ALBW_SEENLOG") != nullptr;   // (a test) each frame's draws, when their count changes
    static size_t told_n;
    static int told;
    if (log && seen_last.size() != told_n && told < 20) {
        told_n = seen_last.size(); told++;
        std::fprintf(stderr, "seen: %zu draws\n", seen_last.size());
        for (const SeenDraw& d : seen_last) std::fprintf(stderr, "  %08x x %.1f..%.1f y %.1f..%.1f\n", d.key, d.x0, d.x1, d.y0, d.y1);
    }
}
// ---- a world map's touch screen (Select) on the controller ----
// On the 3DS its worlds' tabs and its courses are touched (2026-12-07, the user: "Lb and rb should tab between the worlds
// at the top. then the stick or dpad should move a circle selector ... and pressing A takes him there"). While it is
// pulled up: LB and RB touch the next world's tab to the left or right; the stick or the D-pad moves a ring (drawn by
// pica.c, as the game has none) along the courses' track, from the one Mario is at; A touches the track's circle
// there, which walks Mario to it (the course's icon above it does nothing). The game gets none of these while it shows
// (Mario does not walk behind it). Their places come from the touch screen's draws as last drawn: the courses' icons
// (the one line of icons below the tabs, 25 to 50 pixels tall), the track (92fff6da), the marker over Mario's course
// (b912b655), the selected world's tab (d29bd3ff), 40 pixels apart from its first's middle at 20.
namespace {
constexpr uint32_t kTrack = 0x92fff6da, kMarioMark = 0xb912b655, kTabOn = 0xd29bd3ff;
struct MapPanelGeo { std::vector<float> columns; float track_y = 0.f, tab_y = 0.f, mario_x = -1.f; int tab = -1; };
MapPanelGeo ReadMapPanel() {
    MapPanelGeo g;
    std::lock_guard<std::mutex> lock(seen_lock);
    std::vector<std::pair<int, int>> rows;   // (rounded top, bottom) of each candidate icon
    for (const SeenDraw& d : seen_last) {
        const float w = d.x1 - d.x0, h = d.y1 - d.y0;
        if (d.key == kTrack) g.track_y = (d.y0 + d.y1) * .5f;
        if (d.key == kMarioMark) g.mario_x = (d.x0 + d.x1) * .5f;
        if (d.key == kTabOn) { g.tab = static_cast<int>(std::lround(((d.x0 + d.x1) * .5f - 20.f) / 40.f)); g.tab_y = (d.y0 + d.y1) * .5f; }
        if (d.y0 > 46.f && h > 25.f && h < 50.f && w > 10.f && w < 45.f) rows.push_back({static_cast<int>(std::lround(d.y0)), static_cast<int>(std::lround(d.y1))});
    }
    std::pair<int, int> best{0, 0};
    int best_n = 0;
    for (const auto& r : rows) {
        const int n = static_cast<int>(std::count(rows.begin(), rows.end(), r));
        if (n > best_n) { best_n = n; best = r; }
    }
    if (best_n < 3) return g;
    for (const SeenDraw& d : seen_last) {
        if (static_cast<int>(std::lround(d.y0)) != best.first || static_cast<int>(std::lround(d.y1)) != best.second) continue;
        const float cx = (d.x0 + d.x1) * .5f;
        bool near = false;
        for (float c : g.columns) near |= std::fabs(c - cx) < 8.f;
        if (!near) g.columns.push_back(cx);
    }
    std::sort(g.columns.begin(), g.columns.end());
    return g;
}
std::atomic<int> map_pick{-1};   // the ring's course (an index into the columns), -1 none
std::atomic<float> map_ring_x{0.f}, map_ring_y{0.f};
int MapPanelNav(uint32_t* buttons, int* take, int* x, int* y) {
    constexpr uint32_t kA = 1u << 0, kRight = 1u << 4 | 1u << 28, kLeft = 1u << 5 | 1u << 29, kR = 1u << 8, kL = 1u << 9,
                       kDirs = 0xF0u | 0xF0000000u;
    static uint32_t was = ~0u, used;
    static double touch_until;
    static float touch_x, touch_y;
    static int pick = -1;
    const double now = Seconds();
    const uint32_t b = *buttons, pressed = b & ~was;
    was = b;
    used &= b;
    if (!MapPanelShown() || albw_overlay_visible()) { pick = -1; map_pick = -1; return 0; }
    *take = 1 | 2;   // (the D-pad and the stick: the ring's)
    const MapPanelGeo g = ReadMapPanel();
    const int n = static_cast<int>(g.columns.size());
    if (n && (pick < 0 || pick >= n)) {   // (as it opens, or another world: the course Mario is at)
        pick = 0;
        if (g.mario_x >= 0.f)
            for (int i = 1; i < n; i++) if (std::fabs(g.columns[i] - g.mario_x) < std::fabs(g.columns[pick] - g.mario_x)) pick = i;
    }
    uint32_t take_now = pressed & (kA | kL | kR | kDirs);
    if (n) {
        if (pressed & kLeft) pick = std::max(0, pick - 1);
        if (pressed & kRight) pick = std::min(n - 1, pick + 1);
        if ((pressed & kA) && g.track_y > 0.f) {
            touch_x = g.columns[pick]; touch_y = g.track_y; touch_until = now + 0.12;
            std::fprintf(stderr, "[input] the world map's course %d of %d touched at %.0f, %.0f (A)\n", pick + 1, n, touch_x, touch_y);
        }
    }
    if ((pressed & (kL | kR)) && g.tab >= 0) {
        const int to = g.tab + ((pressed & kR) ? 1 : -1);
        if (to >= 0 && to < 8) {
            touch_x = 20.f + 40.f * static_cast<float>(to); touch_y = g.tab_y; touch_until = now + 0.12;
            pick = -1;   // (the new world's courses: from Mario's, or its first)
            std::fprintf(stderr, "[input] the world map's tab W%d touched (%s)\n", to + 1, (pressed & kR) ? "RB" : "LB");
        }
    }
    used |= take_now;
    *buttons &= ~(used | (b & (kA | kL | kR)));
    map_pick = n ? pick : -1;
    if (n) { map_ring_x = g.columns[pick]; map_ring_y = g.track_y; }
    if (now < touch_until) { *x = static_cast<int>(touch_x); *y = static_cast<int>(touch_y); return 1; }
    return 0;
}
}  // namespace
// input.c: the touch screen's buttons on the controller before the rest (the world map's touch screen, MapPanelNav)
extern "C" int albw_footer_input(uint32_t* buttons, uint32_t, int* take, int*, int*, int* x, int* y) {
    return MapPanelNav(buttons, take, x, y);
}
// pica.c: the world map's ring (touch-screen pixels: its middle and radius), if any
extern "C" int albw_overlay_focus_ring(float ring[3]) {
    if (map_pick.load(std::memory_order_relaxed) < 0 || !MapPanelShown()) return 0;
    ring[0] = map_ring_x.load(std::memory_order_relaxed);
    ring[1] = map_ring_y.load(std::memory_order_relaxed);
    ring[2] = 17.f;
    return ring[1] > 0.f;
}
// pica.c: the box to draw the selection round (touch-screen pixels: x0, x1, y0, y1), if any
extern "C" int albw_overlay_focus_box(float box[4]) {
    const int focus = file_focus.load(std::memory_order_relaxed);
    if (focus == FocusNone) return 0;
    return FocusBox(ReadFileScreen(), focus, box) ? 1 : 0;
}
namespace {
bool NotebookFocused() { return file_focus.load(std::memory_order_relaxed) == FocusNotebook; }
}
extern "C" int albw_injected_touch(uint32_t* buttons, int* x, int* y) {
    static int turn_dir;                 // the arrow held: -1 left, 1 right, 0 none
    static double ring_until, lift_until;  // the ring's touch (at least 0.12 s); a lifted finger between two touches
    static int item_was;
    const double now = Seconds();
    MapPanelInput(buttons);
    if (const int r = FileMenuInput(buttons, x, y); r >= 0) return r;
    const bool course = !albw_overlay_visible() && !albw_overlay_menu_shown() && CourseHud();
    const uint32_t b = *buttons;
    if (!course) {
        turn_dir = 0;
        item_was = (b & kSelect) != 0;   // (a Select held into a course does not drop the item)
        return 0;
    }
    const int item = (b & kSelect) != 0, dir = (b & kRight) ? 1 : (b & kLeft) ? -1 : 0;
    *buttons = b & ~(kSelect | kLeft | kRight);   // (in a course the game does nothing else with them, and turns no
                                                  // camera while the D-pad is held)
    if (item && !item_was) {
        ring_until = now + 0.12;
        if (turn_dir) lift_until = now + 0.05;
        static int told;   // (the log: the first 20)
        if (told < 20 && ++told) std::fprintf(stderr, "[input] stocked item (Select: a touch on its ring)%s\n", told == 20 ? "; no more of these" : "");
    }
    item_was = item;
    if (dir != turn_dir) {
        static int told;   // (the log: the first 10 turns)
        if (dir && told < 10 && ++told)
            std::fprintf(stderr, "[input] camera turn %s (its arrow held)%s\n", dir > 0 ? "right" : "left", told == 10 ? "; no more of these" : "");
        if (dir && turn_dir) lift_until = now + 0.05;
        turn_dir = dir;
    }
    if (now < lift_until) return 0;
    if (item || now < ring_until) { *x = kRingX; *y = kRingY; return 1; }
    if (dir) { *x = dir > 0 ? kTurnRightX : kTurnLeftX; *y = dir > 0 ? kTurnRightY : kTurnLeftY; return 1; }
    return 0;
}


// ---- Super Mario 3D Land's cheats ----
// Both hook the function the game changes a value through, found with the test tools (state.c PWR_ALBW_MEMSCAN, dispatch.cpp
// PWR_ALBW_WATCH). Installed only when the code there is the game's.
// - Stop the timer (Cheats::StopTimer): time is taken off a course's timer by 0x176a98, the amount in r0 (the timer is
//   its course object's +0x18, in 22nds of a second; the time gone by at +0x1c), each frame: on its entry the amount
//   becomes 0. The timer stays at the course's full time (2026-12-06, the user: "keeps it at whatever is the max time
//   and doesn't count it down"): a course sets it by 0x176af0 (r0 its seconds, from the course's settings; times 22, at
//   most 21978), and just after 0x176a98 has found the object (0x176aa4: r0) a timer below that is put back up (one a
//   clock added to stays).
// - Infinite lives (Cheats::InfiniteLives): a life is taken by 0x138c38, which decrements the current player's record
//   +0x3e (16 bits; 0x138c7c adds). On its entry the record gets a life more, which the decrement then takes back. The
//   record: the game's root (*0x28e68c's word, then +0x14, +0x1c, +0x90: 0x28e680, 0x28e670), +0x1b0, +0x20 (0x2913c4):
//   P, and P+4's records, 96 bytes each, the one P+8 names (0x25bb48).
namespace {
uint32_t Deref(uint32_t a) { return a >= 0x00100000u && a < 0x20000000u ? rd32(a) : 0; }
uint32_t PlayerRecord() {
    uint32_t r = Deref(Deref(0x28e68c));
    for (uint32_t off : {0x14u, 0x1cu, 0x90u, 0x1b0u, 0x20u}) {
        if (!r) return 0;
        r = Deref(r + off);
    }
    if (!r) return 0;
    const uint32_t records = Deref(r + 4), index = Deref(r + 8);
    return records && index < 8 ? records + index * 96 : 0;
}
}  // namespace
std::atomic<uint32_t> course_full_time{0};   // the course's full time (22nds of a second), as 0x176af0 set it
constexpr uint32_t TimerCap = 21978;   // (its most: 999 seconds)
extern "C" void albw_sm3dl_cheats_reset(void) { course_full_time.store(0, std::memory_order_relaxed); }   // (a save state loaded)
extern "C" void albw_sm3dl_cheats_install(void) {
    constexpr uint32_t TakeTime = 0x176a98, TakeTimeFound = 0x176aa4, SetTime = 0x176af0;
    constexpr uint32_t TakeLife = 0x138c38;
    // push {r4, lr}; mov r4, r0; bl (the object); mov r1, r4 (each); SetTime: mov r1, #0x16 after its bl; the cap
    if (rd32(TakeTime) != 0xE92D4010u || rd32(TakeTime + 4) != 0xE1A04000u || rd32(TakeTimeFound) != 0xE1A01004u ||
        rd32(SetTime) != 0xE92D4010u || rd32(SetTime + 0xC) != 0xE3A01016u || rd32(0x176aec) != TimerCap) {
        std::fprintf(stderr, "[cheats] the timer's code is not where it was expected: Stop the timer is off\n");
    } else {
        rt_add_call_hook(TakeTime, [](CPU* c) {
            if (ALBW::Cheats::enabled.load(std::memory_order_relaxed) & ALBW::Cheats::StopTimer) c->r[0] = 0;
        });
        rt_add_call_hook(SetTime, [](CPU* c) {
            const int32_t seconds = static_cast<int32_t>(c->r[0]);
            course_full_time.store(seconds <= 0 ? 0u : std::min<uint32_t>(static_cast<uint32_t>(seconds) * 22u, TimerCap),
                                   std::memory_order_relaxed);
        });
        rt_add_call_hook(TakeTimeFound, [](CPU* c) {
            if (!(ALBW::Cheats::enabled.load(std::memory_order_relaxed) & ALBW::Cheats::StopTimer)) return;
            if (c->r[0] < 0x00100000u || c->r[0] >= 0x20000000u) return;
            const uint32_t timer = c->r[0] + 0x18;
            uint32_t full = course_full_time.load(std::memory_order_relaxed);
            if (!full) {   // (a save state loaded in a course: the time it was set to is not known) the timer and the time gone by
                const int32_t now = static_cast<int32_t>(rd32(timer)), gone = static_cast<int32_t>(rd32(c->r[0] + 0x1c));
                if (now < 0 || gone < 0) return;
                full = std::min<uint32_t>(static_cast<uint32_t>(now) + static_cast<uint32_t>(gone), TimerCap);
                if (!full) return;
                course_full_time.store(full, std::memory_order_relaxed);
            }
            if (static_cast<int32_t>(rd32(timer)) < static_cast<int32_t>(full)) wr32(timer, full);
        });
    }
    // push {r4, lr}; ...; ldrsh r1, [r0, #0x3e]; the root's code: ldr r0, [pc, #4]; ldr r0, [r0]; ldr r0, [r0, #0x14]
    if (rd32(TakeLife) != 0xE92D4010u || rd32(TakeLife + 0x14) != 0xE1D013FEu || rd32(0x28e680) != 0xE59F0004u ||
        rd32(0x28e670) != 0xE5900014u) {
        std::fprintf(stderr, "[cheats] the lives' code is not where it was expected: Infinite lives is off\n");
        return;
    }
    rt_add_call_hook(TakeLife, [](CPU*) {
        if (!(ALBW::Cheats::enabled.load(std::memory_order_relaxed) & ALBW::Cheats::InfiniteLives)) return;
        const uint32_t record = PlayerRecord();
        if (!record) return;
        const int lives = static_cast<int16_t>(rd16(record + 0x3e));
        wr16(record + 0x3e, static_cast<uint16_t>(lives + 1));
        std::fprintf(stderr, "[cheats] a life kept (%d lives, record %08x)\n", lives, record);
    });
}

// A job request queued while it is still in its queue. The game's job threads queue requests with 0x1FB0D0 (0x1FB0C8
// takes the owner from a table first): the request's next pointer set to 0 and its state to 1, the owner's lock taken,
// then the list walked to its end and the request hung there. A request already in the list had the rest of the list
// cut off behind it and then pointed at itself: the next walk of the list never ended, a job thread of priority 36
// spun at 0x1FB114 above the game's main thread and the game froze (2 of ~30 state loads in tests, and one of four
// runs with the 60 FPS patch, 2026-12-06). With the lock held, a request found in the list is taken out of its place
// first (the cut mended with the next pointer it had on entry), so the function hangs it at the end once, as a request
// queued again would be on the 3DS, and every request behind it stays queued. Logged each time (the first 20).
namespace {
constexpr uint32_t QueueWithTable = 0x1fb0c8, Queue = 0x1fb0d0, QueueLocked = 0x1fb0f8;
struct QueueEntry {
    uint32_t owner, node, next;
};
QueueEntry queue_entry[64];   // each guest thread's request being queued (k_current_index)
extern "C" int k_current_index(void);
QueueEntry* ThreadEntry() {
    const int i = k_current_index();
    return i >= 0 && i < 64 ? &queue_entry[i] : nullptr;
}
void QueueNoted(uint32_t owner, uint32_t node) {
    QueueEntry* e = ThreadEntry();
    if (!e) return;
    const bool ok = owner >= 0x00100000u && owner < 0x20000000u && node >= 0x00100000u && node < 0x20000000u;
    *e = ok ? QueueEntry{owner, node, rd32(node + 0x14)} : QueueEntry{};
}
}  // namespace
extern "C" void albw_sm3dl_fixes_install(void) {
    // ldr r0, [r0, #0x68]; push {r3-r7, lr}; str r0, [r1, #0x14] (r0 = 0); after the lock's bl: ldr r0, [r4, #0x2c]
    if (rd32(QueueWithTable) != 0xE5900068u || rd32(Queue) != 0xE92D40F8u || rd32(Queue + 0xC) != 0xE5810014u ||
        rd32(QueueLocked) != 0xE594002Cu || rd32(0x1fb114) != 0xE1A00001u) {
        std::fprintf(stderr, "albw: the job queue's code is not where it was expected: a request queued twice is not mended\n");
        return;
    }
    rt_add_call_hook(QueueWithTable, [](CPU* c) {
        if (c->r[0] >= 0x00100000u && c->r[0] < 0x20000000u) QueueNoted(rd32(c->r[0] + 0x68), c->r[1]);
    });
    rt_add_call_hook(Queue, [](CPU* c) { QueueNoted(c->r[0], c->r[1]); });
    rt_add_call_hook(QueueLocked, [](CPU* c) {
        QueueEntry* e = ThreadEntry();
        if (!e || !e->node || e->owner != c->r[4] || e->node != c->r[5]) return;
        const QueueEntry q = *e;
        *e = QueueEntry{};
        uint32_t prev = 0, at = rd32(q.owner + 0x2c);
        for (int steps = 0; at && steps < 4096; steps++) {
            if (at == q.node) {   // in the list already: out of its place, the rest of the list behind it kept
                if (prev) wr32(prev + 0x14, q.next);
                else wr32(q.owner + 0x2c, q.next);
                static std::atomic<int> told{0};
                if (told.fetch_add(1, std::memory_order_relaxed) < 20)
                    std::fprintf(stderr, "albw: a job request queued while still queued (%08x in %08x's list, %d ahead of it): hung at the "
                                         "end once (the freeze at 0x1FB114)\n", q.node, q.owner, steps);
                return;
            }
            if (at < 0x00100000u || at >= 0x20000000u) return;
            prev = at;
            at = rd32(at + 0x14);
        }
    });
    std::fprintf(stderr, "albw: a job request queued twice is mended (the freeze at 0x1FB114)\n");
}
