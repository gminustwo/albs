/* Controller rumble by @AbstractMonkey (albw-native, PR #49: https://github.com/spacestate1/albw-native/pull/49). */
/* From albw-native (https://github.com/spacestate1/albw-native, MIT: see LICENSE beside this file, the commit in
   UPSTREAM), adapted for aLinkBetweenScreens: SDL2 game controllers, the game's memory through g_mem. */
/* Rumble observers (see rumble_hooks.h). Compiled into platform.c's translation unit or on its own;
 * file-scope names are prefixed rmh_. Game symbols are weak, so host-only binaries (asset viewer,
 * Qt frontend, unit tests) link without the game: absent, guest observers stay dormant. */
#include "rumble_hooks.h"
#include "rumble.h"
#include "release.h"   /* (this port: the running release's addresses) */
#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* PlayerData and CameraMgr instance pointers (native/GLOBALS.md); 32-bit guest pointer words */
/* (aLinkBetweenScreens: the game's memory at g_mem + its address, mapped where the kernel says so) */
extern uint8_t *g_mem;
extern uint32_t k_region_state(uint32_t addr);
static const uint8_t *rmh_guest_ptr(uint32_t va, size_t need) {
    if (va < 0x00100000u || (uint64_t)va + need > 0x20000000u || !k_region_state(va) || !k_region_state(va + (uint32_t)need - 1u)) return NULL;
    return g_mem + va;
}
static uint32_t rmh_word(uint32_t va) { const uint8_t *p = rmh_guest_ptr(va, 4); uint32_t v = 0; if (p) memcpy(&v, p, 4); return v; }
#define data_0070FB60 rmh_word(albw_addr(0x0070FB60u))   /* PlayerData's instance pointer (the USA release's address; the running release's) */
#define data_00708998 rmh_word(albw_addr(0x00708998u))   /* CameraMgr's */

#define RMH_ACTION_COUNT 178            /* rows of data_007111A8 */
#define RMH_ACTOR_OFS 0x10              /* PlayerData +0x10: player actor */
#define RMH_ACT_OFS 0x14                /* PlayerData +0x14: action component */
#define RMH_ACT_ID_OFS 0x42             /* action component +0x42: s16 current action id */
#define RMH_HP_OFS 0x598                /* Player actor +0x598: u8 live quarter-hearts */
#define RMH_MAX_HP_OFS 0x599            /* Player actor +0x599: u8 max quarter-hearts [0x0C, 0x50] */
#define RMH_CAM_CTRL_OFS 0x18           /* CameraMgr +0x18: active camera controller */
#define RMH_CAM_QUAKE_OFS 0x184         /* controller +0x184: CameraQuake */
#define RMH_QUAKE_MASK_OFS 0x10         /* CameraQuake +0x10: u8 active-slot bitmask (bits 0..1) */
#define RMH_QUAKE_SLOT_OFS 0x14         /* CameraQuake +0x14: two 0x18-byte quake slots */
#define RMH_QUAKE_SLOT_STRIDE 0x18
#define RMH_QUAKE_AMP_REF 0.50f         /* reference preset amplitude (EU ROM presets 0..8 = 0.10..0.90) */
#define RMH_GRACE_MS 500.0f
#define RMH_MERGE_MS 200.0f
#define RMH_HEAVY_DROP 8                /* quarter hearts lost at once that count as a heavy hit */
#define RMH_QUAKE_MIN 0.15f
#define RMH_QUAKE_IMPULSE_RISE 0.15f
#define RMH_QUAKE_IMPULSE_LEVEL 0.2f
#define RMH_QUAKE_TREMOR_LEVEL 0.3f
#define RMH_QUAKE_TREMOR_HOLD_MS 250.0f
#define RMH_QUAKE_TREMOR_MAX_MS 4000.0f
#define RMH_PUSH_TREMOR_MIN_MS 400.0f   /* pushed shakes longer than this also get a tremor */
#define RMH_SFX_Q_CAP 64                /* power of two lock-free SPSC ring */
#define RMH_SFX_LABEL_MAX 64
#define RMH_LOW_HP_INTERVAL_MS 1300.0   /* heartbeat repeat interval */
#define RMH_LOW_HP_POST_HIT_MS 1500.0   /* post-damage quiet window before heartbeat resumes */

/* player action ids (rows of data_007111A8, names from 005C88D4) */
enum {
    RMH_ACT_HAMMER_BIG_LAND = 0x06,
    RMH_ACT_DASH_STAGGER = 0x09,
    RMH_DMG_NORMAL_F = 0x0B, RMH_DMG_NORMAL_B, RMH_DMG_MIDDLE_F, RMH_DMG_MIDDLE_B, RMH_DMG_BIG_F,
    RMH_DMG_BIG_B, RMH_DMG_FALL, RMH_DMG_DROWN, RMH_DMG_SAND_DROWN, RMH_DMG_LAVA_FALL, RMH_DMG_BIRIBIRI,
    RMH_DMG_PIYORI, RMH_DMG_BOYOYON, RMH_DMG_FIRE_PILLAR, RMH_DMG_HAMMER, RMH_DMG_TORNADE,
    RMH_DMG_TORNADE_WAIT, RMH_DMG_BOOMERANG_PULL, RMH_DMG_SWIM_F, RMH_DMG_SWIM_B, RMH_DMG_FIRE_F,
    RMH_DMG_FIRE_B, RMH_DMG_ICE, RMH_DMG_GRAB, RMH_DMG_GRAB_LIKELIKE, RMH_DMG_BELCH_LIKELIKE,
    RMH_DMG_BELCH_LIKELIKE_UP, RMH_DMG_CHEWUP_LIKELIKE, RMH_DMG_SHIELD, RMH_DMG_SCENE_CHANGE,
    RMH_DMG_LAYER_CHANGE,                                   /* 0x29 */
    RMH_ACT_SWORD_COMPETE = 0x2D,
    RMH_ACT_SWORD_ROLLING = 0x2E,
    RMH_ACT_SWORD_SPECIAL_ROLLING = 0x2F,
    RMH_ACT_FIRE_SHOT = 0x34,
    RMH_ACT_TORNADE_ATTACK = 0x3B,
    RMH_ACT_TORNADE_LANDING = 0x3E,
    RMH_ACT_DASH_BREAK = 0x46,
    RMH_ACT_DASH_BREAK_UP = 0x47,
    RMH_ACT_HOOKSHOT_HOOKED = 0x4E,
    RMH_ACT_SAND_ROD_SHOT = 0x54,
    RMH_ACT_ICE_ROD_SHOT = 0x57,
    RMH_ACT_STAGE_TRANS_START = 0x58,
    RMH_ACT_STAGE_TRANS_END = 0x60,
    RMH_ACT_URAOMOTE_IN = 0x61,
    RMH_ACT_URAOMOTE_OUT = 0x62,
    RMH_ACT_PREWALL_IN = 0x67,
    RMH_ACT_PREWALL_OUT = 0x68,
    RMH_ACT_PREWALL_OUT_FORCE = 0x69,
    RMH_PREWALL_OUT_FORCE_DAMAGE = 0x6A,                    /* State_PreWallOutForceDamege */
    RMH_ACT_GRAB_HEAVY_UP = 0x71,
    RMH_ACT_OPEN_DOOR_SUCCESS = 0x78,
    RMH_ACT_OPEN_DOOR_FAILURE = 0x79,
    RMH_ACT_GET_DEMO_ANM = 0x7C,
    RMH_ACT_WARP_START = 0x83,
    RMH_ACT_WARP_END = 0x88,
    RMH_ACT_TALK_START = 0x91,
    RMH_ACT_FLOW_RAIL_MOVE = 0x97,                          /* 0x91..0x97: talk/check/AnmFromFlow/FlowRailMove */
    RMH_DIE_BEFORE = 0x98, RMH_DIE_ANM = 0x99, RMH_RESURGE = 0x9A, RMH_DIE_RENTAL = 0x9B,
    RMH_ACT_BOW_LIGHT_SHOT = 0xAC,
};

static struct {
    int has_base, last_action, last_hp, dead;
    float grace_ms;
    double now_ms, last_hit_ms, last_low_hp_ms;
    int last_hit_kind;
    float quake_prev, quake_hold_ms;
    float tremor_left_ms, tremor_budget_ms;
    uint32_t tremor;
    int tremor_spent;                   /* a held level used up its 4 s: wait for it to drop */
    int polled_tremor;                  /* current tremor came from polled quake (bounded by budget) */
    float (*quake_probe)(void);
    int disabled;                       /* -1 = env not read yet */
    int sfx_log;                        /* -1 = env not read yet */
    int low_hp_enabled;                 /* opt-in low-HP heartbeat (persists across reset) */
    RumbleHooksStats st;
} rmh = {
    .last_action = -1, .last_hp = -1, .last_hit_ms = -1e9, .last_low_hp_ms = -1e9,
    .tremor_budget_ms = RMH_QUAKE_TREMOR_MAX_MS, .disabled = -1, .sfx_log = -1,
};

static struct {
    uint32_t head;                      /* producer-owned */
    uint32_t tail;                      /* consumer-owned */
    char labels[RMH_SFX_Q_CAP][RMH_SFX_LABEL_MAX];
} rmh_sfx_q;

static float rmh_clamp01(float x) { return !(x > 0.0f) ? 0.0f : x > 1.0f ? 1.0f : x; }

/* ------------------------------------------------------------------ guest probes */
int albw_rumble_player_hp(void) {
    if (!data_0070FB60) return -1;
    const uint8_t *rp = rmh_guest_ptr(data_0070FB60, RMH_ACTOR_OFS + 4u);
    uint32_t actor = 0;
    if (!rp) return -1;
    memcpy(&actor, rp + RMH_ACTOR_OFS, 4);
    const uint8_t *ap = rmh_guest_ptr(actor, RMH_MAX_HP_OFS + 1u);
    if (!ap) return -1;
    uint8_t hp = ap[RMH_HP_OFS];
    uint8_t max_hp = ap[RMH_MAX_HP_OFS];
    if (max_hp < 0x0Cu || max_hp > 0x50u || hp > max_hp) return -1;
    return (int)hp;
}

int albw_rumble_player_max_hp(void) {
    if (!data_0070FB60) return -1;
    const uint8_t *rp = rmh_guest_ptr(data_0070FB60, RMH_ACTOR_OFS + 4u);
    uint32_t actor = 0;
    if (!rp) return -1;
    memcpy(&actor, rp + RMH_ACTOR_OFS, 4);
    const uint8_t *ap = rmh_guest_ptr(actor, RMH_MAX_HP_OFS + 1u);
    if (!ap) return -1;
    uint8_t max_hp = ap[RMH_MAX_HP_OFS];
    if (max_hp < 0x0Cu || max_hp > 0x50u) return -1;
    return (int)max_hp;
}

float albw_camera_quake_level(void) {
    if (!data_00708998) return -1.0f;
    const uint8_t *mp = rmh_guest_ptr(data_00708998, RMH_CAM_CTRL_OFS + 4u);
    uint32_t ctrl = 0;
    if (!mp) return -1.0f;
    memcpy(&ctrl, mp + RMH_CAM_CTRL_OFS, 4);
    const uint8_t *cp = rmh_guest_ptr(ctrl, RMH_CAM_QUAKE_OFS + 4u);
    uint32_t quake = 0;
    if (!cp) return -1.0f;
    memcpy(&quake, cp + RMH_CAM_QUAKE_OFS, 4);
    const uint8_t *qp = rmh_guest_ptr(quake, RMH_QUAKE_SLOT_OFS + 2u * RMH_QUAKE_SLOT_STRIDE);
    if (!qp) return -1.0f;
    uint8_t mask = qp[RMH_QUAKE_MASK_OFS];
    float max_env = 0.0f;
    for (int k = 0; k < 2; k++) {
        if (!(mask & (1u << k))) continue;
        const uint8_t *slot = qp + RMH_QUAKE_SLOT_OFS + (size_t)k * RMH_QUAKE_SLOT_STRIDE;
        uint16_t total = 0, rem = 0, dly_left = 0;
        float amp = 0.0f;
        memcpy(&total, slot + 0x00, 2);
        memcpy(&amp, slot + 0x04, 4);
        memcpy(&rem, slot + 0x10, 2);
        memcpy(&dly_left, slot + 0x12, 2);
        if (dly_left != 0 || total == 0 || rem == 0 || !isfinite(amp)) continue;
        if (rem > total) rem = total;
        float env = fabsf(amp) * ((float)rem / (float)total);
        if (env > max_env) max_env = env;
    }
    return rmh_clamp01(max_env / RMH_QUAKE_AMP_REF);
}

/* ------------------------------------------------------------------ classification & feathering */
int rumble_hooks_action_hit_kind(int a) {
    switch (a) {
    case RMH_DMG_NORMAL_F: case RMH_DMG_NORMAL_B: case RMH_DMG_PIYORI: case RMH_DMG_BOYOYON:
    case RMH_DMG_BOOMERANG_PULL: case RMH_DMG_SWIM_F: case RMH_DMG_SWIM_B: case RMH_DMG_GRAB:
    case RMH_DMG_GRAB_LIKELIKE: case RMH_DMG_BELCH_LIKELIKE: case RMH_DMG_BELCH_LIKELIKE_UP:
    case RMH_DMG_CHEWUP_LIKELIKE: case RMH_PREWALL_OUT_FORCE_DAMAGE:
        return RUMBLE_HIT_LIGHT;
    case RMH_DMG_MIDDLE_F: case RMH_DMG_MIDDLE_B: case RMH_DMG_BIG_F: case RMH_DMG_BIG_B:
    case RMH_DMG_FALL: case RMH_DMG_DROWN: case RMH_DMG_SAND_DROWN: case RMH_DMG_LAVA_FALL:
    case RMH_DMG_FIRE_PILLAR: case RMH_DMG_HAMMER: case RMH_DMG_TORNADE:
        return RUMBLE_HIT_HEAVY;
    case RMH_DMG_BIRIBIRI: case RMH_DMG_FIRE_F: case RMH_DMG_FIRE_B: case RMH_DMG_ICE:
        return RUMBLE_HIT_ELEMENT;
    case RMH_DMG_SHIELD:
        return RUMBLE_HIT_GUARD;
    default:            /* TornadeWait follows Tornade; Scene / LayerChange are transitions */
        return RUMBLE_HIT_NONE;
    }
}

int rumble_hooks_action_is_death(int a) {
    return a == RMH_DIE_BEFORE || a == RMH_DIE_ANM || a == RMH_DIE_RENTAL;
}

float rumble_hooks_damage_gain(int hit_kind, int quarter_hearts) {
    switch (hit_kind) {
    case RUMBLE_HIT_GUARD:
        return 1.0f;
    case RUMBLE_HIT_ELEMENT:
        return quarter_hearts > 0 ? 0.55f + 0.45f * rmh_clamp01((float)(quarter_hearts - 1) / 7.0f) : 0.85f;
    case RUMBLE_HIT_LIGHT:
        return quarter_hearts > 0 ? 0.40f + 0.60f * rmh_clamp01((float)(quarter_hearts - 1) / 6.0f) : 0.75f;
    case RUMBLE_HIT_HEAVY:
        return quarter_hearts > 0 ? 0.55f + 0.45f * rmh_clamp01((float)(quarter_hearts - 2) / 14.0f) : 0.75f;
    default:
        return 0.0f;
    }
}

int rumble_hooks_is_low_hp(int hp, int max_hp) {
    if (hp <= 0) return 0;
    int t;
    /* Deliberate conservative host fallback when max_hp is unavailable (real game probes validate 0x0C..0x50). */
    if (max_hp <= 0 || max_hp == 0x0C) t = 4;
    else if (max_hp == 0x10 || max_hp == 0x14) t = 6;
    else if (max_hp == 0x18 || max_hp == 0x1C) t = 8;
    else if (max_hp == 0x20 || max_hp == 0x24) t = 10;
    else t = 12;
    return hp <= t;
}

static int rmh_action_mutes_low_hp(int a) {
    return (a >= RMH_ACT_STAGE_TRANS_START && a <= RMH_ACT_STAGE_TRANS_END) ||
           a == RMH_ACT_GET_DEMO_ANM ||
           (a >= RMH_ACT_TALK_START && a <= RMH_ACT_FLOW_RAIL_MOVE);
}

void rumble_hooks_set_low_hp(int enabled) { rmh.low_hp_enabled = !!enabled; }
int rumble_hooks_get_low_hp(void) { return rmh.low_hp_enabled; }

int rumble_hooks_action_event_cue(int a, float *gain_out) {
    int cue = -1;
    float gain = 1.0f;
    switch (a) {
    case RMH_ACT_HAMMER_BIG_LAND:       cue = RUMBLE_CUE_IMPACT_HEAVY; gain = 1.00f; break;
    case RMH_ACT_DASH_STAGGER:          cue = RUMBLE_CUE_QUAKE_IMPULSE; gain = 0.85f; break;
    case RMH_ACT_SWORD_COMPETE:         cue = RUMBLE_CUE_GUARD; gain = 0.90f; break;
    case RMH_ACT_SWORD_ROLLING:         cue = RUMBLE_CUE_SPIN_ATTACK; gain = 0.85f; break;
    case RMH_ACT_SWORD_SPECIAL_ROLLING: cue = RUMBLE_CUE_SPIN_ATTACK; gain = 1.00f; break;
    case RMH_ACT_FIRE_SHOT:             cue = RUMBLE_CUE_SHOT_KICK; gain = 0.90f; break;
    case RMH_ACT_TORNADE_ATTACK:
    case RMH_ACT_TORNADE_LANDING:       cue = RUMBLE_CUE_IMPACT_HEAVY; gain = 0.65f; break;
    case RMH_ACT_DASH_BREAK:
    case RMH_ACT_DASH_BREAK_UP:         cue = RUMBLE_CUE_IMPACT_HEAVY; gain = 0.95f; break;
    case RMH_ACT_HOOKSHOT_HOOKED:       cue = RUMBLE_CUE_CLANK; gain = 0.85f; break;
    case RMH_ACT_SAND_ROD_SHOT:
    case RMH_ACT_ICE_ROD_SHOT:          cue = RUMBLE_CUE_SHOT_KICK; gain = 0.90f; break;
    case RMH_ACT_URAOMOTE_IN:
    case RMH_ACT_URAOMOTE_OUT:          cue = RUMBLE_CUE_PORTAL_SWELL; gain = 0.90f; break;
    case RMH_ACT_PREWALL_IN:
    case RMH_ACT_PREWALL_OUT:           cue = RUMBLE_CUE_MERGE_TICK; gain = 0.75f; break;
    case RMH_ACT_PREWALL_OUT_FORCE:     cue = RUMBLE_CUE_MERGE_TICK; gain = 1.00f; break;
    case RMH_ACT_GRAB_HEAVY_UP:         cue = RUMBLE_CUE_IMPACT_HEAVY; gain = 0.75f; break;
    case RMH_ACT_OPEN_DOOR_SUCCESS:     cue = RUMBLE_CUE_HEAVY_DOOR; gain = 0.75f; break;
    case RMH_ACT_OPEN_DOOR_FAILURE:     cue = RUMBLE_CUE_CLANK; gain = 0.85f; break;
    case RMH_ACT_GET_DEMO_ANM:          cue = RUMBLE_CUE_CHEST_OPEN; gain = 1.00f; break;
    case RMH_ACT_BOW_LIGHT_SHOT:        cue = RUMBLE_CUE_SHOT_KICK; gain = 1.00f; break;
    default:
        if (a >= RMH_ACT_WARP_START && a <= RMH_ACT_WARP_END) {
            cue = RUMBLE_CUE_PORTAL_SWELL;
            gain = 0.90f;
        }
        break;
    }
    if (gain_out) *gain_out = cue >= 0 ? gain : 0.0f;
    return cue;
}

static int rmh_starts_with(const char *s, const char *prefix) {
    size_t n = strlen(prefix);
    return strncmp(s, prefix, n) == 0;
}

static int rmh_contains(const char *s, const char *sub) {
    return strstr(s, sub) != NULL;
}

int rumble_hooks_sfx_match(const char *label, float *gain_out) {
    int cue = -1;
    float gain = 0.0f;
    if (!label || !*label) {
        if (gain_out) *gain_out = 0.0f;
        return -1;
    }
    /* Explicit blocks before prefix allowlist */
    if (rmh_starts_with(label, "SE_ENV_") || rmh_starts_with(label, "SE_PV_") || rmh_contains(label, "_V_") ||
        rmh_contains(label, "_FOOTSTEPS") || rmh_contains(label, "_FS_") || rmh_contains(label, "FOOT") ||
        rmh_contains(label, "STEP") || rmh_starts_with(label, "SE_S_HART_WARNING") ||
        rmh_starts_with(label, "SE_S_MAGIC_WARNING") || rmh_starts_with(label, "SE_PL_DASH") ||
        rmh_starts_with(label, "SE_PL_JUMP") || rmh_starts_with(label, "SE_PL_SWIM_WAVE") ||
        rmh_starts_with(label, "SE_PL_SLIDE") || rmh_starts_with(label, "SE_BombL_FUSE") ||
        rmh_starts_with(label, "SE_SwordBeam_MOVE") || rmh_starts_with(label, "SE_DegTail_MOVE") ||
        rmh_starts_with(label, "SE_Togegoma_Rotate") || rmh_starts_with(label, "SE_BlackShueyes_MOVE") ||
        rmh_starts_with(label, "SE_Gigabari_ELEC") || rmh_starts_with(label, "SE_GuruGuruBar_BURNING") ||
        rmh_starts_with(label, "SE_EN_DAMAGE_VOICE")) {
        if (gain_out) *gain_out = 0.0f;
        return -1;
    }

    if (rmh_starts_with(label, "SE_EN_BOSS_LAST_DAMAGE")) {
        cue = RUMBLE_CUE_BOSS_FINAL_HIT; gain = 1.00f;
    } else if (rmh_starts_with(label, "SE_EN_BOSS_DIE_EXPLODE") || rmh_starts_with(label, "SE_EN_BOSS_DIE_FX_LAST") ||
               rmh_starts_with(label, "SE_BombL_EXPLOSION")) {
        cue = RUMBLE_CUE_EXPLOSION; gain = 1.00f;
    } else if (rmh_starts_with(label, "SE_RockL_BREAK")) { /* thrown giant boulder (MassRockL / ObjRockL) shatters */
        cue = RUMBLE_CUE_EXPLOSION; gain = 0.95f;
    } else if (rmh_starts_with(label, "SE_BombS_EXPLOSION") || rmh_starts_with(label, "SE_BombIce_EXPLOSION")) {
        cue = RUMBLE_CUE_EXPLOSION; gain = 0.80f;
    } else if (rmh_starts_with(label, "SE_EN_BOSS_DIE_FX") || rmh_starts_with(label, "SE_PL_Hammer_HIT_GROUND") ||
               rmh_starts_with(label, "SE_PL_HIT_WALL") || rmh_starts_with(label, "SE_KnuckleMaster_HIT_WALL") ||
               rmh_starts_with(label, "SE_DegTail_LAND")) {
        cue = RUMBLE_CUE_QUAKE_IMPULSE; gain = 0.85f;
    } else if (rmh_starts_with(label, "SE_PL_Sword_SWING_360")) {
        cue = RUMBLE_CUE_SPIN_ATTACK; gain = 1.00f;
    } else if (rmh_starts_with(label, "SE_PL_Sword_POWER_CHARGE_FIN")) {
        cue = RUMBLE_CUE_CHARGE_READY; gain = 1.00f;
    } else if (rmh_starts_with(label, "SE_PL_Sword_HIT_EN_BOUNCE") || rmh_starts_with(label, "SE_PL_Sword_HIT_SWORD") ||
               rmh_starts_with(label, "SE_EN_REFLECT_") || rmh_starts_with(label, "SE_WallBreak_REFLECT_SWORD") ||
               rmh_starts_with(label, "SE_HookShot_REFLECT")) {
        cue = RUMBLE_CUE_CLANK; gain = 1.00f;
    } else if (rmh_starts_with(label, "SE_PL_Shield_GARD")) {
        cue = RUMBLE_CUE_GUARD; gain = 1.00f;
    } else if (rmh_starts_with(label, "SE_EN_DAMAGE")) {
        cue = RUMBLE_CUE_HIT_CONFIRM; gain = 0.85f;
    } else if (rmh_starts_with(label, "SE_TreasureBoxL_OPEN")) {
        cue = RUMBLE_CUE_CHEST_OPEN; gain = 1.00f;
    } else if (rmh_starts_with(label, "SE_TreasureBox_OPEN")) {
        cue = RUMBLE_CUE_CHEST_OPEN; gain = 0.75f;
    } else if (rmh_starts_with(label, "SE_DoorBoss_OPEN") || rmh_starts_with(label, "SE_DoorBossGanon_OPEN")) {
        cue = RUMBLE_CUE_HEAVY_DOOR; gain = 1.00f;
    } else if (rmh_starts_with(label, "SE_PL_WALL_OUT_FORCE")) {
        cue = RUMBLE_CUE_MERGE_TICK; gain = 1.00f;
    } else if (rmh_starts_with(label, "SE_PL_WALL_IN") || rmh_starts_with(label, "SE_PL_WALL_OUT")) {
        cue = RUMBLE_CUE_MERGE_TICK; gain = 0.75f;
    } else if (rmh_starts_with(label, "SE_S_URAOMOTE_START")) {
        cue = RUMBLE_CUE_PORTAL_SWELL; gain = 1.00f;
    } else if (rmh_starts_with(label, "SE_Rock_BREAK") || rmh_starts_with(label, "SE_GoroIwa_") ||
               rmh_starts_with(label, "SE_IceBlock_BREAK") || rmh_starts_with(label, "SE_PushPullStatue_LAND") ||
               rmh_starts_with(label, "SE_HammerStop_DOWN")) {
        cue = RUMBLE_CUE_IMPACT_HEAVY; gain = 0.85f;
    } else if (rmh_starts_with(label, "SE_PL_HookShot_SHOT") || rmh_starts_with(label, "SE_PL_Arrow_SHOT") ||
               rmh_starts_with(label, "SE_PL_Boomerang_SHOT") || rmh_starts_with(label, "SE_PL_RS_SWING_") ||
               rmh_starts_with(label, "SE_PL_TornadeRod_BLOWUP")) {
        cue = RUMBLE_CUE_SHOT_KICK; gain = 0.90f;
    }
    if (gain_out) *gain_out = gain;
    return cue;
}

static int rmh_disabled(void) {
    if (rmh.disabled < 0) {
        const char *e = getenv("ALBW_RUMBLE_HOOKS");
        rmh.disabled = e && !strcmp(e, "0");
    }
    return rmh.disabled;
}

static int rmh_sfx_log_enabled(void) {
    if (rmh.sfx_log < 0) {
        const char *e = getenv("ALBW_RUMBLE_SFX_LOG");
        rmh.sfx_log = e && *e && strcmp(e, "0") != 0;
    }
    return rmh.sfx_log;
}

void rumble_hooks_sfx_name(const char *label) {
    if (!label || !*label || rmh_disabled()) return;
    uint32_t head = __atomic_load_n(&rmh_sfx_q.head, __ATOMIC_RELAXED);
    uint32_t tail = __atomic_load_n(&rmh_sfx_q.tail, __ATOMIC_ACQUIRE);
    if (head - tail >= RMH_SFX_Q_CAP) {
        __atomic_add_fetch(&rmh.st.sfx_dropped, 1u, __ATOMIC_RELAXED);
        return;
    }
    uint32_t idx = head & (RMH_SFX_Q_CAP - 1u);
    size_t i = 0;
    while (i + 1u < RMH_SFX_LABEL_MAX && label[i]) {
        rmh_sfx_q.labels[idx][i] = label[i];
        i++;
    }
    rmh_sfx_q.labels[idx][i] = '\0';
    __atomic_store_n(&rmh_sfx_q.head, head + 1u, __ATOMIC_RELEASE);
}

static void rmh_drain_sfx(int emit) {
    uint32_t tail = __atomic_load_n(&rmh_sfx_q.tail, __ATOMIC_RELAXED);
    uint32_t head = __atomic_load_n(&rmh_sfx_q.head, __ATOMIC_ACQUIRE);
    int log_sfx = rmh_sfx_log_enabled();
    while (tail != head) {
        uint32_t idx = tail & (RMH_SFX_Q_CAP - 1u);
        if (emit || log_sfx) {
            float gain = 0.0f;
            int cue = rumble_hooks_sfx_match(rmh_sfx_q.labels[idx], &gain);
            if (log_sfx) {
                if (cue >= 0) {
                    fprintf(stderr, "rumble_sfx: %s -> cue=%d gain=%.2f%s\n",
                            rmh_sfx_q.labels[idx], cue, gain, emit ? "" : " [dormant]");
                } else {
                    fprintf(stderr, "rumble_sfx: %s -> ignored%s\n",
                            rmh_sfx_q.labels[idx], emit ? "" : " [dormant]");
                }
            }
            if (emit && cue >= 0 && rumble_play_cue((RumbleCue)cue, gain)) rmh.st.sfx_cues++;
        }
        tail++;
        __atomic_store_n(&rmh_sfx_q.tail, tail, __ATOMIC_RELEASE);
    }
}

static void rmh_stop_tremor(void) {
    if (rmh.tremor) rumble_stop(rmh.tremor);
    rmh.tremor = 0;
    rmh.tremor_left_ms = 0.0f;
    rmh.polled_tremor = 0;
}

void rumble_hooks_reset(void) {
    rmh_stop_tremor();
    rmh_drain_sfx(0);
    rmh.has_base = 0;
    rmh.last_action = rmh.last_hp = -1;
    rmh.dead = 0;
    rmh.grace_ms = RMH_GRACE_MS;
    rmh.last_hit_ms = -1e9;
    rmh.last_low_hp_ms = -1e9;
    rmh.last_hit_kind = RUMBLE_HIT_NONE;
    rmh.quake_prev = 0.0f;
    rmh.quake_hold_ms = 0.0f;
    rmh.tremor_budget_ms = RMH_QUAKE_TREMOR_MAX_MS;
    rmh.tremor_spent = 0;
    rmh.polled_tremor = 0;
}

void rumble_hooks_set_quake_probe(float (*fn)(void)) { rmh.quake_probe = fn; }

void rumble_hooks_stats(RumbleHooksStats *out) {
    if (out) *out = rmh.st;
}

/* ------------------------------------------------------------------ cues */
static RumbleCue rmh_hit_cue(int kind) {
    switch (kind) {
    case RUMBLE_HIT_LIGHT: return RUMBLE_CUE_HIT_LIGHT;
    case RUMBLE_HIT_HEAVY: return RUMBLE_CUE_HIT_HEAVY;
    case RUMBLE_HIT_ELEMENT: return RUMBLE_CUE_HIT_ELEMENT;
    case RUMBLE_HIT_GUARD: return RUMBLE_CUE_GUARD;
    default: return RUMBLE_CUE_COUNT;
    }
}

static void rmh_hit(int kind, int drop_qh) {
    if (kind == RUMBLE_HIT_NONE) return;
    RumbleCue cue = rmh_hit_cue(kind);
    if (cue >= RUMBLE_CUE_COUNT) return;
    float gain = rumble_hooks_damage_gain(kind, drop_qh);
    /* merge: a second report of the same hit (action + HP) or a weaker one within 200 ms */
    if (rmh.now_ms - rmh.last_hit_ms < RMH_MERGE_MS && kind <= rmh.last_hit_kind) {
        if (drop_qh > 0 && kind == rmh.last_hit_kind) rumble_play_cue(cue, gain);
        return;
    }
    rmh.last_hit_ms = rmh.now_ms;
    rmh.last_hit_kind = kind;
    rumble_play_cue(cue, gain);
    switch (kind) {
    case RUMBLE_HIT_LIGHT: rmh.st.hits_light++; break;
    case RUMBLE_HIT_HEAVY: rmh.st.hits_heavy++; break;
    case RUMBLE_HIT_ELEMENT: rmh.st.hits_element++; break;
    case RUMBLE_HIT_GUARD: rmh.st.guards++; break;
    default: break;
    }
}

static void rmh_death(void) {
    if (rmh.dead) return;
    rmh.dead = 1;
    rmh_stop_tremor();
    rumble_play_cue(RUMBLE_CUE_DEATH, 1.0f);
    rmh.st.deaths++;
}

static void rmh_tremor(float gain, float ms, int polled) {
    if (ms > RMH_QUAKE_TREMOR_MAX_MS) ms = RMH_QUAKE_TREMOR_MAX_MS;
    if (!(ms > 0.0f)) return;
    if (!rumble_is_playing(rmh.tremor)) {
        rmh.tremor = rumble_play_cue(RUMBLE_CUE_QUAKE_TREMOR, gain);
        if (!rmh.tremor) return;
        rmh.polled_tremor = polled;
        rmh.st.quake_tremors++;
    } else if (!polled) {
        rmh.polled_tremor = 0;
    }
    if (ms > rmh.tremor_left_ms) rmh.tremor_left_ms = ms;
}

void rumble_hooks_camera_quake(float magnitude, float duration_ms) {
    if (rmh_disabled()) return;
    if (!(magnitude >= RMH_QUAKE_MIN)) {     /* idle / movement noise (and NaN) */
        rmh.st.quakes_filtered++;
        return;
    }
    if (magnitude > 1.0f) magnitude = 1.0f;
    if (rumble_play_cue(RUMBLE_CUE_QUAKE_IMPULSE, magnitude)) rmh.st.quake_impulses++;
    if (duration_ms > RMH_PUSH_TREMOR_MIN_MS) rmh_tremor(magnitude * 0.8f, duration_ms, 0);
}

/* ------------------------------------------------------------------ observation */
static void rmh_quake_level(float q, float dt, int suppress_impulse) {
    if (q < 0.0f) return;                    /* no quake source */
    if (q > 1.0f) q = 1.0f;
    if (q >= RMH_QUAKE_IMPULSE_LEVEL && q - rmh.quake_prev >= RMH_QUAKE_IMPULSE_RISE) {
        if (!suppress_impulse && rumble_play_cue(RUMBLE_CUE_QUAKE_IMPULSE, q)) rmh.st.quake_impulses++;
    } else if (q > 0.0f && q < RMH_QUAKE_MIN && q > rmh.quake_prev) {
        rmh.st.quakes_filtered++;
    }
    rmh.quake_hold_ms = q >= RMH_QUAKE_TREMOR_LEVEL ? rmh.quake_hold_ms + dt : 0.0f;
    if (rmh.quake_hold_ms >= RMH_QUAKE_TREMOR_HOLD_MS && !rmh.tremor_spent && !rmh.tremor &&
        rmh.tremor_budget_ms > 0.0f) {
        rmh_tremor(q, rmh.tremor_budget_ms, 1);
    }
    if (q < RMH_QUAKE_MIN) {
        if (rmh.tremor) rmh_stop_tremor();
        rmh.tremor_budget_ms = RMH_QUAKE_TREMOR_MAX_MS;
        rmh.tremor_spent = 0;
    }
    rmh.quake_prev = q;
}

void rumble_hooks_observe(const RumbleHooksSample *s, float dt) {
    if (!(dt > 0.0f)) dt = 0.0f;
    if (dt > 50.0f) dt = 50.0f;
    rmh.now_ms += dt;
    if (rmh.tremor_left_ms > 0.0f) {
        rmh.tremor_left_ms -= dt;
        if (rmh.polled_tremor && rmh.tremor_budget_ms > 0.0f) {
            rmh.tremor_budget_ms -= dt;
            if (rmh.tremor_budget_ms <= 0.0f) {
                rmh.tremor_budget_ms = 0.0f;
                rmh.tremor_left_ms = 0.0f;
            }
        }
        if (rmh.tremor_left_ms <= 0.0f) rmh.tremor_spent = 1;     /* auto-fade: at most 4 s */
        if (rmh.tremor_left_ms <= 0.0f || !rumble_is_playing(rmh.tremor)) rmh_stop_tremor();
    }
    if (rmh.grace_ms > 0.0f) rmh.grace_ms -= dt;
    if (!s || !s->valid) {                   /* no player: the next one starts from scratch */
        rmh_drain_sfx(0);
        if (rmh.has_base) rmh.st.rebaselines++;
        rmh.has_base = 0;
        return;
    }
    if (!rmh.has_base || rmh.grace_ms > 0.0f) {
        rmh_drain_sfx(0);
        rmh.has_base = 1;
        rmh.last_action = s->action;
        rmh.last_hp = s->hp;
        rmh.dead = rumble_hooks_action_is_death(s->action) || s->hp == 0;
        rmh.quake_prev = s->quake > 0.0f ? s->quake : 0.0f;
        rmh.quake_hold_ms = 0.0f;
        rmh.tremor_budget_ms = RMH_QUAKE_TREMOR_MAX_MS;
        rmh.tremor_spent = 0;
        return;
    }

    int a = s->action, old = rmh.last_action;
    int drop = (s->hp >= 0 && rmh.last_hp >= 0 && s->hp < rmh.last_hp) ? (rmh.last_hp - s->hp) : 0;
    int hp_death = (drop > 0 && s->hp == 0);
    int act_death = (a != old && rumble_hooks_action_is_death(a));
    if (hp_death || act_death) {
        rmh_death();
    } else {
        int k = (a != old) ? rumble_hooks_action_hit_kind(a) : RUMBLE_HIT_NONE;
        int ko = rumble_hooks_action_hit_kind(old);
        int act_kind = (k != RUMBLE_HIT_NONE && (k > ko || (k == RUMBLE_HIT_ELEMENT && k != ko))) ? k : RUMBLE_HIT_NONE;
        int hp_kind = drop > 0 ? (drop >= RMH_HEAVY_DROP ? RUMBLE_HIT_HEAVY : RUMBLE_HIT_LIGHT) : RUMBLE_HIT_NONE;
        int best_kind;
        if (act_kind == RUMBLE_HIT_ELEMENT) {
            best_kind = (hp_kind == RUMBLE_HIT_HEAVY) ? RUMBLE_HIT_HEAVY : RUMBLE_HIT_ELEMENT;
        } else if (act_kind == RUMBLE_HIT_NONE && hp_kind == RUMBLE_HIT_LIGHT &&
                   rmh.now_ms - rmh.last_hit_ms < RMH_MERGE_MS && rmh.last_hit_kind == RUMBLE_HIT_ELEMENT) {
            best_kind = RUMBLE_HIT_ELEMENT;
        } else if (act_kind == RUMBLE_HIT_GUARD) {
            best_kind = (hp_kind != RUMBLE_HIT_NONE) ? hp_kind : RUMBLE_HIT_GUARD;
        } else {
            best_kind = hp_kind > act_kind ? hp_kind : act_kind;
        }
        if (best_kind != RUMBLE_HIT_NONE) {
            rmh_hit(best_kind, drop);
        } else if (a != old) {
            float gain = 0.0f;
            int cue = rumble_hooks_action_event_cue(a, &gain);
            if (cue >= 0 && rumble_play_cue((RumbleCue)cue, gain)) rmh.st.action_events++;
        }
        if (((a != old && s->hp != 0) || (s->hp > 0 && rmh.last_hp == 0)) &&
            a != RMH_RESURGE && !rumble_hooks_action_is_death(a))
            rmh.dead = 0;
    }

    rmh.last_action = a;
    rmh.last_hp = s->hp;
    int in_dmg = (a >= RMH_DMG_NORMAL_F && a <= RMH_DMG_LAYER_CHANGE) || a == RMH_PREWALL_OUT_FORCE_DAMAGE;
    int suppress_quake_impulse = in_dmg || (rmh.now_ms - rmh.last_hit_ms < RMH_MERGE_MS);
    rmh_quake_level(s->quake, dt, suppress_quake_impulse);
    rmh_drain_sfx(!rmh_disabled());
    if (rmh.low_hp_enabled && !rmh.dead && !in_dmg && !rmh_action_mutes_low_hp(a) &&
        (rmh.now_ms - rmh.last_hit_ms >= RMH_LOW_HP_POST_HIT_MS) &&
        rumble_hooks_is_low_hp(s->hp, s->max_hp) &&
        (rmh.now_ms - rmh.last_low_hp_ms >= RMH_LOW_HP_INTERVAL_MS)) {
        if (rumble_play_cue(RUMBLE_CUE_LOW_HP, 1.0f)) {
            rmh.last_low_hp_ms = rmh.now_ms;
            rmh.st.low_hp_pulses++;
        }
    }
}

int rumble_hooks_read_game(RumbleHooksSample *o) {
    o->valid = 0;
    o->action = -1;
    o->hp = -1;
    o->quake = -1.0f;
    o->max_hp = -1;
    if (data_0070FB60) {
        const uint8_t *rp = rmh_guest_ptr(data_0070FB60, RMH_ACT_OFS + 4u);
        uint32_t act = 0;
        if (rp) memcpy(&act, rp + RMH_ACT_OFS, 4);
        const uint8_t *ap = rmh_guest_ptr(act, RMH_ACT_ID_OFS + 2u);
        if (ap) {
            int16_t id = 0;
            memcpy(&id, ap + RMH_ACT_ID_OFS, 2);
            if (id >= 0 && id < RMH_ACTION_COUNT) o->valid = 1, o->action = id;
        }
    }
    if (o->valid) {
        int hp = albw_rumble_player_hp();
        o->hp = hp >= 0 ? hp : -1;
        o->max_hp = albw_rumble_player_max_hp();
    }
    float (*probe)(void) = rmh.quake_probe ? rmh.quake_probe : albw_camera_quake_level;
    {
        float q = probe();
        o->quake = q >= 0.0f ? q : -1.0f;    /* NaN -> unknown */
    }
    return o->valid;
}

void rumble_hooks_tick(float real_dt_ms) {
    if (rmh_disabled()) {
        rmh_drain_sfx(0);
        return;
    }
    RumbleHooksSample s;
    rumble_hooks_read_game(&s);
    rumble_hooks_observe(&s, real_dt_ms);
}
