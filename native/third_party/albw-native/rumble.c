/* Controller rumble by @AbstractMonkey (albw-native, PR #49: https://github.com/spacestate1/albw-native/pull/49). */
/* From albw-native (https://github.com/spacestate1/albw-native, MIT: see LICENSE beside this file, the commit in
   UPSTREAM), adapted for aLinkBetweenScreens: SDL2 game controllers, the game's memory through g_mem. */
/* Controller rumble mixer (see rumble.h). Compiled into platform.c's translation unit (like
 * layout.c and input.c) or on its own; every file-scope name is prefixed rmb_ so it cannot clash
 * with the other files of that unit. */
#include "rumble.h"
#include <SDL.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#define RMB_DUCK_LEVEL 0.3f          /* lower buses while a tier >= 2 transient plays */
#define RMB_DUCK_RELEASE_MS 120.0f
#define RMB_RESUME_FADE_MS 150.0f    /* loops fading back in after a pause */
#define RMB_DT_CLAMP_MS 50.0f
#define RMB_HITCH_MS 250.0f
#define RMB_KICK_LO_MS 30.0f
#define RMB_KICK_HI_MS 16.0f
#define RMB_KICK_MAX_TARGET 0.6f
#define RMB_SEND_USB_MS 16.0
#define RMB_SEND_BT_MS 30.0
#define RMB_ONSET_MIN_MS 8.0
#define RMB_KEEPALIVE_MS 100.0
#define RMB_SDL_DURATION_MS 200u
#define RMB_QUANT (65535 / 64)       /* a motor must move by more than 1/64 for a steady update */
#define RMB_MIN_GAIN 0.02f

typedef struct {
    RumblePreset p;                  /* copied: callers may pass a temporary */
    float t_ms, gain, level;         /* elapsed real time, play gain, last evaluated level */
    double start_ms;
    uint32_t handle;
    uint8_t active, suspended;
} rmb_Voice;

static struct {
    struct _SDL_GameController *pad;
    int has_rumble, wireless;
    double min_send_ms;
    rmb_Voice v[RUMBLE_MAX_VOICES];
    double cat_last[RUMBLE_MAX_CATS];
    uint8_t cat_used[RUMBLE_MAX_CATS];
    double now_ms, last_send_ms;
    float duck, resume_fade;
    float master, sustain;
    int master_locked;
    float floor_lo, floor_hi, gamma;
    float kick_lo_ms, kick_hi_ms;
    float mix_lo, mix_hi;
    uint16_t sent_lo, sent_hi;
    int paused, inited, stop_pending;
    uint32_t next_handle, sends;
} rmb = {
    .min_send_ms = RMB_SEND_USB_MS, .duck = 1.0f, .resume_fade = 1.0f, .master = 1.0f, .sustain = 0.6f,
    .floor_lo = 0.18f, .floor_hi = 0.12f, .gamma = 1.15f, .last_send_ms = -1e9,
};

/* ------------------------------------------------------------------ presets (RUMBLE_RESEARCH 4.1) */
/* damage cues retuned ~2x stronger by feel (higher amplitudes, longer decays): light 0.20/0.70 90 ms
 * -> 0.45/0.95 150 ms, heavy 0.75/0.90 260/50 -> 1.0/1.0 400/90, element 0.15/0.45 70 -> 0.35/0.80
 * 120, guard 0.10/0.85 110 -> 0.25/1.0 160, death 1.0/0.40 800/150 -> 1.0/0.70 1000/250 (still the
 * longest and strongest: light < heavy < death) */
enum { RMB_CAT_NONE, RMB_CAT_HIT_LIGHT, RMB_CAT_HIT_HEAVY, RMB_CAT_ELEMENT, RMB_CAT_GUARD, RMB_CAT_DEATH,
       RMB_CAT_QUAKE, RMB_CAT_TREMOR, RMB_CAT_EXPLOSION, RMB_CAT_BOSS_FINAL_HIT, RMB_CAT_IMPACT_HEAVY,
       RMB_CAT_SPIN_ATTACK, RMB_CAT_CHARGE_READY, RMB_CAT_CLANK, RMB_CAT_HIT_CONFIRM, RMB_CAT_CHEST_OPEN,
       RMB_CAT_HEAVY_DOOR, RMB_CAT_MERGE_TICK, RMB_CAT_PORTAL_SWELL, RMB_CAT_SHOT_KICK, RMB_CAT_LOW_HP };
static const RumblePreset rmb_presets[RUMBLE_CUE_COUNT] = {
    [RUMBLE_CUE_HIT_LIGHT] = {.low = 0.45f, .high = 0.95f, .dur_lo_ms = 150, .dur_hi_ms = 150,
                              .env_lo = RUMBLE_ENV_EXP_DECAY, .env_hi = RUMBLE_ENV_EXP_DECAY,
                              .bus = RUMBLE_BUS_TRANSIENT, .tier = RUMBLE_TIER_CRITICAL,
                              .cat = RMB_CAT_HIT_LIGHT, .cooldown_ms = 80},
    [RUMBLE_CUE_HIT_HEAVY] = {.low = 1.00f, .high = 1.00f, .dur_lo_ms = 400, .dur_hi_ms = 90,
                              .env_lo = RUMBLE_ENV_EXP_DECAY, .env_hi = RUMBLE_ENV_SQUARE,
                              .bus = RUMBLE_BUS_TRANSIENT, .tier = RUMBLE_TIER_CRITICAL,
                              .cat = RMB_CAT_HIT_HEAVY, .cooldown_ms = 120},
    [RUMBLE_CUE_HIT_ELEMENT] = {.low = 0.35f, .high = 0.80f, .dur_lo_ms = 120, .dur_hi_ms = 120,
                                .env_lo = RUMBLE_ENV_SQUARE, .env_hi = RUMBLE_ENV_SQUARE,
                                .bus = RUMBLE_BUS_TRANSIENT, .tier = RUMBLE_TIER_NORMAL,
                                .cat = RMB_CAT_ELEMENT, .cooldown_ms = 500},
    [RUMBLE_CUE_GUARD] = {.low = 0.25f, .high = 1.00f, .dur_lo_ms = 160, .dur_hi_ms = 160,
                          .env_lo = RUMBLE_ENV_SQUARE, .env_hi = RUMBLE_ENV_PULSES,
                          .bus = RUMBLE_BUS_TRANSIENT, .tier = RUMBLE_TIER_NORMAL,
                          .cat = RMB_CAT_GUARD, .cooldown_ms = 100, .pulse_period_ms = 80},
    [RUMBLE_CUE_DEATH] = {.low = 1.00f, .high = 0.70f, .dur_lo_ms = 1000, .dur_hi_ms = 250,
                          .env_lo = RUMBLE_ENV_EXP_DECAY, .env_hi = RUMBLE_ENV_SQUARE,
                          .bus = RUMBLE_BUS_TRANSIENT, .tier = RUMBLE_TIER_CRITICAL,
                          .cat = RMB_CAT_DEATH, .cooldown_ms = 1000},
    [RUMBLE_CUE_QUAKE_IMPULSE] = {.low = 0.90f, .high = 0.50f, .dur_lo_ms = 350, .dur_hi_ms = 120,
                                  .env_lo = RUMBLE_ENV_EXP_DECAY, .env_hi = RUMBLE_ENV_EXP_DECAY,
                                  .bus = RUMBLE_BUS_TRANSIENT, .tier = RUMBLE_TIER_NORMAL,
                                  .cat = RMB_CAT_QUAKE, .cooldown_ms = 150},
    [RUMBLE_CUE_QUAKE_TREMOR] = {.low = 0.45f, .high = 0.10f, .dur_lo_ms = 1, .dur_hi_ms = 1,
                                 .env_lo = RUMBLE_ENV_SQUARE, .env_hi = RUMBLE_ENV_PULSES,
                                 .bus = RUMBLE_BUS_SUSTAIN, .tier = RUMBLE_TIER_SUSTAIN,
                                 .cat = RMB_CAT_TREMOR, .loop = 1, .pulse_period_ms = 140},
    [RUMBLE_CUE_EXPLOSION] = {.low = 1.00f, .high = 0.75f, .dur_lo_ms = 320, .dur_hi_ms = 140,
                              .env_lo = RUMBLE_ENV_EXP_DECAY, .env_hi = RUMBLE_ENV_EXP_DECAY,
                              .bus = RUMBLE_BUS_TRANSIENT, .tier = RUMBLE_TIER_NORMAL,
                              .cat = RMB_CAT_EXPLOSION, .cooldown_ms = 140},
    [RUMBLE_CUE_BOSS_FINAL_HIT] = {.low = 1.00f, .high = 1.00f, .dur_lo_ms = 520, .dur_hi_ms = 220,
                                   .env_lo = RUMBLE_ENV_EXP_DECAY, .env_hi = RUMBLE_ENV_EXP_DECAY,
                                   .bus = RUMBLE_BUS_TRANSIENT, .tier = RUMBLE_TIER_CRITICAL,
                                   .cat = RMB_CAT_BOSS_FINAL_HIT, .cooldown_ms = 300},
    [RUMBLE_CUE_IMPACT_HEAVY] = {.low = 0.85f, .high = 0.45f, .dur_lo_ms = 220, .dur_hi_ms = 90,
                                 .env_lo = RUMBLE_ENV_EXP_DECAY, .env_hi = RUMBLE_ENV_EXP_DECAY,
                                 .bus = RUMBLE_BUS_TRANSIENT, .tier = RUMBLE_TIER_NORMAL,
                                 .cat = RMB_CAT_IMPACT_HEAVY, .cooldown_ms = 120},
    [RUMBLE_CUE_SPIN_ATTACK] = {.low = 0.40f, .high = 0.85f, .dur_lo_ms = 180, .dur_hi_ms = 200,
                                .env_lo = RUMBLE_ENV_LINEAR_DECAY, .env_hi = RUMBLE_ENV_EXP_DECAY,
                                .bus = RUMBLE_BUS_TRANSIENT, .tier = RUMBLE_TIER_NORMAL,
                                .cat = RMB_CAT_SPIN_ATTACK, .cooldown_ms = 180},
    [RUMBLE_CUE_CHARGE_READY] = {.low = 0.00f, .high = 0.65f, .dur_lo_ms = 0, .dur_hi_ms = 55,
                                 .env_lo = RUMBLE_ENV_SQUARE, .env_hi = RUMBLE_ENV_SQUARE,
                                 .bus = RUMBLE_BUS_TRANSIENT, .tier = RUMBLE_TIER_SUSTAIN,
                                 .cat = RMB_CAT_CHARGE_READY, .cooldown_ms = 150},
    [RUMBLE_CUE_CLANK] = {.low = 0.15f, .high = 0.90f, .dur_lo_ms = 45, .dur_hi_ms = 65,
                          .env_lo = RUMBLE_ENV_SQUARE, .env_hi = RUMBLE_ENV_EXP_DECAY,
                          .bus = RUMBLE_BUS_TRANSIENT, .tier = RUMBLE_TIER_NORMAL,
                          .cat = RMB_CAT_CLANK, .cooldown_ms = 80},
    [RUMBLE_CUE_HIT_CONFIRM] = {.low = 0.20f, .high = 0.55f, .dur_lo_ms = 55, .dur_hi_ms = 65,
                                .env_lo = RUMBLE_ENV_EXP_DECAY, .env_hi = RUMBLE_ENV_EXP_DECAY,
                                .bus = RUMBLE_BUS_TRANSIENT, .tier = RUMBLE_TIER_SUSTAIN,
                                .cat = RMB_CAT_HIT_CONFIRM, .cooldown_ms = 80},
    [RUMBLE_CUE_CHEST_OPEN] = {.low = 0.45f, .high = 0.65f, .dur_lo_ms = 240, .dur_hi_ms = 180,
                               .env_lo = RUMBLE_ENV_RAMP_UP, .env_hi = RUMBLE_ENV_EXP_DECAY,
                               .bus = RUMBLE_BUS_TRANSIENT, .tier = RUMBLE_TIER_SUSTAIN,
                               .cat = RMB_CAT_CHEST_OPEN, .cooldown_ms = 300},
    [RUMBLE_CUE_HEAVY_DOOR] = {.low = 0.65f, .high = 0.25f, .dur_lo_ms = 320, .dur_hi_ms = 140,
                               .env_lo = RUMBLE_ENV_LINEAR_DECAY, .env_hi = RUMBLE_ENV_EXP_DECAY,
                               .bus = RUMBLE_BUS_TRANSIENT, .tier = RUMBLE_TIER_SUSTAIN,
                               .cat = RMB_CAT_HEAVY_DOOR, .cooldown_ms = 250},
    [RUMBLE_CUE_MERGE_TICK] = {.low = 0.25f, .high = 0.60f, .dur_lo_ms = 75, .dur_hi_ms = 90,
                               .env_lo = RUMBLE_ENV_EXP_DECAY, .env_hi = RUMBLE_ENV_EXP_DECAY,
                               .bus = RUMBLE_BUS_TRANSIENT, .tier = RUMBLE_TIER_SUSTAIN,
                               .cat = RMB_CAT_MERGE_TICK, .cooldown_ms = 120},
    [RUMBLE_CUE_PORTAL_SWELL] = {.low = 0.55f, .high = 0.50f, .dur_lo_ms = 380, .dur_hi_ms = 340,
                                 .env_lo = RUMBLE_ENV_RAMP_UP, .env_hi = RUMBLE_ENV_RAMP_UP,
                                 .bus = RUMBLE_BUS_TRANSIENT, .tier = RUMBLE_TIER_SUSTAIN,
                                 .cat = RMB_CAT_PORTAL_SWELL, .cooldown_ms = 400},
    [RUMBLE_CUE_SHOT_KICK] = {.low = 0.15f, .high = 0.50f, .dur_lo_ms = 35, .dur_hi_ms = 45,
                              .env_lo = RUMBLE_ENV_SQUARE, .env_hi = RUMBLE_ENV_EXP_DECAY,
                              .bus = RUMBLE_BUS_TRANSIENT, .tier = RUMBLE_TIER_SUSTAIN,
                              .cat = RMB_CAT_SHOT_KICK, .cooldown_ms = 90},
    [RUMBLE_CUE_LOW_HP] = {.low = 0.25f, .high = 0.00f, .dur_lo_ms = 260, .dur_hi_ms = 0,
                           .env_lo = RUMBLE_ENV_PULSES, .env_hi = RUMBLE_ENV_SQUARE,
                           .bus = RUMBLE_BUS_AMBIENT, .tier = RUMBLE_TIER_AMBIENT,
                           .cat = RMB_CAT_LOW_HP, .cooldown_ms = 1300, .pulse_period_ms = 190},
};

const RumblePreset *rumble_preset(RumbleCue c) {
    return (unsigned)c < RUMBLE_CUE_COUNT ? &rmb_presets[c] : NULL;
}

/* ------------------------------------------------------------------ helpers */
static float rmb_clamp01(float x) { return !(x > 0.0f) ? 0.0f : x > 1.0f ? 1.0f : x; }   /* NaN -> 0 */
static float rmb_union(float a, float b) { return 1.0f - (1.0f - a) * (1.0f - b); }

static float rmb_env(uint8_t env, float t, float dur, int loop, float period) {
    float u = (!loop && dur > 0.0f) ? rmb_clamp01(t / dur) : 0.0f;
    switch (env) {
    case RUMBLE_ENV_SQUARE: return 1.0f;
    case RUMBLE_ENV_EXP_DECAY: return expf(-4.0f * u);
    case RUMBLE_ENV_LINEAR_DECAY: return 1.0f - u;
    case RUMBLE_ENV_RAMP_UP: return loop ? 1.0f : u;
    case RUMBLE_ENV_PULSES:
        if (!(period > 0.0f)) return 1.0f;
        return fmodf(t, period) < period * 0.35f ? 1.0f : 0.0f;
    default: return 0.0f;
    }
}

/* level of one motor of a voice at its current time (0 when that motor's part is over) */
static float rmb_motor(const rmb_Voice *v, int high) {
    const RumblePreset *p = &v->p;
    float amp = high ? p->high : p->low, dur = high ? p->dur_hi_ms : p->dur_lo_ms;
    if (amp <= 0.0f || dur <= 0.0f) return 0.0f;
    if (!p->loop && v->t_ms >= dur) return 0.0f;
    return amp * v->gain * rmb_env(high ? p->env_hi : p->env_lo, v->t_ms, dur, p->loop, p->pulse_period_ms);
}

static float rmb_voice_len(const RumblePreset *p) {
    return p->dur_lo_ms > p->dur_hi_ms ? p->dur_lo_ms : p->dur_hi_ms;
}

uint16_t rumble_motor_curve(float x, float floor_, float gamma) {
    x = rmb_clamp01(x);
    if (x <= 0.01f) return 0;                              /* off, never a stalling trickle */
    float u = floor_ + (1.0f - floor_) * powf(x, gamma);
    return (uint16_t)lrintf(65535.0f * rmb_clamp01(u));
}

static int rmb_absdiff(int a, int b) { return a > b ? a - b : b - a; }

/* the one place a report leaves for the controller, except the forced zeroes */
static void rmb_send(uint16_t lo, uint16_t hi) {
    if (!rmb.pad || !rmb.has_rumble) {     /* nothing to drive: keep the bookkeeping only */
        rmb.sent_lo = lo, rmb.sent_hi = hi;
        rmb.stop_pending = 0;
        return;
    }
    double since = rmb.now_ms - rmb.last_send_ms;
    int nonzero = lo || hi, was = rmb.sent_lo || rmb.sent_hi;
    int zeroing = !nonzero && (was || rmb.stop_pending);
    int onset = (!rmb.sent_lo && lo) || (!rmb.sent_hi && hi);
    double onset_min = rmb.wireless ? rmb.min_send_ms : RMB_ONSET_MIN_MS;
    int changed = rmb_absdiff(lo, rmb.sent_lo) > RMB_QUANT || rmb_absdiff(hi, rmb.sent_hi) > RMB_QUANT;
    int due = changed && since >= rmb.min_send_ms;
    int keepalive = nonzero && since >= RMB_KEEPALIVE_MS;
    if (!(zeroing || (onset && since >= onset_min) || due || keepalive)) return;
    bool ok = SDL_GameControllerRumble(rmb.pad, lo, hi, nonzero ? RMB_SDL_DURATION_MS : 0) == 0;
    rmb.sends++;
    if (ok) {
        rmb.sent_lo = lo, rmb.sent_hi = hi;
        rmb.stop_pending = 0;
        rmb.last_send_ms = rmb.now_ms;
    } else if (!nonzero) {
        rmb.sent_lo = rmb.sent_hi = 0;
        rmb.stop_pending = 1;
    }
}

static void rmb_force_zero(void) {
    int ok = 1;
    if (rmb.pad && rmb.has_rumble) {
        ok = SDL_GameControllerRumble(rmb.pad, 0, 0, 0) == 0 ? 1 : 0;
        rmb.sends++;
    }
    rmb.sent_lo = rmb.sent_hi = 0;
    rmb.stop_pending = !ok;
    if (ok) rmb.last_send_ms = rmb.now_ms;
}

int rumble_is_active_target(void) {
    return !rmb.paused && rmb.master > 0.0f && rmb.pad != NULL && rmb.has_rumble;
}

/* ------------------------------------------------------------------ settings */
float rumble_level_gain(int level) {
    static const float G[RUMBLE_LEVEL_COUNT] = {0.0f, 0.4f, 0.7f, 1.0f};
    return (unsigned)level < RUMBLE_LEVEL_COUNT ? G[level] : 1.0f;
}

int rumble_parse_level(const char *s, float *gain) {
    static const char *const N[RUMBLE_LEVEL_COUNT] = {"off", "low", "medium", "high"};
    if (!s) return -1;
    while (*s == ' ' || *s == '\t') s++;
    for (int i = 0; i < RUMBLE_LEVEL_COUNT; i++)
        if (!strcasecmp(s, N[i])) {
            if (gain) *gain = rumble_level_gain(i);
            return 0;
        }
    char *end;
    long v = strtol(s, &end, 10);
    if (end == s || *end || v < 0 || v > 100) return -1;
    if (gain) *gain = (float)v / 100.0f;
    return 0;
}

void rumble_set_level(int level) { rumble_set_master(rumble_level_gain(level)); }
void rumble_set_master(float g) {
    if (!rmb.master_locked) rmb.master = rmb_clamp01(g);
}
float rumble_get_master(void) { return rmb.master; }
int rumble_master_locked(void) { return rmb.master_locked; }
void rumble_set_sustain(float g) { rmb.sustain = rmb_clamp01(g); }
float rumble_get_sustain(void) { return rmb.sustain; }
void rumble_set_floors(float floor_lo, float floor_hi, float gamma) {
    rmb.floor_lo = rmb_clamp01(floor_lo);
    rmb.floor_hi = rmb_clamp01(floor_hi);
    rmb.gamma = gamma > 0.1f && gamma < 4.0f ? gamma : 1.15f;
}

/* ------------------------------------------------------------------ lifecycle */
static void rmb_atexit(void) {
    /* plat_shutdown closes the pads (input_shutdown -> rumble_set_gamepad(NULL)) before SDL_Quit,
     * so a pad still set here belongs to a live SDL */
    if (rmb.pad && rmb.has_rumble && SDL_WasInit(SDL_INIT_GAMECONTROLLER)) SDL_GameControllerRumble(rmb.pad, 0, 0, 0);
    rmb.pad = NULL;
}

void rumble_init(void) {
    if (rmb.inited) return;
    rmb.inited = 1;
    const char *e = getenv("ALBW_RUMBLE");
    float g;
    if (e && *e) {
        if (!rumble_parse_level(e, &g)) {
            rmb.master = g;
            rmb.master_locked = 1;
            fprintf(stderr, "rumble: ALBW_RUMBLE=%s: master %.0f%%\n", e, g * 100.0f);
        } else {
            fprintf(stderr, "rumble: ALBW_RUMBLE=%s not understood (off|low|medium|high|0..100)\n", e);
        }
    }
    atexit(rmb_atexit);
}

void rumble_hard_stop(bool kill_loops) {
    for (int i = 0; i < RUMBLE_MAX_VOICES; i++) {
        rmb_Voice *v = &rmb.v[i];
        if (!v->active) continue;
        if (v->p.bus == RUMBLE_BUS_TRANSIENT || kill_loops) v->active = 0;
        else v->suspended = 1;
    }
    rmb.kick_lo_ms = rmb.kick_hi_ms = 0.0f;
    rmb.mix_lo = rmb.mix_hi = 0.0f;
    rmb.duck = 1.0f;
    rmb_force_zero();
}

void rumble_set_gamepad(struct _SDL_GameController *gp) {
    if (gp == rmb.pad) return;
    rumble_hard_stop(true);             /* zero the old pad (if any) and drop every cue */
    rmb.pad = gp;
    rmb.has_rumble = rmb.wireless = 0;
    rmb.min_send_ms = RMB_SEND_USB_MS;
    if (!gp) return;
    SDL_GameController *g = gp;
    rmb.has_rumble = SDL_GameControllerHasRumble(g) == SDL_TRUE;
    /* (SDL2 has no connection state: a pad on its battery is taken as wireless, one SDL cannot tell about by its kind) */
    const SDL_JoystickPowerLevel pw = SDL_JoystickCurrentPowerLevel(SDL_GameControllerGetJoystick(g));
    const int cs = pw == SDL_JOYSTICK_POWER_WIRED ? 1 : pw == SDL_JOYSTICK_POWER_UNKNOWN ? 0 : 2;   /* 1 wired, 2 wireless */
    if (cs == 2) rmb.wireless = 1;
    else if (cs != 1) {
        /* unknown: the pads usually on Bluetooth get the slower rate */
        switch (SDL_GameControllerGetType(g)) {
        case SDL_CONTROLLER_TYPE_PS3: case SDL_CONTROLLER_TYPE_PS4: case SDL_CONTROLLER_TYPE_PS5:
        case SDL_CONTROLLER_TYPE_NINTENDO_SWITCH_PRO: case SDL_CONTROLLER_TYPE_NINTENDO_SWITCH_JOYCON_LEFT:
        case SDL_CONTROLLER_TYPE_NINTENDO_SWITCH_JOYCON_RIGHT: case SDL_CONTROLLER_TYPE_NINTENDO_SWITCH_JOYCON_PAIR:
            rmb.wireless = 1;
            break;
        default: break;
        }
    }
    rmb.min_send_ms = rmb.wireless ? RMB_SEND_BT_MS : RMB_SEND_USB_MS;
    fprintf(stderr, "rumble: controller %s rumble (%s, reports every %.0f ms)\n", rmb.has_rumble ? "has" : "has no",
            cs == 2 ? "wireless" : cs == 1 ? "wired" : "connection unknown",
            rmb.min_send_ms);
    rmb_force_zero();                   /* a pad may still spin from a run that died (XInput is sticky) */
}

void rumble_set_paused(bool paused) {
    if (paused) {
        if (!rmb.paused) rumble_hard_stop(false);
        rmb.paused = 1;
        return;
    }
    if (!rmb.paused) return;
    rmb.paused = 0;
    int any = 0;
    for (int i = 0; i < RUMBLE_MAX_VOICES; i++)
        if (rmb.v[i].active && rmb.v[i].suspended) rmb.v[i].suspended = 0, any = 1;
    if (any) rmb.resume_fade = 0.0f;    /* fade in, no kick-start */
}

/* ------------------------------------------------------------------ cues */
uint32_t rumble_play(const RumblePreset *p, float gain) {
    if (!p || rmb.paused || rmb.master <= 0.0f || !(gain > RMB_MIN_GAIN)) return 0;
    if (gain > 1.0f) gain = 1.0f;
    int cat = p->cat < RUMBLE_MAX_CATS ? p->cat : 0;
    if (cat && p->cooldown_ms > 0.0f && rmb.cat_used[cat] && rmb.now_ms - rmb.cat_last[cat] < p->cooldown_ms) {
        /* refractory: merge into the playing cue of the category instead of stuttering */
        for (int i = 0; i < RUMBLE_MAX_VOICES; i++) {
            rmb_Voice *v = &rmb.v[i];
            if (!v->active || v->suspended || v->p.cat != cat) continue;
            v->t_ms = 0.0f;
            if (gain > v->gain) v->gain = gain;
            rmb.cat_last[cat] = rmb.now_ms;
            return v->handle;
        }
        return 0;
    }
    int slot = -1;
    for (int i = 0; i < RUMBLE_MAX_VOICES && slot < 0; i++)
        if (!rmb.v[i].active) slot = i;
    if (slot < 0) {                     /* preempt: lowest tier, then quietest, then oldest */
        for (int i = 0; i < RUMBLE_MAX_VOICES; i++) {
            const rmb_Voice *v = &rmb.v[i];
            if (v->p.tier > p->tier) continue;
            if (slot < 0) { slot = i; continue; }
            const rmb_Voice *w = &rmb.v[slot];
            if (v->p.tier != w->p.tier ? v->p.tier < w->p.tier
                : v->level != w->level ? v->level < w->level : v->start_ms < w->start_ms)
                slot = i;
        }
        if (slot < 0) return 0;
    }
    if (cat) rmb.cat_last[cat] = rmb.now_ms, rmb.cat_used[cat] = 1;
    if (!++rmb.next_handle) ++rmb.next_handle;
    rmb_Voice *v = &rmb.v[slot];
    memset(v, 0, sizeof *v);
    v->p = *p;
    v->gain = gain;
    v->start_ms = rmb.now_ms;
    v->handle = rmb.next_handle;
    v->active = 1;
    v->level = rmb_motor(v, 0) > rmb_motor(v, 1) ? rmb_motor(v, 0) : rmb_motor(v, 1);
    /* kick-start: transients only, non-RAMP_UP motor at rest, modest target */
    if (p->bus == RUMBLE_BUS_TRANSIENT && !p->loop) {
        float tlo = p->dur_lo_ms > 0 ? p->low * gain * rmb.master : 0.0f;
        float thi = p->dur_hi_ms > 0 ? p->high * gain * rmb.master : 0.0f;
        if (p->env_lo != RUMBLE_ENV_RAMP_UP && tlo > 0.01f && tlo < RMB_KICK_MAX_TARGET && !rmb.sent_lo && rmb.mix_lo <= 0.01f) rmb.kick_lo_ms = RMB_KICK_LO_MS;
        if (p->env_hi != RUMBLE_ENV_RAMP_UP && thi > 0.01f && thi < RMB_KICK_MAX_TARGET && !rmb.sent_hi && rmb.mix_hi <= 0.01f) rmb.kick_hi_ms = RMB_KICK_HI_MS;
    }
    return v->handle;
}

uint32_t rumble_play_cue(RumbleCue c, float gain) {
    { static int tr = -1; if (tr < 0) tr = getenv("ALBW_RUMBLE_TRACE") != NULL;   /* (aLinkBetweenScreens: a test, each cue) */
      if (tr) fprintf(stderr, "rumble: cue %d gain %.2f\n", (int)c, gain); } return rumble_play(rumble_preset(c), gain); }

void rumble_stop(uint32_t handle) {
    for (int i = 0; handle && i < RUMBLE_MAX_VOICES; i++)
        if (rmb.v[i].active && rmb.v[i].handle == handle) rmb.v[i].active = 0;
}

int rumble_is_playing(uint32_t handle) {
    for (int i = 0; handle && i < RUMBLE_MAX_VOICES; i++)
        if (rmb.v[i].active && rmb.v[i].handle == handle) return 1;
    return 0;
}

/* ------------------------------------------------------------------ tick */
void rumble_tick(float real_dt_ms) {
    if (!(real_dt_ms > 0.0f)) real_dt_ms = 0.0f;          /* negative / NaN */
    if (real_dt_ms > RMB_HITCH_MS) {                       /* hitch: drop late pre-existing transients */
        int any_old = 0;
        for (int i = 0; i < RUMBLE_MAX_VOICES; i++)
            if (rmb.v[i].active && rmb.v[i].p.bus == RUMBLE_BUS_TRANSIENT && rmb.v[i].t_ms > 0.0f) {
                rmb.v[i].active = 0;
                any_old = 1;
            }
        if (any_old) rmb.kick_lo_ms = rmb.kick_hi_ms = 0.0f;
    }
    float dt = real_dt_ms > RMB_DT_CLAMP_MS ? RMB_DT_CLAMP_MS : real_dt_ms;
    rmb.now_ms += real_dt_ms;
    if (rmb.paused || rmb.master <= 0.0f) {
        rmb.mix_lo = rmb.mix_hi = 0.0f;
        rmb.kick_lo_ms = rmb.kick_hi_ms = 0.0f;
        rmb_send(0, 0);
        return;
    }

    float bus_lo[RUMBLE_BUS_COUNT] = {0}, bus_hi[RUMBLE_BUS_COUNT] = {0};
    int top_tier = -1;
    for (int i = 0; i < RUMBLE_MAX_VOICES; i++) {
        rmb_Voice *v = &rmb.v[i];
        if (!v->active || v->suspended) continue;
        float lo = rmb_motor(v, 0), hi = rmb_motor(v, 1);
        int b = v->p.bus < RUMBLE_BUS_COUNT ? v->p.bus : RUMBLE_BUS_AMBIENT;
        v->level = lo > hi ? lo : hi;
        if (lo > bus_lo[b]) bus_lo[b] = lo;                /* max within a bus */
        if (hi > bus_hi[b]) bus_hi[b] = hi;
        if (b == RUMBLE_BUS_TRANSIENT && v->p.tier > top_tier) top_tier = v->p.tier;
        v->t_ms += dt;
        if (!v->p.loop && v->t_ms >= rmb_voice_len(&v->p)) v->active = 0;   /* after its last frame */
    }

    /* priority ducking: instant attack, linear release */
    if (top_tier >= RUMBLE_TIER_NORMAL) rmb.duck = RMB_DUCK_LEVEL;
    else if (rmb.duck < 1.0f) {
        rmb.duck += (1.0f - RMB_DUCK_LEVEL) * dt / RMB_DUCK_RELEASE_MS;
        if (rmb.duck > 1.0f) rmb.duck = 1.0f;
    }
    if (rmb.resume_fade < 1.0f) {
        rmb.resume_fade += dt / RMB_RESUME_FADE_MS;
        if (rmb.resume_fade > 1.0f) rmb.resume_fade = 1.0f;
    }
    float s = rmb.duck * rmb.sustain * rmb.resume_fade;
    float lo = rmb_union(bus_lo[RUMBLE_BUS_TRANSIENT], rmb_union(bus_lo[RUMBLE_BUS_SUSTAIN] * s, bus_lo[RUMBLE_BUS_AMBIENT] * s));
    float hi = rmb_union(bus_hi[RUMBLE_BUS_TRANSIENT], rmb_union(bus_hi[RUMBLE_BUS_SUSTAIN] * s, bus_hi[RUMBLE_BUS_AMBIENT] * s));
    lo = rmb_clamp01(lo * rmb.master);                     /* user gain BEFORE the motor curve */
    hi = rmb_clamp01(hi * rmb.master);
    rmb.mix_lo = lo, rmb.mix_hi = hi;

    if (rmb.kick_lo_ms > 0.0f) {
        if (lo > 0.01f) lo = 1.0f;
        rmb.kick_lo_ms -= dt;
    }
    if (rmb.kick_hi_ms > 0.0f) {
        if (hi > 0.01f) hi = 1.0f;
        rmb.kick_hi_ms -= dt;
    }
    rmb_send(rumble_motor_curve(lo, rmb.floor_lo, rmb.gamma), rumble_motor_curve(hi, rmb.floor_hi, rmb.gamma));
}

void rumble_debug(RumbleDebug *out) {
    if (!out) return;
    memset(out, 0, sizeof *out);
    out->has_pad = rmb.pad != NULL;
    out->has_rumble = rmb.has_rumble;
    out->wireless = rmb.wireless;
    out->min_send_interval_ms = (float)rmb.min_send_ms;
    out->mix_lo = rmb.mix_lo, out->mix_hi = rmb.mix_hi;
    out->sent_lo = rmb.sent_lo, out->sent_hi = rmb.sent_hi;
    out->duck = rmb.duck;
    out->kick_lo_ms = rmb.kick_lo_ms > 0 ? rmb.kick_lo_ms : 0, out->kick_hi_ms = rmb.kick_hi_ms > 0 ? rmb.kick_hi_ms : 0;
    for (int i = 0; i < RUMBLE_MAX_VOICES; i++) out->active_voices += rmb.v[i].active;
    out->now_ms = (float)rmb.now_ms;
    out->sends = rmb.sends;
}
