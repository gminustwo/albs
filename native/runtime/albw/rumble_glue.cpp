// aLinkBetweenScreens: the controller's rumble. The 3DS has no rumble motor; the cues and what starts them are albw-native's
// (native/third_party/albw-native: rumble.c mixes the cues and drives the pad, rumble_hooks.c starts them from the game's
// state each frame: Link's hearts and the action he is in, the camera's shakes). Its addresses are the USA release's,
// this port's (PlayerData at 0x0070FB60, checked against the game: Link's hearts and actions read right at Lorule Castle,
// 2026-12-09). Here: the level (the CONTROLS tab, settings.ini [native_controls] rumble 0-3, high by default as there),
// the low-hearts heartbeat (off by default), and the frame's tick, paused while the settings show or the window is not
// in front. Sound-effect cues (explosions, a boss's last hit) wait for a way to read the effects' names.
#include <SDL.h>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
extern "C" {
#include "../third_party/albw-native/rumble.h"
#include "../third_party/albw-native/rumble_hooks.h"
int albw_overlay_visible(void);   // overlay_host.cpp
unsigned albw_state_loads(void);  // state.c: the save states loaded so far
}

namespace {
std::atomic<int> level{RUMBLE_HIGH};
std::atomic<int> heartbeat{0};
bool inited = false;
void Init() {
    if (inited) return;
    inited = true;
    rumble_init();
    rumble_set_level(level.load());
    rumble_hooks_set_low_hp(heartbeat.load());
}
}  // namespace

extern "C" int albw_rumble_level(void) { return level.load(); }
extern "C" void albw_set_rumble_level(int l) {
    l = l < RUMBLE_OFF ? RUMBLE_OFF : l > RUMBLE_HIGH ? RUMBLE_HIGH : l;
    level = l;
    if (inited) rumble_set_level(l);
}
extern "C" int albw_rumble_heartbeat(void) { return heartbeat.load(); }
extern "C" void albw_set_rumble_heartbeat(int on) {
    heartbeat = on != 0;
    if (inited) rumble_hooks_set_low_hp(on != 0);
}

// video.c: the pad in use (NULL: none)
extern "C" void albw_rumble_pad(SDL_GameController* pad) {
    Init();
    rumble_set_gamepad(pad);
}

// main.c, each frame on the main thread
extern "C" void albw_rumble_frame(void) {
    Init();
    using clock = std::chrono::steady_clock;
    static clock::time_point last;
    const clock::time_point now = clock::now();
    float dt = last.time_since_epoch().count() ? std::chrono::duration<float, std::milli>(now - last).count() : 16.6667f;
    last = now;
    static unsigned loads = albw_state_loads();
    if (loads != albw_state_loads()) {   // a state loaded: its hearts are no damage, nothing playing goes on
        loads = albw_state_loads();
        rumble_hard_stop(true);
        rumble_hooks_reset();
    }
    static bool paused = false;
    static const bool trace = std::getenv("ALBW_RUMBLE_TRACE") != nullptr;   // (a test: the cues logged, a pad or not, in front or not)
    const bool pause = !trace && (albw_overlay_visible() || SDL_GetKeyboardFocus() == nullptr);   // the settings, or another window in front
    if (pause != paused) {
        paused = pause;
        rumble_set_paused(pause);
        if (!pause) dt = 16.6667f;
    }
    if (!rumble_is_active_target() && !trace) {
        rumble_hooks_reset();
        rumble_tick(dt);
        return;
    }
    rumble_hooks_tick(dt);
    rumble_tick(dt);
}
