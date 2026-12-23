// Touch controls for phones and tablets (discussion #45; Android, or any build with PWR_ALBW_TOUCH_CONTROLS=1): the 3DS's
// buttons and circle pad drawn over the picture and held by fingers, so the game plays without a controller. From
// 3DNewLand's (its issue 1) and msr2ds's (its #110 and #114), for a game with much more on its touch screen:
// - In play: a stick where its finger lands at the left, A, B, X and Y in the 3DS's places (a finger slides from one to the
//   next), L and R, and small buttons for the port's Items, Map and Gear, Start and the settings (Menu). The game's own
//   action prompt at the lower right ("A Touch") is A too.
// - While someone talks: A and B alone, beside the window's text and choices; the stick, which picks one, is drawn only while
//   it is held.
// - A finger on the touch screen's menus over the view (the map, Items, Gear, the file select) is the stylus there, any
//   finger, whatever the others hold. Around them only the buttons there is room and use for: with the map up Close, Items
//   and Gear; beside a menu A, B and Start; over Items and Gear none (all of it is touched, its Close bar too).
// - The title, the story in paintings and the opening wait for A: a touch anywhere is A there.
// - 3DS mode: both screens as the 3DS has them; its touch screen takes fingers through SDL's mouse (video.c).
// How they reach the game: input_touchpad (input.c) each frame, as the 3DS's own buttons (no bindings in between), and
// input_touch for the stylus. A button is held for 60 ms at least: a tap whose down and up one slow frame reads together
// would never reach the game. SDL also makes mouse events of the first finger; those of one that landed on a control or on
// the touch screen are dropped, so a button is not also a tap on the game.
// Not over the settings or the launcher (fingers are the mouse there), nor in stereoscopic 3D. They go away once a controller
// or a bound key is used and come back at the next touch. CONTROLS tab: Touch controls (on by default; Android only), their
// size and opacity.
// PWR_TEST_TOUCHES=<s>:<finger>:<x>,<y>|up,...: fingers put down, moved (the same finger again) and lifted at those times
// (from the quick load with PWR_TEST_FROM_LOAD), x and y fractions of the window (a test on any computer).
#include <SDL.h>
#include <imgui.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <vector>
#include "albw.h"
extern "C" {
#include "input.h"
}
#include "albw/presentation.h"

extern "C" double albw_test_clock(double t0);          // input.c
extern "C" int albw_overlay_visible(void);             // overlay_host.cpp
extern "C" int albw_overlay_launcher_mode(void);
extern "C" void albw_overlay_toggle(void);
extern "C" int video_stereo(void);                     // video.c

namespace {
namespace P = ALBW::Presentation;

enum Shape { Round, Pill };
enum Id { A, B, X, Y, L, R, Items, Map, Gear, Close, Start, Select, Menu, Count };
constexpr int Stick = 100, Stylus = 101, Tap = 102, None = -1;   // (what else a finger can hold)
struct Button {
    Id id;
    const char* label;
    int control;          // C_*, or -1 for the port's own (Menu)
    Shape shape;
    float x, y, hw, hh;   // its middle and half its size (drawable pixels)
};
struct Finger { SDL_FingerID id; int owner; };
struct State {
    std::mutex lock;
    float w = 0, h = 0, size = 0;        // the drawable's size and the setting's, as laid out
    int mode = -1;
    float u = 0;                         // the unit: a hundredth of the shorter side, by the setting
    std::vector<Button> buttons;
    bool stick = false;                  // this mode has the stick
    std::vector<Finger> fingers;
    float stick_x = 0, stick_y = 0;      // its base (while a finger holds it), the knob's offset as a fraction (-1..1)
    float knob_x = 0, knob_y = 0;
    bool mouse_dropped = false;          // SDL's mouse made of a finger of ours: dropped until it lifts
    bool by_pad = false;                 // a controller or a key was used after the last touch
    unsigned down_ms[C_COUNT]{}, until_ms[C_COUNT]{};   // when each control was last pressed; let go early: held until then
    unsigned stylus_ms = 0, stylus_until = 0;   // the same for a touch on the touch screen (stylus_until: 0 none let go early)
} st;
constexpr unsigned HoldMs = 60;

bool Here() {   // a phone or a tablet
#ifdef __ANDROID__
    return true;
#else
    static const bool here = std::getenv("PWR_ALBW_TOUCH_CONTROLS") != nullptr;
    return here;
#endif
}
bool Enabled() { return Here() && P::touch_controls.load(std::memory_order_relaxed); }
// the game shows, not the settings, the launcher or a pair of stereoscopic pictures
bool Playing() { return Enabled() && st.w > 0 && !albw_overlay_visible() && !albw_overlay_launcher_mode() && !video_stereo(); }
bool Active() { return Playing() && !st.by_pad; }

bool HasStick() { return st.stick; }
float StickRadius() { return 14.f * st.u; }
void StickRest(float* x, float* y) { *x = std::max(26.f * st.u, StickRadius() + 3.f * st.u); *y = st.h - 30.f * st.u; }
bool InStickZone(float x, float y) { return x < st.w * .42f && y > st.h * .3f; }

int FindFinger(SDL_FingerID id) {
    for (std::size_t i = 0; i < st.fingers.size(); i++) if (st.fingers[i].id == id) return static_cast<int>(i);
    return -1;
}
const Button* Find(int id) {
    for (const Button& b : st.buttons) if (b.id == id) return &b;
    return nullptr;
}
void Press(int control) { if (control >= 0) st.down_ms[control] = SDL_GetTicks(); }
void LetGo(int control) { if (control >= 0) st.until_ms[control] = st.down_ms[control] + HoldMs; }
int ControlOf(int owner) {
    if (owner == Tap) return C_A;
    const Button* b = Find(owner);
    return b ? b->control : -1;
}
void Release(int i) {
    const int owner = st.fingers[static_cast<std::size_t>(i)].owner;
    if (owner == Stick) st.knob_x = st.knob_y = 0;
    if (owner == Stylus) {   // (a quick tap is over before the game looks, once a frame)
        st.stylus_until = st.stylus_ms + HoldMs;
        if (static_cast<int>(st.stylus_until - SDL_GetTicks()) <= 0) { st.stylus_until = 0; input_touch(0, -1, -1); }
        else if (!st.stylus_until) st.stylus_until = 1;
    }
    LetGo(ControlOf(owner));
    st.fingers.erase(st.fingers.begin() + i);
}
void ReleaseAll() { while (!st.fingers.empty()) Release(static_cast<int>(st.fingers.size()) - 1); }
bool Held(int owner) {
    for (const Finger& f : st.fingers) if (f.owner == owner) return true;
    return false;
}

// The controls of a mode (albw.h ALBW_TOUCH_*) in a drawable of w x h, clear of the game's HUD (the hearts and the energy
// gauge at the upper left, the items at the upper right, the rupees at the lower left) and of its menus (under the lock)
void Layout(float w, float h, int mode) {
    const float size = std::clamp(P::touch_size.load(std::memory_order_relaxed), .7f, 1.3f);
    if (w == st.w && h == st.h && mode == st.mode && size == st.size) return;
    const float u = std::min(w, h) / 100.f * size;
    std::vector<Button> b;
    const auto round = [&](Id id, const char* label, int control, float x, float y, float r = 7.6f) { b.push_back({id, label, control, Round, x, y, r * u, r * u}); };
    const auto pill = [&](Id id, const char* label, int control, float x, float y, float hw = 8.f, float hh = 4.2f) { b.push_back({id, label, control, Pill, x, y, hw * u, hh * u}); };
    const float edge = w - 13.f * u;   // the right column's middle
    const auto corner = [&] {   // Start and the settings, at the top's middle
        pill(Start, "Start", C_START, w * .5f - 9.5f * u, 5.5f * u);
        pill(Menu, "Menu", -1, w * .5f + 9.5f * u, 5.5f * u);
    };
    const auto pad = [&] {   // the 3DS's buttons
        const float cx = w - 33.f * u, cy = h - 32.f * u, d = 14.f * u;   // (clear of the action prompt)
        round(A, "A", C_A, cx + d, cy);
        round(B, "B", C_B, cx, cy + d);
        round(X, "X", C_X, cx, cy - d);
        round(Y, "Y", C_Y, cx - d, cy);
        pill(L, "L", C_L, 14.f * u, h - 58.f * u, 8.f, 4.6f);
        pill(R, "R", C_R, edge, h - 58.f * u, 8.f, 4.6f);
    };
    bool stick = false;
    switch (mode) {
    case ALBW_TOUCH_PLAY: {
        pad();
        corner();
        stick = true;
        const float row = h - 71.f * u;
        pill(Items, "Items", C_SELECT, edge, row);
        pill(Map, "Map", C_ZL, edge - 18.f * u, row);
        pill(Gear, "Gear", C_GEAR, edge - 36.f * u, row);
        break;
    }
    case ALBW_TOUCH_TALK:   // (the strip beside the talk window at 16:9 and wider)
        round(A, "A", C_A, w - 7.4f * u, h - 33.f * u, 6.4f);
        round(B, "B", C_B, w - 7.4f * u, h - 17.f * u, 6.4f);
        corner();
        stick = true;
        break;
    case ALBW_TOUCH_3DS:
        pad();
        stick = true;   // (Start, Select and Menu beside the screens, not over the top one)
        pill(Menu, "Menu", -1, 14.f * u, 7.f * u);
        pill(Start, "Start", C_START, edge, 7.f * u);
        pill(Select, "Select", C_SELECT, edge, 19.f * u);
        break;
    case ALBW_TOUCH_MAP:   // (L and R touch its Gear and Items buttons, B puts it away or is its Cancel: screen.cpp)
        pill(Items, "Items", C_R, edge, h - 58.f * u);
        pill(Gear, "Gear", C_L, edge, h - 45.f * u);
        pill(Close, "Close", C_B, edge, h - 28.f * u, 8.f, 5.4f);
        break;
    case ALBW_TOUCH_MENU:
        round(A, "A", C_A, edge, h - 46.f * u);
        round(B, "B", C_B, edge, h - 28.f * u);
        pill(Start, "Start", C_START, 13.f * u, h - 46.f * u);   // (beside the menu too: its heading is at the top's middle)
        pill(Menu, "Menu", -1, 13.f * u, h - 28.f * u);
        break;
    case ALBW_TOUCH_TAP:
        corner();
        break;
    default:   // (Items and Gear: touched, all of them)
        break;
    }
    // a finger keeps what it holds while that is still there (the stick and A, from play to someone talking and back)
    if (mode != st.mode)
        for (std::size_t i = st.fingers.size(); i-- > 0;) {
            const int owner = st.fingers[i].owner;
            if (owner == Stick ? stick : std::any_of(b.begin(), b.end(), [&](const Button& k) { return k.id == owner; })) continue;
            Release(static_cast<int>(i));
        }
    st.w = w; st.h = h; st.size = size; st.u = u;
    st.mode = mode;
    st.stick = stick;
    st.buttons = std::move(b);
}

bool OnButton(const Button& k, float x, float y, float more) {
    const float dx = std::fabs(x - k.x), dy = std::fabs(y - k.y);
    if (k.shape == Pill) return dx <= k.hw + more * st.u && dy <= k.hh + more * st.u;
    const float r = k.hw + more * st.u * .5f;
    return dx * dx + dy * dy <= r * r;
}
// what a finger landing at (x, y) holds: a button (a little larger than drawn), the touch screen (its place there: tx, ty),
// the stick, or on the title anything
int Hit(float x, float y, int* tx, int* ty) {
    for (const Button& k : st.buttons) if (OnButton(k, x, y, 1.6f)) return k.id;
    if (st.mode != ALBW_TOUCH_3DS && albw_panel_touch(x, y, st.w, st.h, tx, ty)) return Stylus;
    if (HasStick() && InStickZone(x, y)) return Stick;
    if (st.mode == ALBW_TOUCH_PLAY) {   // (the game's action prompt, in its corner whatever the controls' size)
        const float s = std::min(st.w, st.h) / 100.f;
        if (std::hypot(x - (st.w - 12.5f * s), y - (st.h - 13.f * s)) <= 11.f * s) return A;
    }
    return st.mode == ALBW_TOUCH_TAP ? Tap : None;
}
void StickMove(float x, float y) {
    const float rad = StickRadius();
    float dx = (x - st.stick_x) / rad, dy = (y - st.stick_y) / rad;
    const float len = std::hypot(dx, dy);
    if (len > 1.f) {   // the base follows a finger that goes past its rim
        st.stick_x += dx / len * (len - 1.f) * rad;
        st.stick_y += dy / len * (len - 1.f) * rad;
        dx /= len; dy /= len;
    }
    st.knob_x = dx; st.knob_y = dy;
}
bool Log() {
    static const bool log = std::getenv("PWR_INPUT_TRACE") != nullptr || std::getenv("PWR_TEST_TOUCHES") != nullptr;
    return log;
}

// PWR_TEST_TOUCHES: its fingers into SDL's queue (read with the next frame's events); the first one also as the mouse SDL
// makes of it, whose events come before the finger's
void TestTouches(float w, float h) {
    static const char* next = std::getenv("PWR_TEST_TOUCHES");
    static std::vector<long> down;
    static const double t0 = static_cast<double>(SDL_GetPerformanceCounter()) / static_cast<double>(SDL_GetPerformanceFrequency());
    if (!next) return;
    const double t = albw_test_clock(t0);
    while (next && *next && t >= 0) {
        char* end;
        const double at = std::strtod(next, &end);
        if (end == next || *end != ':' || at > t) break;
        const long id = std::strtol(end + 1, &end, 10);
        if (*end != ':') { next = nullptr; break; }
        const char* p = end + 1;
        const auto held = std::find(down.begin(), down.end(), id);
        SDL_Event ev{};
        ev.tfinger.touchId = 1;
        ev.tfinger.fingerId = id;
        ev.tfinger.pressure = 1.f;
        static float x[16], y[16];
        const std::size_t n = static_cast<std::size_t>(id) & 15;
        if (!std::strncmp(p, "up", 2)) {
            ev.type = SDL_FINGERUP;
            if (held != down.end()) down.erase(held);
            p += 2;
        } else {
            ev.type = held != down.end() ? SDL_FINGERMOTION : SDL_FINGERDOWN;
            x[n] = std::strtof(p, &end);
            y[n] = *end == ',' ? std::strtof(end + 1, &end) : 0.f;
            p = end;
            if (held == down.end()) down.push_back(id);
        }
        ev.tfinger.x = x[n];
        ev.tfinger.y = y[n];
        std::fprintf(stderr, "[input] test touch: finger %ld %s at %.2f s\n", id,
                     ev.type == SDL_FINGERUP ? "up" : ev.type == SDL_FINGERDOWN ? "down" : "moved", t);
        if (id == 1) {
            SDL_Event m{};
            const int mx = static_cast<int>(x[n] * w), my = static_cast<int>(y[n] * h);
            if (ev.type != SDL_FINGERUP) {
                m.type = SDL_MOUSEMOTION; m.motion.which = SDL_TOUCH_MOUSEID;
                m.motion.x = mx; m.motion.y = my;
                m.motion.state = ev.type == SDL_FINGERMOTION ? SDL_BUTTON_LMASK : 0;
                SDL_PushEvent(&m);
            }
            if (ev.type != SDL_FINGERMOTION) {
                m = SDL_Event{};
                m.type = ev.type == SDL_FINGERDOWN ? SDL_MOUSEBUTTONDOWN : SDL_MOUSEBUTTONUP;
                m.button.which = SDL_TOUCH_MOUSEID; m.button.button = SDL_BUTTON_LEFT;
                m.button.state = ev.type == SDL_FINGERDOWN ? SDL_PRESSED : SDL_RELEASED; m.button.clicks = 1;
                m.button.x = mx; m.button.y = my;
                SDL_PushEvent(&m);
            }
        }
        SDL_PushEvent(&ev);
        next = *p == ',' ? p + 1 : nullptr;
    }
}
// a key the player uses to play (a phone's volume keys and its Back are none)
bool PlayKey(int sym) {
    switch (sym) {
    case SDLK_UP: case SDLK_DOWN: case SDLK_LEFT: case SDLK_RIGHT: case SDLK_RETURN: case SDLK_KP_ENTER: return true;
    default: return input_key_control(sym) >= 0;
    }
}
}  // namespace

extern "C" int albw_touchpad_here(void) { return Here() ? 1 : 0; }   // (overlay.cpp: the CONTROLS tab's rows)

// Each SDL event (video.c, before the settings see it; msx, msy: window to drawable): 1 when the touch controls took it
extern "C" int albw_touchpad_event(const SDL_Event* e, float msx, float msy) {
    if (!Here()) return 0;
    bool menu = false;
    {
        std::scoped_lock g{st.lock};
        if (!Enabled()) { ReleaseAll(); st.mouse_dropped = false; return 0; }
        int tx = 0, ty = 0;
        switch (e->type) {
        case SDL_CONTROLLERAXISMOTION: if (std::abs(static_cast<int>(e->caxis.value)) < 16000) return 0; [[fallthrough]];
        case SDL_CONTROLLERBUTTONDOWN: st.by_pad = true; ReleaseAll(); return 0;
        case SDL_KEYDOWN: if (PlayKey(e->key.keysym.sym)) { st.by_pad = true; ReleaseAll(); } return 0;
        case SDL_FINGERDOWN: {
            st.by_pad = false;
            albw_input_device(2, 0);   // (the button symbols: the game's own, as drawn here)
            if (!Playing() || FindFinger(e->tfinger.fingerId) >= 0 || st.fingers.size() >= 10) return 0;
            const float x = e->tfinger.x * st.w, y = e->tfinger.y * st.h;
            const int owner = Hit(x, y, &tx, &ty);
            if (owner == None) return 0;
            if ((owner == Stick || owner == Stylus) && Held(owner)) return 1;   // (one finger has it)
            if (owner == Stick) {   // the base where the finger lands, kept on the screen
                const float rad = StickRadius();
                st.stick_x = std::clamp(x, rad, st.w - rad);
                st.stick_y = std::clamp(y, rad, st.h - rad);
                StickMove(x, y);
            }
            if (owner == Stylus) { input_touch(1, tx, ty); st.stylus_ms = SDL_GetTicks(); st.stylus_until = 0; }
            st.fingers.push_back({e->tfinger.fingerId, owner});
            Press(ControlOf(owner));
            return 1;
        }
        case SDL_FINGERMOTION: {
            const int i = FindFinger(e->tfinger.fingerId);
            if (i < 0) return 0;
            const float x = e->tfinger.x * st.w, y = e->tfinger.y * st.h;
            int& owner = st.fingers[static_cast<std::size_t>(i)].owner;
            if (owner == Stick) StickMove(x, y);
            else if (owner == Stylus) { if (albw_panel_touch(x, y, st.w, st.h, &tx, &ty)) input_touch(1, tx, ty); }   // (off its edge: where it left)
            else if (owner == A || owner == B || owner == X || owner == Y) {
                for (const Button& k : st.buttons) {
                    if (k.id > Y || k.id == owner || !OnButton(k, x, y, 0.f)) continue;
                    LetGo(ControlOf(owner));
                    owner = k.id;
                    Press(k.control);
                    break;
                }
            }
            return 1;
        }
        case SDL_FINGERUP: {
            const int i = FindFinger(e->tfinger.fingerId);
            if (i < 0) return 0;
            if (st.fingers[static_cast<std::size_t>(i)].owner == Menu) {
                const Button* b = Find(Menu);
                menu = b && Playing() && OnButton(*b, e->tfinger.x * st.w, e->tfinger.y * st.h, 4.f);
            }
            Release(i);
            break;
        }
        case SDL_MOUSEBUTTONDOWN:   // (before its finger's own event)
            if (e->button.which != SDL_TOUCH_MOUSEID) return 0;
            st.mouse_dropped = Playing() && Hit(static_cast<float>(e->button.x) * msx, static_cast<float>(e->button.y) * msy, &tx, &ty) != None;
            return st.mouse_dropped;
        case SDL_MOUSEMOTION:
            return e->motion.which == SDL_TOUCH_MOUSEID && st.mouse_dropped;
        case SDL_MOUSEBUTTONUP: {
            if (e->button.which != SDL_TOUCH_MOUSEID) return 0;
            const bool dropped = st.mouse_dropped;
            st.mouse_dropped = false;
            return dropped;
        }
        default:
            return 0;
        }
    }
    if (menu) {   // (not under the lock: it asks for the bindings and the device)
        std::fprintf(stderr, "native: settings (the touch controls' Menu)\n");
        albw_overlay_toggle();
    }
    return 1;
}

// Each frame (video.c, the main thread): the drawable's size, then what the fingers hold to input.c
extern "C" void albw_touchpad_frame(float w, float h) {
    if (!Here()) return;
    TestTouches(w, h);
    const int mode = albw_touchpad_mode();   // (screen.cpp: what the game shows)
    static bool started = false;
    if (!started && Enabled() && !albw_input_pad_active()) albw_input_device(2, 0);   // (nothing used yet)
    started = true;
    std::scoped_lock g{st.lock};
    Layout(w, h, mode);
    if (st.stylus_until && static_cast<int>(st.stylus_until - SDL_GetTicks()) <= 0) { st.stylus_until = 0; input_touch(0, -1, -1); }
    unsigned held = 0;
    int sx = 0, sy = 0;
    bool stick = false;
    const unsigned now = SDL_GetTicks();
    if (Active()) {
        for (const Finger& f : st.fingers) if (const int c = ControlOf(f.owner); c >= 0) held |= 1u << c;
        for (int c = 0; c < C_COUNT; c++) if (static_cast<int>(st.until_ms[c] - now) > 0) held |= 1u << c;   // (a short tap)
        stick = Held(Stick);
        const float len = std::hypot(st.knob_x, st.knob_y), dead = .1f;
        if (stick && len > dead) {   // a small dead zone, then the circle pad from its edge to its rim (y up)
            const float k = (len - dead) / (1.f - dead) / len;
            sx = static_cast<int>(std::lround(st.knob_x * k * 32767.f));
            sy = static_cast<int>(std::lround(-st.knob_y * k * 32767.f));
        }
    } else if (!st.fingers.empty()) {
        ReleaseAll();
    }
    static unsigned told_held = 0;
    static int told_stick = 0, told_mode = -1, told_shown = -1;
    if (const int shown = Active(); shown != told_shown && !albw_overlay_launcher_mode()) {
        if (told_shown >= 0 || shown) std::fprintf(stderr, "[input] touch controls %s\n", shown ? "shown" : st.by_pad ? "put away (a controller or a key is used)" : "put away");
        told_shown = shown;
    }
    if (Log() && (held != told_held || stick != told_stick || mode != told_mode)) {
        std::fprintf(stderr, "[input] touch controls: mode %d, controls %05x, stick %s (%d, %d)\n", mode, held, stick ? "held" : "free", sx, sy);
        told_held = held; told_stick = stick; told_mode = mode;
    }
    input_touchpad(held, sx, sy, stick);
}

// Drawn each frame under the port's menus (src/albw/overlay.cpp), in the game's wood and gold: a held one lit
extern "C" void albw_touchpad_draw(void* draw_list, void* font_used) {
    if (!Here()) return;
    std::scoped_lock g{st.lock};
    if (!Active()) return;
    auto* draw = static_cast<ImDrawList*>(draw_list);
    auto* font = static_cast<ImFont*>(font_used);
    const float opacity = std::clamp(P::touch_opacity.load(std::memory_order_relaxed), .15f, 1.f), u = st.u, line = std::max(1.5f, u * .45f);
    const auto tone = [&](int r, int gr, int b, float a) { return IM_COL32(r, gr, b, static_cast<int>(255.f * std::clamp(a, 0.f, 1.f))); };
    const ImU32 fill = tone(44, 23, 10, opacity * .82f), fill_lit = tone(214, 160, 62, std::max(opacity, .6f));
    const ImU32 rim = tone(232, 190, 116, opacity * 1.2f), rim_lit = tone(255, 240, 200, 1.f);
    const ImU32 ink = tone(255, 244, 220, std::min(1.f, opacity * 1.3f)), ink_lit = tone(48, 22, 8, 1.f);
    for (const Button& k : st.buttons) {
        const bool lit = Held(k.id);
        const ImVec2 a{k.x - k.hw, k.y - k.hh}, z{k.x + k.hw, k.y + k.hh};
        if (k.shape == Pill) {
            draw->AddRectFilled(a, z, lit ? fill_lit : fill, k.hh);
            draw->AddRect(a, z, lit ? rim_lit : rim, k.hh, 0, line);
        } else {
            draw->AddCircleFilled({k.x, k.y}, k.hw, lit ? fill_lit : fill, 48);
            draw->AddCircle({k.x, k.y}, k.hw, lit ? rim_lit : rim, 48, line);
        }
        float size = k.shape == Round ? k.hh * 1.25f : std::min(k.hh * 1.3f, 5.6f * u);
        ImVec2 t = font->CalcTextSizeA(size, FLT_MAX, 0.f, k.label);
        if (const float fit = k.hw * 1.6f / t.x; fit < 1.f) { size *= fit; t.x *= fit; t.y *= fit; }   // (a wider font)
        draw->AddText(font, size, {k.x - t.x * .5f, k.y - t.y * .5f}, lit ? ink_lit : ink, k.label);
    }
    if (HasStick() && (st.mode != ALBW_TOUCH_TALK || Held(Stick))) {   // its base where its finger landed (else at rest), the knob over it
        const bool lit = Held(Stick);
        float x = st.stick_x, y = st.stick_y;
        if (!lit) StickRest(&x, &y);
        const float rad = StickRadius();
        draw->AddCircleFilled({x, y}, rad, tone(44, 23, 10, opacity * (lit ? .6f : .45f)), 64);
        draw->AddCircle({x, y}, rad, lit ? rim_lit : rim, 64, line);
        const ImVec2 knob{x + st.knob_x * rad, y + st.knob_y * rad};
        draw->AddCircleFilled(knob, 6.4f * u, lit ? fill_lit : tone(232, 190, 116, opacity * .95f), 48);
        draw->AddCircle(knob, 6.4f * u, tone(48, 22, 8, opacity), 48, line);
    }
}
