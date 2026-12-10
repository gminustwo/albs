// The controller's buttons where the game and the port name them (alinkbetweenscreens): the player's device, from the last input
// (video.c), picks the game's face-button icons (src/albw/button_glyphs.h, drawn into the game's two icon textures as
// pica_vk.c uploads them, a texture pack's too) and the control reminders' names (overlay.cpp). An Xbox pad (also
// Steam's virtual pads and other pads SDL cannot name) shows the game's letter icons as Xbox labels its buttons, a
// PlayStation pad its symbols, a Nintendo pad the game's own icons; the keyboard the letter or digit of the key bound
// to each (the space bar's sign for Space, the game's icon where the key's name is longer), in the L and R icons the
// letters of their keys (Q and E) and in the D-pad icons' places its keys (1 to 4, in the A icon's disc), and the
// reminders name its keys (the circle pad's and touch navigation's from the
// bindings too). ALBW_BUTTON_ICONS=xbox|playstation|nintendo|keyboard forces one (tests).
// Unless the HUD shows (menus, the game's dialogs over play, cutscenes), an Xbox or PlayStation pad chooses with its
// bottom face button and goes back with its right one (input.c input_pad_bound, the menus' layout; compositor.cpp says
// when): the names follow. The icons follow it in menus (the bottom screen's and text's: the menus' check mark shows
// A or Cross there and B or Circle in play), not in the dialogs over play, whose text names play's buttons ("Press Ⓐ"
// for an Aeion ability); the dialogs' own "Ⓐ ✔" and "Ⓑ ✖" (the top screen's atlas, only used there) always show it.
// The Controls tab's Nintendo menu layout (2026-11-03, aLinkBetweenScreens issue 1: "whatever you mapped A to is presented as A
// both in-game and on the overlay, and has the typical function of the A button"; off by default) turns the menus'
// layout off for every pad: menus, dialogs, touch mode and the settings choose with the button bound to the game's A
// and go back with the one bound to its B, and the icons and names say so.
#include <algorithm>
#include <atomic>
#include <cmath>
#include <utility>
#include <vector>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <SDL.h>
#include "albw.h"
#include "common/cityhash.h"
#include "albw/button_glyphs.h"
extern "C" {
#include "input.h"
}

namespace {

namespace G = ALBW::ButtonGlyphs;

std::atomic<unsigned> version{1};
u32 device_type = SDL_CONTROLLER_TYPE_UNKNOWN;   // the pad's, when the device is a pad
// compositor.cpp (albw_buttons_state): the pad's buttons follow the menus' layout (anything but the HUD), the icons do
// (a menu shows); the game starts in its menus
std::atomic<bool> menu_input{true}, menu_icons{true};
// the Controls tab's Nintendo menu layout (overlay_host.cpp, settings.ini [native_controls] menu_confirm_right)
std::atomic<bool> confirm_right{false};
// the top screen's atlas (Sheets[2], the dialogs' A and B): its faces always in the menus' layout
std::atomic<u32> dialog_shown{G::Identity}, dialog_symbols{0};
// ...and play's layout, the button badges' (the sword's B, the items' X and Y, the action prompt's A: buttons of play,
// whatever menu is up; with the map pulled up the sword's B showed the menus' back, Circle, 2026-12-10, the user)
std::atomic<u32> play_shown{G::Identity}, play_symbols{0};
constexpr int DialogSheet = 3;

u32 DeviceOf(int sdl_type) {
    switch (sdl_type) {
    case SDL_CONTROLLER_TYPE_PS3: case SDL_CONTROLLER_TYPE_PS4: case SDL_CONTROLLER_TYPE_PS5: return G::PlayStation;
    case SDL_CONTROLLER_TYPE_NINTENDO_SWITCH_PRO: case SDL_CONTROLLER_TYPE_NINTENDO_SWITCH_JOYCON_LEFT:
    case SDL_CONTROLLER_TYPE_NINTENDO_SWITCH_JOYCON_RIGHT: case SDL_CONTROLLER_TYPE_NINTENDO_SWITCH_JOYCON_PAIR: return G::Nintendo;
    default: return G::Xbox;   // Xbox, Steam's virtual pads (SDL names the pad behind them when it can), others
    }
}

u32 Forced() {
    static int forced = -1;
    if (forced < 0) {
        const char* e = std::getenv("ALBW_BUTTON_ICONS");
        forced = !e ? 0 : !std::strcmp(e, "xbox") ? G::Xbox : !std::strcmp(e, "playstation") || !std::strcmp(e, "ps") ? G::PlayStation
                 : !std::strcmp(e, "nintendo") ? G::Nintendo : !std::strcmp(e, "keyboard") ? G::Keyboard : 0;
    }
    return static_cast<u32>(forced);
}

// the family whose layout the pad's buttons follow: the forced icons' (tests), else the pad used last
u32 PadFamily() {
    const u32 f = Forced();
    return f == G::Xbox || f == G::PlayStation || f == G::Nintendo ? f : DeviceOf(static_cast<int>(device_type));
}
// a pad of this family takes the menus' layout (not a Nintendo pad, whose labels already are the game's layout; not
// with the Nintendo menu layout), and now: its buttons (input), its icons
bool MenusLayoutFor(u32 family) { return family != G::Nintendo && !confirm_right.load(std::memory_order_relaxed); }
bool MenuLayout(u32 family, bool icons = false) {
    return MenusLayoutFor(family) && (icons ? menu_icons : menu_input).load(std::memory_order_relaxed);
}
// the buttons that choose and go back in menus, touch mode and the settings: the bottom and right ones (a Nintendo
// pad's right and bottom ones); with the Nintendo menu layout, the face buttons bound to the game's A and B
bool Face(int b) { return b >= SDL_CONTROLLER_BUTTON_A && b <= SDL_CONTROLLER_BUTTON_Y; }
int ChooseButton(u32 family) {
    if (confirm_right.load(std::memory_order_relaxed)) {
        const int a = input_pad_binds()[C_A];
        return Face(a) ? a : SDL_CONTROLLER_BUTTON_B;
    }
    return family == G::Nintendo ? SDL_CONTROLLER_BUTTON_B : SDL_CONTROLLER_BUTTON_A;
}
int BackButton(u32 family) {
    const int choose = ChooseButton(family);
    if (confirm_right.load(std::memory_order_relaxed)) {
        const int b = input_pad_binds()[C_B];
        if (Face(b) && b != choose) return b;
    }
    return choose == SDL_CONTROLLER_BUTTON_A ? SDL_CONTROLLER_BUTTON_B : SDL_CONTROLLER_BUTTON_A;
}

// a pad button's label on the device in use (SDL maps buttons by position: A south, B east, X west, Y north)
const char* Label(int button) {
    const u32 dev = G::device.load(std::memory_order_relaxed);
    static const char* const xbox[] = {"A", "B", "X", "Y", "View", "Guide", "Menu", "LS", "RS", "LB", "RB", "D-pad up", "D-pad down", "D-pad left", "D-pad right"};
    static const char* const ps[] = {"Cross", "Circle", "Square", "Triangle", "Create", "PS", "Options", "L3", "R3", "L1", "R1", "D-pad up", "D-pad down", "D-pad left", "D-pad right"};
    static const char* const nin[] = {"B", "A", "Y", "X", "-", "Home", "+", "LS", "RS", "L", "R", "D-pad up", "D-pad down", "D-pad left", "D-pad right"};
    if (button == PAD_TRIGGER_LEFT || button == PAD_TRIGGER_RIGHT) {   // the triggers as buttons (input.h, #35)
        static const char* const triggers[3][2] = {{"LT", "RT"}, {"L2", "R2"}, {"ZL", "ZR"}};
        return triggers[dev == G::PlayStation ? 1 : dev == G::Nintendo ? 2 : 0][button == PAD_TRIGGER_RIGHT];
    }
    if (button < 0 || button > SDL_CONTROLLER_BUTTON_DPAD_RIGHT) return "";
    return dev == G::PlayStation ? ps[button] : dev == G::Nintendo ? nin[button] : xbox[button];
}

// the pad button a control is bound to, by the device's name for it ("" for none): ZL and ZR's are the triggers by
// default, any button or trigger once rebound (#35)
const char* PadName(u32 control) {
    const u32 dev = G::device.load(std::memory_order_relaxed);
    const int b = control < C_COUNT ? input_pad_bound(static_cast<int>(control), MenuLayout(dev)) : -1;
    return b >= 0 ? Label(b) : "";
}

const char* RoleName(u32 role) {
    const u32 dev = G::device.load(std::memory_order_relaxed);
    switch (role) {
    case G::PadChoose: return Label(ChooseButton(dev));
    case G::PadCancel: return Label(BackButton(dev));
    case G::PadSouth: return Label(SDL_CONTROLLER_BUTTON_A);
    case G::PadEast: return Label(SDL_CONTROLLER_BUTTON_B);
    case G::PadWest: return Label(SDL_CONTROLLER_BUTTON_X);
    case G::PadNorth: return Label(SDL_CONTROLLER_BUTTON_Y);
    case G::PadL1: return Label(SDL_CONTROLLER_BUTTON_LEFTSHOULDER);
    case G::PadR1: return Label(SDL_CONTROLLER_BUTTON_RIGHTSHOULDER);
    case G::PadL3: return Label(SDL_CONTROLLER_BUTTON_LEFTSTICK);
    case G::PadBack: return Label(SDL_CONTROLLER_BUTTON_BACK);
    case G::PadStick: return "Left stick";
    case G::PadDpad: return "D-pad";
    default: return "";
    }
}

std::string BoundKey(int control) {
    const int sym = control >= 0 && control < C_COUNT ? input_key_binds()[control] : -1;
    if (sym < 0) return "";
    std::string name = SDL_GetKeyName(static_cast<SDL_Keycode>(sym));
    if (name == "Return") name = "Enter";
    else if (name == "Escape") name = "Esc";
    return name;
}

// a control's key, or one of the keyboard's own roles (G::KeyStick ...: the circle pad's keys, touch navigation's)
const char* KeyName(u32 control) {
    static thread_local std::string name;
    const auto either = [](const std::string& a, const char* b) { return a.empty() ? std::string(b) : a + " / " + b; };
    switch (control) {
    case G::KeyStick: case G::KeyMove: {
        // the circle pad's four keys: "WASD" when each is a letter, else their names
        const std::string up = BoundKey(C_CUP), left = BoundKey(C_CLEFT), down = BoundKey(C_CDOWN), right = BoundKey(C_CRIGHT);
        if (up.size() == 1 && left.size() == 1 && down.size() == 1 && right.size() == 1) name = up + left + down + right;
        else if (!up.empty() || !left.empty() || !down.empty() || !right.empty()) name = up + " " + left + " " + down + " " + right;
        else name = "";
        name = control == G::KeyMove || name.empty() ? either(name, "arrows") : name;
        break;
    }
    case G::KeyTouch: name = "T"; break;
    case G::KeyTap: name = either(BoundKey(C_A), "Enter"); break;
    case G::KeyLeave: name = either(BoundKey(C_B), "Esc"); break;
    default: name = BoundKey(control < C_COUNT ? static_cast<int>(control) : -1); break;
    }
    return name.c_str();
}

// the icons and symbols for the device and the bindings: each face shows the button it is bound to (in menus, the
// menus' layout; the dialogs' sheet always)
void Apply(u32 dev) {
    u32 shown = G::Identity, symbols = 0, letters = 0, shoulders = 0, dpad = 0, dshown = G::Identity, dsymbols = 0;
    u32 pshown = G::Identity, psymbols = 0;
    if (dev == G::Xbox || dev == G::Nintendo || dev == G::PlayStation) {
        static const u32 nintendo_letter[4] = {G::B, G::A, G::Y, G::X};   // south, east, west, north
        static const u32 ps_symbol[4] = {G::Cross, G::Circle, G::Square, G::Triangle};
        const auto faces = [&](bool menu, u32& out_shown, u32& out_symbols) {
            for (u32 face = 0; face < G::FaceCount; ++face) {
                const int b = input_pad_bound(static_cast<int>(face), menu);
                if (b < SDL_CONTROLLER_BUTTON_A || b > SDL_CONTROLLER_BUTTON_Y) continue;   // not a face button: its own icon
                const u32 show = dev == G::Xbox ? static_cast<u32>(b) : dev == G::Nintendo ? nintendo_letter[b] : face;
                out_shown = (out_shown & ~(3u << (face * 2))) | show << (face * 2);
                if (dev == G::PlayStation) out_symbols |= ps_symbol[b] << (face * 3);
            }
        };
        faces(MenuLayout(dev, true), shown, symbols);
        faces(MenusLayoutFor(dev), dshown, dsymbols);
        faces(false, pshown, psymbols);
    }
    if (dev == G::Keyboard) {
        for (u32 face = 0; face < G::FaceCount; ++face) {
            const int sym = input_key_binds()[face];
            const char* name = sym >= 0 ? SDL_GetKeyName(static_cast<SDL_Keycode>(sym)) : "";
            if (name && name[0] && !name[1] && ((name[0] >= 'A' && name[0] <= 'Z') || (name[0] >= '0' && name[0] <= '9')))
                letters |= static_cast<u32>(name[0]) << (face * 8);
            else if (sym == SDLK_SPACE)
                letters |= static_cast<u32>(' ') << (face * 8);   // the space bar's sign
        }
        for (u32 i = 0; i < G::ShoulderCount; ++i) {   // the L and R icons: the keys L and R are bound to (Q and E)
            const int sym = input_key_binds()[C_L + static_cast<int>(i)];
            const char* name = sym >= 0 ? SDL_GetKeyName(static_cast<SDL_Keycode>(sym)) : "";
            if (name && name[0] && !name[1] && ((name[0] >= 'A' && name[0] <= 'Z') || (name[0] >= '0' && name[0] <= '9')))
                shoulders |= static_cast<u32>(name[0]) << (i * 8);
        }
        // the D-pad icons: the keys its directions are bound to (1 to 4; 2026-11-22, the user, of the Teleport
        // Station's map, whose bar shows the D-pad's Left and Right: "when using keyboard change it so that the 2 and
        // 3 keys show instead of the dpad there")
        for (u32 i = 0; i < G::DpadCount; ++i) {
            const int sym = input_key_binds()[C_UP + static_cast<int>(i)];
            const char* name = sym >= 0 ? SDL_GetKeyName(static_cast<SDL_Keycode>(sym)) : "";
            if (name && name[0] && !name[1] && ((name[0] >= 'A' && name[0] <= 'Z') || (name[0] >= '0' && name[0] <= '9')))
                dpad |= static_cast<u32>(name[0]) << (i * 8);
        }
    }
    const bool device = G::device.exchange(dev) != dev;
    const bool changed = device | G::shown.exchange(shown) != shown | G::symbols.exchange(symbols) != symbols |
                         G::letters.exchange(letters) != letters | G::shoulder_letters.exchange(shoulders) != shoulders |
                         G::dpad_letters.exchange(dpad) != dpad |
                         dialog_shown.exchange(dshown) != dshown | dialog_symbols.exchange(dsymbols) != dsymbols |
                         play_shown.exchange(pshown) != pshown | play_symbols.exchange(psymbols) != psymbols;
    if (changed) version.fetch_add(1);
    if (device) {
        static const char* const names[] = {"unknown", "keyboard", "Xbox", "PlayStation", "Nintendo"};
        std::fprintf(stderr, "albw: buttons: %s\n", names[dev]);
    }
}

} // namespace

// video.c: the input just used. pad = 0: the keyboard or mouse, else a pad of SDL type sdl_type.
extern "C" void albw_input_device(int pad, int sdl_type) {
    static bool named;
    if (!named) {
        named = true;
        G::key_name.store(KeyName); G::pad_name.store(PadName); G::role_name.store(RoleName);
    }
    if (const u32 f = Forced()) { Apply(f); return; }
    if (pad) device_type = static_cast<u32>(sdl_type);
    Apply(pad ? DeviceOf(sdl_type) : G::Keyboard);
}
// video.c: a pad was used last (the mouse pointer hides in play)
extern "C" int albw_input_pad_active(void) {
    const u32 dev = G::device.load(std::memory_order_relaxed);
    return dev == G::Xbox || dev == G::PlayStation || dev == G::Nintendo;
}
// the bindings changed (the settings' Controls): the icons follow
extern "C" void albw_input_bindings_changed(void) {
    const u32 dev = G::device.load();
    if (dev != G::Unknown) { G::shown.store(~0u); Apply(dev); }
}
// compositor.cpp, each frame: whether the pad's buttons (input) and its icons follow the menus' layout
extern "C" void albw_buttons_state(int input, int icons) {
    const bool in = menu_input.exchange(input != 0) != (input != 0), ic = menu_icons.exchange(icons != 0) != (icons != 0);
    if (!in && !ic) return;
    static const bool trace = std::getenv("PWR_ALBW_TRACE") != nullptr;
    if (trace) std::fprintf(stderr, "albw: buttons: %s layout, icons %s\n", input ? "menus'" : "play", icons ? "menus'" : "play");
    const u32 dev = G::device.load();
    if (ic && dev != G::Unknown) Apply(dev);
}
// input.c: a pad's bottom face button is 3DS A and its right one 3DS B now (the menus' layout)
extern "C" int albw_menu_buttons(void) { return MenuLayout(PadFamily()) ? 1 : 0; }
// video.c, overlay_host.cpp: the pad buttons that choose and go back (SDL's, by position) in touch mode and the settings
extern "C" int albw_pad_choose(void) { return ChooseButton(PadFamily()); }
extern "C" int albw_pad_back(void) { return BackButton(PadFamily()); }
// overlay_host.cpp: the Controls tab's Nintendo menu layout; the icons follow
extern "C" void albw_set_menu_confirm_right(int on) {
    if (confirm_right.exchange(on != 0) == (on != 0)) return;
    const u32 dev = G::device.load();
    if (dev != G::Unknown) Apply(dev);
}
extern "C" int albw_menu_confirm_right(void) { return confirm_right.load() ? 1 : 0; }

// ---- A Link Between Worlds' button badges: textures of their own, each a disc (or two) with a 3DS button's letter cut
// into it (the map's X and Y beside the item rings, the Items screen's X and Y plugs, the wooden A button, small white X
// and Y discs). Told by their hashes (the dumps' names: CityHash64 of their bytes, as texture packs name them); each
// disc's letter faded into the disc's own color (its grain kept) and the button's mark drawn in the letter's color: the
// letter of the pad's button bound to it (an Xbox pad's, a Nintendo pad's), the PlayStation symbol, or the bound key
// (as the text's icons, font_glyphs.cpp). A texture pack's replacement gets the same at its size.
// the letter's middle (pixels, the dump's rows top first), half its size, how the texture holds it (quarter turns; +4:
// mirrored), the radius the old letter is faded in (0: 1.3 times half its size), whether it is raised (its light strokes
// faded too), and a box (x0, y0, x1, y1) drawn again instead, each column from the pixels just above and below it (wood
// whose grain runs down the texture: its stripes go on through); shape: the texture is the letter alone (light with a dark
// edge, nothing round it), drawn again as the mark the same way
struct BadgeDisc { u32 face; float x, y, half; int turn = 0; float fade = 0.f; bool emboss = false; float box[4] = {0.f, 0.f, 0.f, 0.f}; bool shape = false; };
struct Badge { u64 hash; u32 w, h; int fmt; int n; BadgeDisc d[2]; };
constexpr Badge kBadges[] = {
    // the map's X and Y, and the Items cursor's (two discs, raised letters), held turned and mirrored: the PlayStation
    // triangle pointed left (2026-12-10, the user's zelda5.png)
    {0xC2786B1A0B977061ull, 64, 64, 13, 2, {{G::Y, 24.8f, 12.6f, 5.0f, 1 + 4, 5.6f, true}, {G::X, 11.8f, 26.6f, 5.0f, 1 + 4, 5.6f, true}}},
    // the Items screen's X and Y plugs: a raised letter (light strokes, dark shadows) in a bowl (its middle 12, 13; its
    // own shadow 5.5 pixels out), held turned and mirrored as the cursor's (a test letter F, 2026-12-10: mirrored with
    // a quarter turn alone, on its side with a half turn)
    {0x301CC1A247C6B985ull, 32, 32, 13, 1, {{G::X, 12.0f, 13.0f, 6.0f, 1 + 4, 5.5f, true}}},
    {0xA426BE6772D91BAEull, 32, 32, 13, 1, {{G::Y, 12.0f, 13.0f, 6.0f, 1 + 4, 5.5f, true}}},
    // the wooden A button (the action prompt's, "Pick up"): the A carved in it, its light bevel too, drawn again from the
    // wood above and below it (its "A" showed through the mark, 2026-12-10, the user's clip); held turned a quarter (the
    // A's top to the texture's right)
    {0x60F8A3B6430D28EAull, 64, 64, 4, 1, {{G::A, 45.3f, 32.1f, 9.0f, 3, 0.f, false, {35.f, 21.f, 57.f, 44.f}}}},
    // small white X and Y discs (the slots' in play): the texture holds its letter turned a quarter (its top to the
    // screen's left: the PlayStation triangle came out pointing left, 2026-12-09, the user); the old letter's arms
    // reach 5.7 pixels from the disc's middle (its faint outline was left behind a symbol)
    {0x969C37CFBA767552ull, 16, 16, 9, 1, {{G::X, 8.0f, 8.0f, 4.2f, 3, 6.2f}}},
    {0x94173EAB6934D653ull, 16, 16, 9, 1, {{G::Y, 8.0f, 8.0f, 4.2f, 3, 6.2f}}},
    // the map's B beside the sword (a dark disc, its letter golden as drawn: the texture's B lies on its side)
    {0xF893D3AABB260972ull, 16, 16, 13, 1, {{G::B, 7.9f, 7.9f, 4.0f, 1 + 4}}},
    // the Quick Equip's "Select" bubble's Y: the letter alone (white, a dark edge), held turned and mirrored as the
    // Items cursor's (its Y showed whatever the pad, 2026-12-10, the user's clip at 44 s)
    {0x6B6822068B041961ull, 16, 16, 13, 1, {{G::Y, 8.0f, 8.0f, 4.5f, 1 + 4, 7.5f, false, {0.f, 0.f, 0.f, 0.f}, true}}},
};
constexpr int BadgeBase = 0x100;   // (albw_glyph_sheet's numbers for them: past the icon sheets')
// The game's font sheet (font_glyphs.cpp): its spare cells drawn with the PlayStation symbols and the keys
constexpr int FontSheet = 0x80;
extern "C" int albw_font_sheet(const uint8_t* level0, uint32_t w, uint32_t h, int fmt);
extern "C" void albw_font_sheet_patch(uint8_t* rgba, uint32_t w, uint32_t h);
extern "C" unsigned albw_font_version(void);
extern "C" int albw_font_sheet_cells(uint32_t w, uint32_t h, void (*emit)(void* ctx, int x, int y, int cw, int ch, const uint8_t* rgba), void* ctx);

// what a face's badge shows now: a PlayStation symbol, or a letter (another button's, a key's); neither: the game's
void BadgeMark(u32 face, u32& symbol, char& letter) {
    symbol = 0; letter = 0;
    static const char* test = std::getenv("PWR_ALBW_BADGE_TEST");   // (a test: that letter in every badge)
    if (test && *test) { letter = *test; return; }
    const u32 dev = G::device.load(std::memory_order_relaxed);
    if (dev == G::PlayStation) symbol = G::SymbolOf(play_symbols.load(), face);
    else if (dev == G::Xbox || dev == G::Nintendo) {
        const u32 f = G::Shown(play_shown.load(), face);
        if (f != face) letter = "ABXY"[f];
    } else if (dev == G::Keyboard) letter = G::LetterOf(G::letters.load(), face);
}

void PatchBadge(const Badge& b, uint8_t* rgba, uint32_t w, uint32_t h) {
    if (w % b.w || h % b.h || w / b.w != h / b.h || !w) return;
    const float k = static_cast<float>(w / b.w);   // (a pack's: a whole multiple)
    const auto px = [&](int x, int y) { return rgba + (static_cast<std::size_t>(h - 1 - static_cast<uint32_t>(y)) * w + static_cast<uint32_t>(x)) * 4; };
    const auto lum = [](const uint8_t* p) { return (p[0] * 2 + p[1] * 5 + p[2]) / 8.f; };
    for (int i = 0; i < b.n; i++) {
        const BadgeDisc& d = b.d[i];
        u32 symbol; char letter;
        BadgeMark(d.face, symbol, letter);
        const std::vector<float>& strokes = G::LetterStrokes(letter);
        if (!symbol && strokes.empty()) continue;
        const float cx = d.x * k, cy = d.y * k, hs = d.half * k, reach = d.fade > 0.f ? d.fade * k : hs * 1.3f;
        const float soft = d.fade > 0.f ? .4f * k : hs * .2f;   // (the fade thinning out toward the reach's edge)
        const int x0 = std::max(0, static_cast<int>(cx - reach)), x1 = std::min(static_cast<int>(w) - 1, static_cast<int>(cx + reach));
        const int y0 = std::max(0, static_cast<int>(cy - reach)), y1 = std::min(static_cast<int>(h) - 1, static_cast<int>(cy + reach));
        // the disc's color (the brighter half of what is about the letter) and the letter's (its darkest tenth)
        std::vector<std::pair<float, const uint8_t*>> seen;
        for (int y = y0; y <= y1; y++)
            for (int x = x0; x <= x1; x++)
                if (std::hypot(x + .5f - cx, y + .5f - cy) < reach && px(x, y)[3] > 128) seen.push_back({lum(px(x, y)), px(x, y)});
        if (seen.size() < 16) continue;
        std::sort(seen.begin(), seen.end(), [](const auto& a, const auto& c) { return a.first < c.first; });
        float base[4] = {}, ink[4] = {};
        const std::size_t n = seen.size(), dark = std::max<std::size_t>(1, n / 10);
        if (d.emboss) {   // (a raised letter: the bowl's color the middle fifth's, between its strokes' light and shadow)
            const std::size_t a = n * 2 / 5, z = std::max(a + 1, n * 3 / 5);
            for (std::size_t j = a; j < z; j++) for (int c = 0; c < 4; c++) base[c] += seen[j].second[c] / static_cast<float>(z - a);
        } else
            for (std::size_t j = n / 2; j < n; j++) for (int c = 0; c < 4; c++) base[c] += seen[j].second[c] / static_cast<float>(n - n / 2);
        for (std::size_t j = 0; j < dark; j++) for (int c = 0; c < 4; c++) ink[c] += seen[j].second[c] / static_cast<float>(dark);
        const float base_l = (base[0] * 2 + base[1] * 5 + base[2]) / 8.f, ink_l = (ink[0] * 2 + ink[1] * 5 + ink[2]) / 8.f;
        if (base_l - ink_l < (d.emboss ? 12.f : 24.f)) continue;   // (no letter there: another texture of that hash?)
        const bool refill = d.box[2] > d.box[0];
        if (refill) {   // the box drawn again: each column from its pixels just above and below the box, in between
            const int bx0 = std::max(0, static_cast<int>(d.box[0] * k)), bx1 = std::min(static_cast<int>(w), static_cast<int>(d.box[2] * k));
            const int by0 = std::max(1, static_cast<int>(d.box[1] * k)), by1 = std::min(static_cast<int>(h) - 1, static_cast<int>(d.box[3] * k));
            for (int x = bx0; x < bx1; x++) {
                uint8_t top[4], bot[4];
                std::memcpy(top, px(x, by0 - 1), 4);
                std::memcpy(bot, px(x, by1), 4);
                for (int y = by0; y < by1; y++) {
                    const float f = static_cast<float>(y - by0 + 1) / static_cast<float>(by1 - by0 + 1);
                    uint8_t* p = px(x, y);
                    for (int c = 0; c < 4; c++) p[c] = static_cast<uint8_t>(std::lround(top[c] + (bot[c] - top[c]) * f));
                }
            }
        }
        // the mark: a letter in the stroke font (4 x 6 units, its height the old letter's), or a symbol
        const float unit = 2.f * hs / 6.f, lx = cx - 2.f * unit, ly = cy - 3.f * unit, width = hs * .17f;
        const auto seg = [](float qx, float qy, float ax, float ay, float bx, float by) {
            const float dx = bx - ax, dy = by - ay, t = std::clamp(((qx - ax) * dx + (qy - ay) * dy) / (dx * dx + dy * dy), 0.f, 1.f);
            return std::hypot(qx - ax - t * dx, qy - ay - t * dy);
        };
        const auto distance = [&](float qx, float qy) {
            for (int q = 0; q < (d.turn & 3); q++) {   // (the mark turned, and mirrored, as the texture holds its letter)
                const float dx = qx - cx, dy = qy - cy;
                qx = cx - dy; qy = cy + dx;
            }
            if (d.turn & 4) qx = 2.f * cx - qx;
            if (!strokes.empty()) {
                float best = 1e9f;
                for (std::size_t j = 0; j + 3 < strokes.size(); j += 2) {
                    if (strokes[j] < 0.f) { j -= 1; continue; }
                    if (strokes[j + 2] < 0.f) { j += 1; continue; }
                    best = std::min(best, seg(qx, qy, lx + strokes[j] * unit, ly + strokes[j + 1] * unit, lx + strokes[j + 2] * unit, ly + strokes[j + 3] * unit));
                }
                return best;
            }
            const float a = hs * .72f;
            switch (symbol) {
            case G::Cross: return std::min(seg(qx, qy, cx - a, cy - a, cx + a, cy + a), seg(qx, qy, cx - a, cy + a, cx + a, cy - a));
            case G::Circle: return std::fabs(std::hypot(qx - cx, qy - cy) - hs * .72f);
            case G::Square: {
                const float q = hs * .64f;
                return std::min({seg(qx, qy, cx - q, cy - q, cx + q, cy - q), seg(qx, qy, cx + q, cy - q, cx + q, cy + q),
                                 seg(qx, qy, cx + q, cy + q, cx - q, cy + q), seg(qx, qy, cx - q, cy + q, cx - q, cy - q)});
            }
            default: {   // Triangle, point up
                const float r = hs * .86f, ty = cy + hs * .1f;
                const float ax = cx, ay = ty - r, bx = cx + r * .866f, by = ty + r * .5f, ex = cx - r * .866f, ey = ty + r * .5f;
                return std::min({seg(qx, qy, ax, ay, bx, by), seg(qx, qy, bx, by, ex, ey), seg(qx, qy, ex, ey, ax, ay)});
            }
            }
        };
        if (d.shape) {   // the letter alone: cleared, and the mark drawn in its light color with its dark edge round it
            const float wide = hs * .4f, edge = .6f * k;
            for (int y = y0; y <= y1; y++)
                for (int x = x0; x <= x1; x++) {
                    uint8_t* p = px(x, y);
                    if (std::hypot(x + .5f - cx, y + .5f - cy) >= reach) continue;
                    float in = 0.f, out = 0.f;
                    for (int j = 0; j < 4; j++)
                        for (int m = 0; m < 4; m++) {
                            const float dd = distance(x + (m + .5f) / 4.f, y + (j + .5f) / 4.f);
                            if (dd < wide) in += 1.f / 16;
                            if (dd < wide + edge) out += 1.f / 16;
                        }
                    if (out <= 0.f) { p[3] = 0; continue; }
                    for (int c = 0; c < 3; c++) p[c] = static_cast<uint8_t>(std::lround((base[c] * in + ink[c] * (out - in)) / out));
                    p[3] = static_cast<uint8_t>(std::lround(255.f * out));
                }
            continue;
        }
        for (int y = y0; y <= y1; y++)
            for (int x = x0; x <= x1; x++) {
                uint8_t* p = px(x, y);
                const float r = std::hypot(x + .5f - cx, y + .5f - cy);
                if (r >= reach || p[3] <= 128) continue;
                // the old letter faded into the disc (the darker a pixel, the more), less toward the reach's edge
                const float off = d.emboss ? std::fabs(base_l - lum(p)) : base_l - lum(p);   // (raised: lighter too)
                const float t = refill ? 0.f : std::clamp(off / (base_l - ink_l), 0.f, 1.f) * std::clamp((reach - r) / soft, 0.f, 1.f);
                float v[4];
                for (int c = 0; c < 4; c++) v[c] = p[c] + (base[c] - p[c]) * t;
                float cover = 0.f;   // 4 x 4 samples a pixel
                for (int j = 0; j < 4; j++)
                    for (int m = 0; m < 4; m++) cover += distance(x + (m + .5f) / 4.f, y + (j + .5f) / 4.f) < width ? 1.f / 16 : 0.f;
                for (int c = 0; c < 3; c++) p[c] = static_cast<uint8_t>(std::lround(v[c] + (ink[c] - v[c]) * cover));
            }
    }
}

// pica_vk.c: whether a texture is one of the game's icon sheets (1-3) or its button badges (BadgeBase + i), 0 if not;
// by its size, format and the CityHash64 of its bytes (only computed for the sheets' sizes). PWR_ALBW_TRACE lists the
// hashes of textures of a sheet's size that are not it (a sheet of another release).
extern "C" int albw_glyph_sheet(const uint8_t* level0, uint32_t w, uint32_t h, int fmt) {
    static const int bits[16] = {32, 24, 16, 16, 16, 16, 16, 8, 8, 8, 4, 4, 4, 8, 0, 0};
    static const bool trace = std::getenv("PWR_ALBW_TRACE") != nullptr;
    if (albw_font_sheet(level0, w, h, fmt)) return FontSheet;
    for (std::size_t i = 0; i < sizeof kBadges / sizeof kBadges[0]; ++i) {
        const Badge& b = kBadges[i];
        if (w != b.w || h != b.h || fmt != b.fmt) continue;
        if (Common::CityHash64(reinterpret_cast<const char*>(level0), std::size_t{w} * h * bits[fmt & 15] / 8) == b.hash) {
            static unsigned told;
            if (!(told >> i & 1)) { told |= 1u << i; std::fprintf(stderr, "albw: button badge %zu (%016llx) found: drawn for the device\n", i, static_cast<unsigned long long>(b.hash)); }
            return BadgeBase + static_cast<int>(i);
        }
    }
    for (std::size_t i = 0; i < G::Sheets.size(); ++i) {
        const auto& sheet = G::Sheets[i];
        if (w != sheet.width || h != sheet.height || static_cast<u32>(fmt) != sheet.format) continue;
        const u64 hash = Common::CityHash64(reinterpret_cast<const char*>(level0), std::size_t{w} * h * bits[fmt & 15] / 8);
        if (hash == sheet.hash) return static_cast<int>(i) + 1;
        static u64 seen[32]; static int nseen;
        bool dup = false; for (int j = 0; j < nseen; ++j) dup |= seen[j] == hash;
        if (trace && !dup && nseen < 32) {
            seen[nseen++] = hash;
            std::fprintf(stderr, "albw: not icon sheet %zu: %ux%u fmt %d hash %016llx\n", i + 1, w, h, fmt, static_cast<unsigned long long>(hash));
        }
    }
    return 0;
}
// the face cells of an upload of sheet (1-3), RGBA rows bottom first, the game's size or a whole multiple (a pack)
extern "C" void albw_glyph_patch(int sheet, uint8_t* rgba, uint32_t w, uint32_t h) {
    if (sheet == FontSheet) { albw_font_sheet_patch(rgba, w, h); return; }
    if (sheet >= BadgeBase && sheet < BadgeBase + static_cast<int>(sizeof kBadges / sizeof kBadges[0])) {
        PatchBadge(kBadges[sheet - BadgeBase], rgba, w, h);
        return;
    }
    if (sheet < 1 || sheet > static_cast<int>(G::Sheets.size())) return;
    const auto& s = G::Sheets[static_cast<std::size_t>(sheet - 1)];
    const G::Image image{rgba, w, h, 4};
    const bool dialog = sheet == DialogSheet;
    const u32 shown = (dialog ? dialog_shown : G::shown).load(), symbols = (dialog ? dialog_symbols : G::symbols).load();
    const u32 letters = G::letters.load(), shoulders = G::shoulder_letters.load(), dpad = G::dpad_letters.load();
    if (!G::Fits(s, image) || (shown == G::Identity && !symbols && !letters && !shoulders && !dpad)) return;
    const G::Icons icons = G::Read(s, image);
    G::Write(s, image, icons, shown);
    G::WriteSymbols(s, image, icons, symbols, letters);
    G::WriteShoulders(s, image, shoulders);
    G::WriteDpad(s, image, icons, dpad);
}
extern "C" unsigned albw_glyph_version(void) { return version.load(std::memory_order_relaxed); }
// the version a sheet's drawing has: the font sheet's changes only with what its spares hold (font_glyphs.cpp), so the
// menus' layout coming and going (a dialog over play) never uploads ALBW 4K's 4096 x 8192 font again
// pica_vk.c: a sheet's cells alone, drawn again in place (the font sheet's: font_glyphs.cpp); 0: the sheet whole again
extern "C" int albw_glyph_cells(int sheet, uint32_t w, uint32_t h, void (*emit)(void* ctx, int x, int y, int cw, int ch, const uint8_t* rgba), void* ctx) {
    return sheet == FontSheet ? albw_font_sheet_cells(w, h, emit, ctx) : 0;
}
// (tests: a texture's hash as packs and dumps name it)
extern "C" uint64_t albw_texture_new_hash(const uint8_t* level0, uint32_t w, uint32_t h, int fmt) {
    static const int bits[16] = {32, 24, 16, 16, 16, 16, 16, 8, 8, 8, 4, 4, 4, 8, 0, 0};
    return Common::CityHash64(reinterpret_cast<const char*>(level0), std::size_t{w} * h * bits[fmt & 15] / 8);
}
extern "C" unsigned albw_glyph_version_of(int sheet) { return sheet == FontSheet ? albw_font_version() : albw_glyph_version(); }

// compositor.cpp: the face icon showing the pad button play binds a control to (albw.h). A pad's face icons show, each,
// the button its face is bound to in the layout the icons follow now (Apply: the menus' in menus), so the one that shows
// play's button for the control is the face whose binding in that layout is that button.
extern "C" int albw_glyph_play_face(int control, int* pad_button) {
    const u32 dev = G::device.load(std::memory_order_relaxed);
    *pad_button = -1;
    if (dev != G::Xbox && dev != G::PlayStation && dev != G::Nintendo) return -2;
    const int b = control >= 0 && control < C_COUNT ? input_pad_bound(control, 0) : -1;
    *pad_button = b;
    if (b < SDL_CONTROLLER_BUTTON_A || b > SDL_CONTROLLER_BUTTON_Y) return -1;
    const bool icons_menu = MenuLayout(dev, true);
    for (int face = 0; face < static_cast<int>(G::FaceCount); ++face)
        if (input_pad_bound(face, icons_menu) == b) return face;
    return -1;
}
extern "C" const char* albw_pad_label(int button) { return Label(button); }
