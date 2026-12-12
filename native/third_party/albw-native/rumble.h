/* Controller rumble by @AbstractMonkey (albw-native, PR #49: https://github.com/spacestate1/albw-native/pull/49). */
/* From albw-native (https://github.com/spacestate1/albw-native, MIT: see LICENSE beside this file, the commit in
   UPSTREAM), adapted for aLinkBetweenScreens: SDL2 game controllers, the game's memory through g_mem. */
/* Controller rumble: a portable dual-motor (low / high frequency ERM) mixer over SDL3.
 *
 * Not game code. The 3DS has no rumble motor, so every vibration comes from host-side observers
 * (rumble_hooks.c) that call rumble_play(); this module mixes the cues and drives the active
 * controller through SDL_RumbleGamepad. All of its state is host state (native/platform: left out
 * of save states, see native/SAVESTATES.md).
 *
 * ================================================================== mixer
 * - Three buses: TRANSIENT (one-shots: hits, impacts), SUSTAIN (loops: tremors, grinds), AMBIENT
 *   (beds). Within a bus the loudest cue wins (max); the buses are combined with a soft union
 *   1 - (1 - a) * (1 - b), so layers add up without slamming into 100 %.
 * - 12 voices. When all are busy a new cue takes the voice of the lowest tier, then the quietest,
 *   then the oldest cue, never one of a higher tier than itself.
 * - Tiers: 0 ambient, 1 sustain, 2 normal, 3 critical. While a tier >= 2 transient plays, the
 *   SUSTAIN and AMBIENT buses are ducked to 0.3 at once and recover linearly over 120 ms.
 * - Per-category cooldown: a cue started again within its category's cooldown does not take a new
 *   voice or restart from zero; the playing cue of that category is refreshed (envelope from the
 *   top, the larger of the two gains, no new kick-start).
 * - Time is real, unscaled milliseconds (rumble_tick): envelope steps are clamped to 50 ms, and a
 *   hitch over 250 ms drops every transient (a late hit would land on the wrong moment).
 *
 * ================================================================== motor model
 * - User gain first (XAG 110): mix * master (off 0, low 0.4, medium 0.7, high 1.0); SUSTAIN and
 *   AMBIENT are also scaled by the sustain slider (default 0.6).
 * - Then the ERM curve: 0 stays 0 (<= 0.01), anything else = floor + (1 - floor) * x^gamma with
 *   floor_lo 0.18, floor_hi 0.12, gamma 1.15, so even "low" clears the motor's stall zone.
 * - Kick-start: a transient that starts a motor from rest (last sent value 0) at a modest
 *   target (< 0.6 after gains) drives it at 100 % for 30 ms (low) / 16 ms (high) first. Never for
 *   loops, never when a suspended loop resumes.
 *
 * ================================================================== HID safety
 * - Pads without SDL_PROP_GAMEPAD_CAP_RUMBLE_BOOLEAN are never sent anything.
 * - Steady updates at most every 16 ms (wired) / 30 ms (wireless, or Switch / PlayStation pads
 *   whose connection SDL cannot tell), and only when a motor moved by more than 1/64.
 * - Exceptions: (0, 0) goes out at once; a motor starting from rest goes out as soon as 8 ms
 *   passed since the last report.
 * - Every non-zero report asks SDL for 200 ms and is refreshed at least every 100 ms, so a hang
 *   stops the motors within ~200 ms (as long as SDL still pumps events).
 * - rumble_hard_stop() bypasses all of that: call it on pause, the Esc menu, focus loss, save /
 *   state load, controller hotplug and shutdown (rumble_init registers an atexit() one).
 *
 * ================================================================== settings
 * ALBW_RUMBLE = off | low | medium | high | 0..100 (percent): fixes the master level for the run
 * (rumble_set_master is then ignored and rumble_master_locked() returns 1).
 *
 * Threading: main thread only (plat_poll / the frame loop and input.c's event handling). */
#pragma once
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct _SDL_GameController;   /* (SDL2) */

enum { RUMBLE_BUS_TRANSIENT, RUMBLE_BUS_SUSTAIN, RUMBLE_BUS_AMBIENT, RUMBLE_BUS_COUNT };
enum { RUMBLE_TIER_AMBIENT, RUMBLE_TIER_SUSTAIN, RUMBLE_TIER_NORMAL, RUMBLE_TIER_CRITICAL };
enum { RUMBLE_ENV_SQUARE, RUMBLE_ENV_EXP_DECAY, RUMBLE_ENV_LINEAR_DECAY, RUMBLE_ENV_RAMP_UP, RUMBLE_ENV_PULSES };
enum { RUMBLE_OFF, RUMBLE_LOW, RUMBLE_MEDIUM, RUMBLE_HIGH, RUMBLE_LEVEL_COUNT };

#define RUMBLE_MAX_VOICES 12
#define RUMBLE_MAX_CATS 32

/* One authored cue (a row of the preset matrix). Durations are per motor: dur_lo_ms / dur_hi_ms
 * (0 = that motor stays off); the cue lasts the longer of the two. A loop (loop = 1) holds its
 * levels until rumble_stop() / rumble_hard_stop(true). */
typedef struct RumblePreset {
    float low, high;                /* 0..1 */
    float dur_lo_ms, dur_hi_ms;
    uint8_t env_lo, env_hi;         /* RUMBLE_ENV_* */
    uint8_t bus, tier, cat;         /* cat < RUMBLE_MAX_CATS: cooldown category (0 = none) */
    uint8_t loop;
    float cooldown_ms;
    float pulse_period_ms;          /* RUMBLE_ENV_PULSES: on for the first 35 % of each period */
} RumblePreset;

/* Built-in cues (rumble_preset()). Indices 0..6 match Phase 1; 7..18 add Wave 3C cues; 19 adds low-HP. */
typedef enum RumbleCue {
    RUMBLE_CUE_HIT_LIGHT,           /* light hit taken: high-motor snap */
    RUMBLE_CUE_HIT_HEAVY,           /* heavy hit taken: high snap + low body */
    RUMBLE_CUE_HIT_ELEMENT,         /* shock / fire / ice hit */
    RUMBLE_CUE_GUARD,               /* hit blocked by the shield / deflect */
    RUMBLE_CUE_DEATH,               /* KO: high drops at 250 ms, low fades over 1000 ms */
    RUMBLE_CUE_QUAKE_IMPULSE,       /* explicit impulsive screen shake / ground slam */
    RUMBLE_CUE_QUAKE_TREMOR,        /* long shake: sustain loop */
    RUMBLE_CUE_EXPLOSION,           /* bombs, boss death explosion */
    RUMBLE_CUE_BOSS_FINAL_HIT,      /* boss finishing blow */
    RUMBLE_CUE_IMPACT_HEAVY,        /* rock/ice break, statues, hammer big land, dash break */
    RUMBLE_CUE_SPIN_ATTACK,         /* sword spin attack 360 */
    RUMBLE_CUE_CHARGE_READY,        /* sword spin charge complete tick */
    RUMBLE_CUE_CLANK,               /* sword deflect / armor bounce / locked door */
    RUMBLE_CUE_HIT_CONFIRM,         /* enemy hit confirm */
    RUMBLE_CUE_CHEST_OPEN,          /* treasure chest / big chest / get-item flourish */
    RUMBLE_CUE_HEAVY_DOOR,          /* boss door opening stone grind */
    RUMBLE_CUE_MERGE_TICK,          /* wall merge enter / exit / force-out */
    RUMBLE_CUE_PORTAL_SWELL,        /* Lorule fissure portal / warp swell */
    RUMBLE_CUE_SHOT_KICK,           /* bow, hookshot, boomerang, sand/tornado rod shot */
    RUMBLE_CUE_LOW_HP,              /* opt-in low-HP warning: gentle double-heartbeat pulse */
    RUMBLE_CUE_COUNT
} RumbleCue;

void rumble_init(void);                         /* once, after SDL_Init (env, atexit) */
const RumblePreset *rumble_preset(RumbleCue c); /* NULL if out of range */

/* The controller to drive (NULL = none). A change zeroes the old pad and drops every cue
 * (rumble_hard_stop(true)). Declared weak so input.c also links where rumble.c is absent (the
 * Qt frontend compiles input.c alone): callers test the address first. */
void rumble_set_gamepad(struct _SDL_GameController *gp);
/* Zero the motors now (no throttle). kill_loops = 0 keeps SUSTAIN / AMBIENT loops suspended
 * (they resume with a 150 ms fade-in, no kick-start, on rumble_set_paused(false)). */
void rumble_hard_stop(bool kill_loops);
void rumble_set_paused(bool paused);            /* pause: hard stop + suspend; resume: fade in */
int rumble_is_active_target(void);              /* 1 when unpaused, enabled, and pad supports rumble */
void rumble_tick(float real_dt_ms);             /* once per frame, unscaled wall time */

/* Start a cue scaled by gain (distance / strength, 0..1). Returns a handle (0 = not played:
 * paused, master off, gain too small, swallowed by a cooldown with no cue to refresh, no voice). */
uint32_t rumble_play(const RumblePreset *p, float gain);
uint32_t rumble_play_cue(RumbleCue c, float gain);
void rumble_stop(uint32_t handle);              /* ends that cue (no-op if already gone) */
int rumble_is_playing(uint32_t handle);

/* Settings (layout.cfg / Esc menu). */
void rumble_set_level(int level);               /* RUMBLE_OFF .. RUMBLE_HIGH */
void rumble_set_master(float g);                /* 0..1; ignored when ALBW_RUMBLE is set */
float rumble_get_master(void);
int rumble_master_locked(void);
void rumble_set_sustain(float g);               /* 0..1, default 0.6 */
float rumble_get_sustain(void);
void rumble_set_floors(float floor_lo, float floor_hi, float gamma);
float rumble_level_gain(int level);             /* 0 / 0.4 / 0.7 / 1.0 */
int rumble_parse_level(const char *s, float *gain);   /* "off|low|medium|high|0..100": 0 = ok */

/* Introspection (tests, debug overlay). */
typedef struct RumbleDebug {
    int has_pad, has_rumble, wireless;
    float min_send_interval_ms;
    float mix_lo, mix_hi;           /* last mixed level after user gain, before the motor curve */
    uint16_t sent_lo, sent_hi;      /* last report sent */
    float duck;                     /* lower-bus multiplier (1 = none) */
    float kick_lo_ms, kick_hi_ms;   /* kick-start time left */
    int active_voices;
    float now_ms;
    uint32_t sends;                 /* SDL_RumbleGamepad calls so far */
} RumbleDebug;
void rumble_debug(RumbleDebug *out);
uint16_t rumble_motor_curve(float x, float floor_, float gamma);   /* the ERM map, exposed for tests */

#ifdef __cplusplus
}
#endif
