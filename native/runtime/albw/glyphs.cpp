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
#ifdef __SWITCH__
    default: return G::Nintendo;   // (the Switch's own controllers: SDL knows no type for them there)
#else
    default: return G::Xbox;   // Xbox, Steam's virtual pads (SDL names the pad behind them when it can), others
#endif
    }
}

u32 Forced() {
    static int forced = -1;
    if (forced < 0) {
        const char* e = std::getenv("ALBW_BUTTON_ICONS");
        forced = !e ? 0 : !std::strcmp(e, "xbox") ? G::Xbox : !std::strcmp(e, "playstation") || !std::strcmp(e, "ps") ? G::PlayStation
                 : !std::strcmp(e, "nintendo") ? G::Nintendo : !std::strcmp(e, "keyboard") ? G::Keyboard : !std::strcmp(e, "touch") ? G::TouchScreen : 0;
    }
    return static_cast<u32>(forced);
}

// the family whose layout the pad's buttons follow: the forced icons' (tests), else the pad used last
u32 PadFamily() {
    const u32 f = Forced();
    return f == G::Xbox || f == G::PlayStation || f == G::Nintendo ? f : DeviceOf(static_cast<int>(device_type));
}
// The game's menus take the bindings as play does (2026-12-10, the user: "right now you have X accepts in menus, but
// then circle does certain actions like pickups or things and that seems inconsistent"; the Controls tab's face
// buttons set both, Cross / A choosing and acting by default). Until then a pad other than a Nintendo one chose with its
// bottom button and went back with its right one in the game's menus, whatever A and B did in play (the menus'
// layout), unless the Nintendo menu layout was on. menu_input and menu_icons (albw_buttons_state) are kept, unused.
bool MenusLayoutFor(u32) { return false; }
bool MenuLayout(u32, bool = false) { return false; }
// the buttons that choose and go back in the game's menus and touch mode: the face buttons bound to its A and B (else
// the bottom and right ones, a Nintendo pad's right and bottom ones)
bool Face(int b) { return b >= SDL_CONTROLLER_BUTTON_A && b <= SDL_CONTROLLER_BUTTON_Y; }
int SettingsChoose(u32 family) { return family == G::Nintendo ? SDL_CONTROLLER_BUTTON_B : SDL_CONTROLLER_BUTTON_A; }
int SettingsBack(u32 family) { return family == G::Nintendo ? SDL_CONTROLLER_BUTTON_A : SDL_CONTROLLER_BUTTON_B; }
int ChooseButton(u32 family) {
    const int a = input_pad_binds()[C_A];
    return Face(a) ? a : SettingsChoose(family);
}
int BackButton(u32 family) {
    const int choose = ChooseButton(family);
    const int b = input_pad_binds()[C_B];
    if (Face(b) && b != choose) return b;
    return choose == SettingsChoose(family) ? SettingsBack(family) : SettingsChoose(family);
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
    case G::PadMenuChoose: return Label(SettingsChoose(dev));
    case G::PadMenuCancel: return Label(SettingsBack(dev));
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
        static const char* const names[] = {"unknown", "keyboard", "Xbox", "PlayStation", "Nintendo", "the touch controls (the game's own)"};
        std::fprintf(stderr, "albw: buttons: %s\n", names[dev]);
    }
}

} // namespace

// video.c: the input just used. pad = 0: the keyboard or mouse, 2: the touch controls (their buttons are the 3DS's: the
// game's own icons, whatever the bindings), else a pad of SDL type sdl_type.
extern "C" void albw_input_device(int pad, int sdl_type) {
    static bool named;
    if (!named) {
        named = true;
        G::key_name.store(KeyName); G::pad_name.store(PadName); G::role_name.store(RoleName);
    }
    if (const u32 f = Forced()) { Apply(f); return; }
    if (pad == 2) { if (G::device.load(std::memory_order_relaxed) != G::TouchScreen) Apply(G::TouchScreen); return; }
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
// video.c: the pad buttons that choose and go back (SDL's, by position) in touch mode (the game's A and B)
extern "C" int albw_pad_choose(void) { return ChooseButton(PadFamily()); }
extern "C" int albw_pad_back(void) { return BackButton(PadFamily()); }
// overlay_host.cpp: ...in the port's settings menu, whatever the bindings (changing them there never moves its own)
extern "C" int albw_settings_choose(void) { return SettingsChoose(PadFamily()); }
extern "C" int albw_settings_back(void) { return SettingsBack(PadFamily()); }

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
    // the Items screen's tutorial (the lamp just got: "press Y to equip it"): the Y slot's grey bowl with its letter cut
    // in, and the small disc in the red ring that points at the item, held turned and mirrored as the plugs' (both still
    // said Y on a PlayStation pad, 2026-12-10, the user's state)
    {0x36C32D3B949F0D98ull, 32, 32, 13, 1, {{G::Y, 14.5f, 15.0f, 4.0f, 1 + 4, 5.5f}}},
    {0x91CAF17998CE63B1ull, 16, 16, 13, 1, {{G::Y, 8.2f, 8.8f, 3.8f, 1 + 4, 5.2f}}},
};
constexpr int BadgeBase = 0x100;   // (albw_glyph_sheet's numbers for them: past the icon sheets')
// The game's font sheet (font_glyphs.cpp): its spare cells drawn with the PlayStation symbols and the keys
constexpr int FontSheet = 0x80;
extern "C" int albw_font_sheet(const uint8_t* level0, uint32_t w, uint32_t h, int fmt);
extern "C" void albw_font_sheet_patch(uint8_t* rgba, uint32_t w, uint32_t h);
extern "C" void albw_font_sheet_fill(const uint8_t* level0, uint32_t gw, uint32_t gh, const uint8_t* pack, uint8_t* out, uint32_t w, uint32_t h);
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

// what the L or R button (0, 1) shows: the bound button's PlayStation symbol (a face button), or its name in up to two
// letters or digits (an Xbox pad's LB, RB, LT, RT, a PlayStation pad's L1, R1, L2, R2, a Nintendo pad's ZL, ZR, a face
// button's letter, the keyboard's key); false: the game's own (a Nintendo pad's L and R, a longer name)
bool ShoulderMark(int which, char text[3], u32& symbol) {
    text[0] = 0; symbol = 0;
    static const char* test = std::getenv("PWR_ALBW_BADGE_TEST");   // (a test: that letter in every badge)
    if (test && *test) { text[0] = *test; text[1] = 0; return true; }
    const u32 dev = G::device.load(std::memory_order_relaxed);
    if (dev == G::Keyboard) {
        const char c = static_cast<char>(G::shoulder_letters.load() >> (which * 8) & 0xFF);
        if (!c) return false;
        text[0] = c; text[1] = 0;
        return true;
    }
    if (dev != G::Xbox && dev != G::PlayStation && dev != G::Nintendo) return false;
    const int b = input_pad_bound(C_L + which, 0);
    if (b >= SDL_CONTROLLER_BUTTON_A && b <= SDL_CONTROLLER_BUTTON_Y) {
        static const u32 ps[4] = {G::Cross, G::Circle, G::Square, G::Triangle};
        if (dev == G::PlayStation) { symbol = ps[b]; return true; }
        text[0] = (dev == G::Xbox ? "ABXY" : "BAYX")[b]; text[1] = 0;
        return true;
    }
    const char* l = b >= 0 ? Label(b) : "";
    const std::size_t n = std::strlen(l);
    if (!n || n > 2) return false;
    for (std::size_t i = 0; i < n; i++)
        if (!((l[i] >= 'A' && l[i] <= 'Z') || (l[i] >= '0' && l[i] <= '9'))) return false;
    if (dev == G::Nintendo && !std::strcmp(l, which ? "R" : "L")) return false;   // (the game's own)
    std::memcpy(text, l, n + 1);
    return true;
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

// ---- The file select's delete prompt: the buttons to hold, X, L and R, as three icons of their own (white strokes, the
// edges soft: a ring with the 3DS's X cross in it, and a box with a letter); they light up as each is held. The frame
// stays; the mark inside is cleared and drawn again in the same white for the device: the button the 3DS's X is bound
// to (its PlayStation symbol, its letter, the key's), the shoulders' names (L1, LB, a key's letter). On a PlayStation
// pad the 3DS's X cross read as Cross, the bottom button, where the button is Triangle (2026-12-10, the user: "it still
// says hold X, L, R for my playstation controller"). Each texture holds its icon turned a quarter (the L reads as a
// gamma): the mark is turned as the badges' are. Held, each shows a glow behind it, a texture of its own (the icon's
// strokes with a soft halo, 4 pixels): drawn again the same way, the new mark with a halo, and the frame's halo inside
// it drawn again from the frame's inner edge (the old mark's halo met it there: its traces stayed).
// what: 0-3 a face, 4 L, 5 R; the inside cleared: the ring's (radius) or the box's; the mark's half height; the turn;
// the halo (a glow's)
struct Outline { u64 hash; u32 w, h; int fmt; int what; float cx, cy, ring; float box[4]; float half; int turn; float halo; };
constexpr Outline kOutlines[] = {
    {0x4D30357662044797ull, 64, 64, 9, G::X, 40.5f, 24.0f, 13.2f, {0.f, 0.f, 0.f, 0.f}, 8.5f, 3, 0.f},
    {0xE0497D6DD625A22Full, 64, 64, 9, 4, 40.5f, 24.0f, 0.f, {29.f, 12.f, 53.f, 37.f}, 9.5f, 3, 0.f},
    {0xB2DF87916FA2C729ull, 64, 64, 9, 5, 40.5f, 24.0f, 0.f, {29.f, 12.f, 53.f, 37.f}, 9.5f, 3, 0.f},
    // their glows (X's and R's only alpha: A4)
    // their glows (X's and R's only alpha: A4): the frame's glow whole a pixel past the part cleared (measured: the ring's
    // from radius 15, the boxes' within x 26.6..54.7, y 10.7..38.6), fading inward over 4 pixels
    {0x8A7A2D3C0BBD36E0ull, 64, 64, 11, G::X, 40.5f, 24.0f, 14.0f, {0.f, 0.f, 0.f, 0.f}, 8.5f, 3, 4.5f},
    {0xC41CF54484BABBD2ull, 64, 64, 9, 4, 40.5f, 24.0f, 0.f, {27.6f, 11.7f, 53.7f, 37.6f}, 9.5f, 3, 4.5f},
    {0x5AA1B4F6602B26AEull, 64, 64, 11, 5, 40.5f, 24.0f, 0.f, {27.6f, 11.7f, 53.7f, 37.6f}, 9.5f, 3, 4.5f},
};
constexpr int OutlineBase = 0x180;

void PatchOutline(const Outline& o, uint8_t* rgba, uint32_t w, uint32_t h) {
    if (w % o.w || h % o.h || w / o.w != h / o.h || !w) return;
    u32 symbol = 0;
    char text[3] = {};
    if (o.what < 4) { char letter; BadgeMark(static_cast<u32>(o.what), symbol, letter); text[0] = letter; text[1] = 0; }
    else ShoulderMark(o.what - 4, text, symbol);
    const std::size_t nch = std::strlen(text);
    if (!symbol && !nch) return;
    for (std::size_t i = 0; i < nch; i++) if (G::LetterStrokes(text[i]).empty()) return;
    const float k = static_cast<float>(w / o.w);
    const auto px = [&](int x, int y) { return rgba + (static_cast<std::size_t>(h - 1 - static_cast<uint32_t>(y)) * w + static_cast<uint32_t>(x)) * 4; };
    const float cx = o.cx * k, cy = o.cy * k, hs = o.half * k;
    const auto inside = [&](float x, float y) {
        if (o.ring > 0.f) return std::hypot(x - cx, y - cy) < o.ring * k;
        return x >= o.box[0] * k && x < o.box[2] * k && y >= o.box[1] * k && y < o.box[3] * k;
    };
    // the strokes: as wide as the game's (two letters narrower), a unit of the stroke font's 4 x 6 grid fitted across
    const float wide = (nch > 1 ? .17f : .22f) * hs;
    const float unit = nch > 1 ? std::min(2.f * hs / 6.f, 2.f * hs * 1.05f / (4.f * nch + 1.3f * (nch - 1)) ) : 2.f * hs / 6.f;
    const float total = nch ? (4.f * nch + 1.3f * (nch - 1)) * unit : 0.f;
    const auto seg = [](float qx, float qy, float ax, float ay, float bx, float by) {
        const float dx = bx - ax, dy = by - ay, t = std::clamp(((qx - ax) * dx + (qy - ay) * dy) / (dx * dx + dy * dy), 0.f, 1.f);
        return std::hypot(qx - ax - t * dx, qy - ay - t * dy);
    };
    const auto distance = [&](float qx, float qy) {
        for (int q = 0; q < (o.turn & 3); q++) { const float dx = qx - cx, dy = qy - cy; qx = cx - dy; qy = cy + dx; }
        if (o.turn & 4) qx = 2.f * cx - qx;
        if (nch) {
            float best = 1e9f;
            for (std::size_t c = 0; c < nch; c++) {
                const std::vector<float>& st = G::LetterStrokes(text[c]);
                const float lx = cx - total * .5f + static_cast<float>(c) * 5.3f * unit, ly = cy - 3.f * unit;
                for (std::size_t j = 0; j + 3 < st.size(); j += 2) {
                    if (st[j] < 0.f) { j -= 1; continue; }
                    if (st[j + 2] < 0.f) { j += 1; continue; }
                    best = std::min(best, seg(qx, qy, lx + st[j] * unit, ly + st[j + 1] * unit, lx + st[j + 2] * unit, ly + st[j + 3] * unit));
                }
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
    const float halo = o.halo * k;
    const int reach = static_cast<int>(std::ceil((o.ring > 0.f ? o.ring : std::max(o.box[2] - o.box[0], o.box[3] - o.box[1])) * k + halo));
    const int x0 = std::max(0, static_cast<int>(cx) - reach), x1 = std::min(static_cast<int>(w) - 1, static_cast<int>(cx) + reach);
    const int y0 = std::max(0, static_cast<int>(cy) - reach), y1 = std::min(static_cast<int>(h) - 1, static_cast<int>(cy) + reach);
    uint8_t ink[3] = {255, 255, 255};   // the strokes' color: the texture's most opaque pixel's (an A4 glow has none of its own)
    {
        int best = -1;
        for (int y = y0; y <= y1; y++)
            for (int x = x0; x <= x1; x++) if (px(x, y)[3] > best) { best = px(x, y)[3]; std::memcpy(ink, px(x, y), 3); }
    }
    for (int y = y0; y <= y1; y++)
        for (int x = x0; x <= x1; x++) {
            const bool in = inside(x + .5f, y + .5f);
            if (!in && halo <= 0.f) continue;
            float cover = 0.f;   // 4 x 4 samples a pixel, the edge softened over half a pixel as the game's, or the halo
            for (int j = 0; j < 4; j++)
                for (int m = 0; m < 4; m++) {
                    const float d = distance(x + (m + .5f) / 4.f, y + (j + .5f) / 4.f);
                    const float mh = nch > 1 ? halo * .75f : halo;   // (two letters: thinner strokes, a halo to match)
                    const float c = halo > 0.f ? std::pow(std::clamp((wide + mh - d) / mh, 0.f, 1.f), 1.5f)
                                               : std::clamp((wide - d) / (.5f * k) + .5f, 0.f, 1.f);
                    cover += c / 16.f;
                }
            if (in && halo > 0.f) {   // (the frame's halo inward: by the distance to its inner edge, a pixel past the cleared part)
                const float fx = x + .5f, fy = y + .5f;
                const float edge = o.ring > 0.f ? (o.ring + 1.f) * k - std::hypot(fx - cx, fy - cy)
                                                : std::min({fx - (o.box[0] - 1.f) * k, (o.box[2] + 1.f) * k - fx, fy - (o.box[1] - 1.f) * k, (o.box[3] + 1.f) * k - fy});
                cover = std::max(cover, std::pow(std::clamp((halo - edge) / halo, 0.f, 1.f), 1.5f));
            }
            uint8_t* p = px(x, y);
            const int a = static_cast<int>(std::lround(255.f * cover));
            // (the color as the game's textures have it: an icon's the strokes' where nearly opaque, black at the soft
            // edges and where clear (the icon dimmed after a press showed its color where its alpha was 0: the mark hidden
            // in white); a glow's its color throughout)
            const auto put = [&] { if (halo > 0.f || a >= 0xF0) std::memcpy(p, ink, 3); else p[0] = p[1] = p[2] = 0; p[3] = static_cast<uint8_t>(a); };
            if (in) put();   // (the inside: cleared, the new mark)
            else if (a > p[3]) put();   // (a halo reaching out: over the frame's)
        }
}

// pica_vk.c: whether a texture is one of the game's icon sheets (1-3) or its button badges (BadgeBase + i), 0 if not;
// by its size, format and the CityHash64 of its bytes (only computed for the sheets' sizes). PWR_ALBW_TRACE lists the
// hashes of textures of a sheet's size that are not it (a sheet of another release).
extern "C" int albw_glyph_sheet(const uint8_t* level0, uint32_t w, uint32_t h, int fmt) {
    static const int bits[16] = {32, 24, 16, 16, 16, 16, 16, 8, 8, 8, 4, 4, 4, 8, 0, 0};
    static const bool trace = std::getenv("PWR_ALBW_TRACE") != nullptr;
    if (albw_font_sheet(level0, w, h, fmt)) return FontSheet;
    {   /* PWR_ALBW_TEXHASH=<w>x<h>:<format> (a test): each texture of that size and format once, its hash (as packs name
           it), and its bytes in texhash_<hash>.bin in the working folder, to tell icons apart for the tables here */
        static int tw = -2, th, tf;
        if (tw == -2) { tw = -1; if (const char* e = std::getenv("PWR_ALBW_TEXHASH")) std::sscanf(e, "%dx%d:%d", &tw, &th, &tf); }
        if (tw > 0 && static_cast<int>(w) == tw && static_cast<int>(h) == th && fmt == tf) {
            const u64 hh = Common::CityHash64(reinterpret_cast<const char*>(level0), std::size_t{w} * h * bits[fmt & 15] / 8);
            static u64 seen[64]; static int ns; bool dup = false; for (int i = 0; i < ns; i++) dup |= seen[i] == hh;
            if (!dup && ns < 64) {
                seen[ns++] = hh;
                std::fprintf(stderr, "texhash: %ux%u fmt %d %016llx\n", w, h, fmt, static_cast<unsigned long long>(hh));
                char fn[64]; std::snprintf(fn, sizeof fn, "texhash_%016llx.bin", static_cast<unsigned long long>(hh));   // (its bytes)
                if (FILE* f = std::fopen(fn, "wb")) { std::fwrite(level0, 1, std::size_t{w} * h * bits[fmt & 15] / 8, f); std::fclose(f); }
            }
        }
    }
    for (std::size_t i = 0; i < sizeof kBadges / sizeof kBadges[0]; ++i) {
        const Badge& b = kBadges[i];
        if (w != b.w || h != b.h || fmt != b.fmt) continue;
        if (Common::CityHash64(reinterpret_cast<const char*>(level0), std::size_t{w} * h * bits[fmt & 15] / 8) == b.hash) {
            static unsigned told;
            if (!(told >> i & 1)) { told |= 1u << i; std::fprintf(stderr, "albw: button badge %zu (%016llx) found: drawn for the device\n", i, static_cast<unsigned long long>(b.hash)); }
            return BadgeBase + static_cast<int>(i);
        }
    }
    for (std::size_t i = 0; i < sizeof kOutlines / sizeof kOutlines[0]; ++i) {
        const Outline& o = kOutlines[i];
        if (w != o.w || h != o.h || fmt != o.fmt) continue;
        if (Common::CityHash64(reinterpret_cast<const char*>(level0), std::size_t{w} * h * bits[fmt & 15] / 8) == o.hash) {
            static unsigned told;
            if (!(told >> i & 1)) { told |= 1u << i; std::fprintf(stderr, "albw: button icon %zu (%016llx) found: drawn for the device\n", i, static_cast<unsigned long long>(o.hash)); }
            return OutlineBase + static_cast<int>(i);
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
// a pack's upload of a sheet, before its cells are drawn: the characters its font lacks, from the game's sheet (level0)
extern "C" void albw_glyph_fill(int sheet, const uint8_t* level0, uint32_t gw, uint32_t gh, const uint8_t* pack, uint8_t* out, uint32_t w, uint32_t h) {
    if (sheet == FontSheet) albw_font_sheet_fill(level0, gw, gh, pack, out, w, h);
}
// the face cells of an upload of sheet (1-3), RGBA rows bottom first, the game's size or a whole multiple (a pack)
extern "C" void albw_glyph_patch(int sheet, uint8_t* rgba, uint32_t w, uint32_t h) {
    if (sheet == FontSheet) { albw_font_sheet_patch(rgba, w, h); return; }
    if (sheet >= BadgeBase && sheet < BadgeBase + static_cast<int>(sizeof kBadges / sizeof kBadges[0])) {
        PatchBadge(kBadges[sheet - BadgeBase], rgba, w, h);
        return;
    }
    if (sheet >= OutlineBase && sheet < OutlineBase + static_cast<int>(sizeof kOutlines / sizeof kOutlines[0])) {
        PatchOutline(kOutlines[sheet - OutlineBase], rgba, w, h);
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
// font_glyphs.cpp: what the font's L and R glyphs (0, 1) show (ShoulderMark): 1 with text (up to 2 characters) or a
// PlayStation symbol (G::Symbol), 0 for the game's own
extern "C" int albw_shoulder_mark(int which, char* text, unsigned* symbol) {
    char t[3]; u32 sym = 0;
    if (!ShoulderMark(which, t, sym)) { text[0] = 0; *symbol = 0; return 0; }
    std::memcpy(text, t, 3); *symbol = sym;
    return 1;
}
