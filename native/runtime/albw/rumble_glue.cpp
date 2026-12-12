// Controller rumble by @AbstractMonkey (albw-native, PR #49: https://github.com/spacestate1/albw-native/pull/49).
// aLinkBetweenScreens: the controller's rumble. The 3DS has no rumble motor; the cues and what starts them are albw-native's
// (native/third_party/albw-native: rumble.c mixes the cues and drives the pad, rumble_hooks.c starts them from the game's
// state each frame: Link's hearts and the action he is in, the camera's shakes). Its addresses are the USA release's,
// this port's (PlayerData at 0x0070FB60, checked against the game: Link's hearts and actions read right at Lorule Castle,
// 2026-12-09). Here: the level (the CONTROLS tab, settings.ini [native_controls] rumble 0-3, high by default as there),
// the low-hearts heartbeat (off by default), and the frame's tick, paused while the settings show or the window is not
// in front. Its sound-effect cues too (explosions, a boss's last hit, sword clanks, enemies hit): the game's start of a
// sound (SoundArchivePlayer::detail_SetupSoundImpl, 0x40A7EC) hooked, and its sound's name asked of the game's own sound
// archive (GetItemLabel 0x56CAD4; streams, GetSoundType 0x56CB18 = 2, left out), as albw-native's rumble_sfx.c does;
// the names queued (sounds start on more than one of the game's threads) and matched on the main thread.
#include <SDL.h>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <mutex>
#include <string>
#include "cpu.h"
#include "release.h"
extern "C" {
#include "../third_party/albw-native/rumble.h"
#include "../third_party/albw-native/rumble_hooks.h"
int albw_overlay_visible(void);   // overlay_host.cpp
unsigned albw_state_loads(void);  // state.c: the save states loaded so far
uint32_t k_region_state(uint32_t addr);   // kernel.c
}

namespace {
constexpr GameAddr kSetupSound{0x0040A7ECu}, kItemLabel{0x0056CAD4u}, kSoundType{0x0056CB18u};   // (the running release's: release.h)
std::mutex sfx_lock;
std::deque<std::string> sfx;   // (sfx_lock) names started, for the main thread
std::atomic<bool> sfx_on{false};

// the game's function at pc with two arguments, from a hook (its own copy of the CPU, the stack below the caller's)
uint32_t GuestCall(const CPU& at, uint32_t pc, uint32_t a0, uint32_t a1) {
    CPU k = at;
    k.r[0] = a0;
    k.r[1] = a1;
    k.r[13] = (at.r[13] - 0x100u) & ~7u;
    k.r[14] = EXIT_MAGIC;
    k.r[15] = pc;
    k.thumb = 0;
    rt_run(&k);
    return k.r[0];
}
void SoundHook(CPU* c) {
    if (!sfx_on.load(std::memory_order_relaxed)) return;
    const uint32_t player = c->r[0], id = c->r[2];
    if (player < 0x00100000u || !k_region_state(player + 4)) return;
    const uint32_t archive = rd32(player + 4);
    if (archive < 0x00100000u || !k_region_state(archive)) return;
    if (GuestCall(*c, kSoundType, archive, id) == 2u) return;   // (a stream: the music)
    const uint32_t label = GuestCall(*c, kItemLabel, archive, id);
    if (label < 0x00100000u || !k_region_state(label)) return;
    char name[64];
    std::size_t n = 0;
    for (; n < sizeof name - 1 && k_region_state(label + n) && g_mem[label + n]; n++) name[n] = static_cast<char>(g_mem[label + n]);
    name[n] = 0;
    if (!n) return;
    std::lock_guard<std::mutex> g(sfx_lock);
    if (sfx.size() < 64) sfx.emplace_back(name);
}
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
        sfx_on = false;
        { std::lock_guard<std::mutex> g(sfx_lock); sfx.clear(); }
        rumble_hooks_reset();
        rumble_tick(dt);
        return;
    }
    sfx_on = true;
    {   // the sounds started since the last frame, to albw-native's matcher
        std::deque<std::string> got;
        { std::lock_guard<std::mutex> g(sfx_lock); got.swap(sfx); }
        for (const auto& s : got) rumble_hooks_sfx_name(s.c_str());
    }
    rumble_hooks_tick(dt);
    rumble_tick(dt);
}

// screen.cpp (at the start): the sound hook, where the game's code is as albw-native knows it
extern "C" void albw_rumble_install(void) {
    if (!kSetupSound || !kItemLabel || !kSoundType || !rt_has_code(kSetupSound) || !rt_has_code(kItemLabel) || !rt_has_code(kSoundType)) {
        std::fprintf(stderr, "albw: rumble: the game's sound functions are not where albw-native has them: no sound-effect cues\n");
        return;
    }
    if (rt_add_call_hook(kSetupSound, SoundHook))
        std::fprintf(stderr, "albw: rumble: sound-effect cues from the game's sounds (0x%06X)\n", static_cast<uint32_t>(kSetupSound));
}
