/* PICA200 command-list processor.
 * A list is a sequence of {u32 param, u32 header} pairs. header: bits 0-15 register id, 16-19 byte-enable mask,
 * 20-27 number of extra params that follow, bit 31 = extra params go to consecutive registers (else same register).
 * The list is padded so every command starts 8-byte aligned. Draws are triggered by writes to 0x22E (DrawArrays)
 * and 0x22F (DrawElements). Upload ports and draws are handed to the software pipeline in pica_sw.c. */
#include "pica_int.h"
#include "frame_interp.h"
#include "state.h"
#include "albw/albw.h"
#include <math.h>
#include <stdio.h>
#include <pthread.h>
#include <stdlib.h>
#include <time.h>
#include <string.h>

#define PICA_REG_COUNT 0x300
uint32_t pica_regs[PICA_REG_COUNT];

#define regs pica_regs
void pica_sw_write(uint32_t id, uint32_t v);
void pica_sw_draw(int indexed);
void pica_sw_imm_flush(void);
void pica_sw_uniforms(const void *words, uint32_t n);
static uint32_t n_lists, n_draws;
static pthread_mutex_t P = PTHREAD_MUTEX_INITIALIZER;

static FILE *dump_f; static long dump_list = -1;

/* PWR_ALBW_ORDER=<after s>[,<transfers>] (a test): from that run time on, the draws (runs of them by target and size) and
   the display transfers, for that many transfers (default 9) */
static int order_left = -2; static double order_at, order_t0;
static uint32_t order_fb, order_dims, order_run;
static int order_on(void) {
    if (order_left == -2) { const char *e = getenv("PWR_ALBW_ORDER"); order_left = -1;
        if (e) { order_at = atof(e); const char *c = strchr(e, ','); order_left = c ? atoi(c + 1) : 9; struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); order_t0 = ts.tv_sec + ts.tv_nsec * 1e-9; } }
    if (order_left <= 0) return 0;
    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec + ts.tv_nsec * 1e-9 - order_t0 >= order_at;
}
static void order_flush(void) {
    if (order_run) fprintf(stderr, "order: %u draws into %08x %ux%u\n", order_run, order_fb, order_dims & 0x7ff, ((order_dims >> 12) & 0x3ff) + 1);
    order_run = 0;
}
/* Super Mario 3D Land draws both eyes of the top screen every frame, whatever the 3D slider says (its transfers: the
   left eye's, the right eye's, then the touch screen's): the right eye's draws are left out when no stereoscopic 3D is
   shown (video_stereo), about 40% of the GX thread's work a frame. From the first top transfer after the touch screen's
   to the next transfer, draws with the top screen's viewport (240 x 400) are left out; one with the touch screen's
   (240 x 320) ends it (a scene drawing one eye). The register writes go on as the game sends them. PWR_BOTH_EYES=1 draws
   both (A/B). */
static int right_eye_skip;
/* Which eye a picture of the top screen is, and where a frame ends. At 60 FPS each frame of A Link Between Worlds sends
   the left eye, the right eye and the touch screen. When it falls behind (a phone; here held to one processor thread) it
   leaves the touch screen out of every other frame: left, right, left, right, touch. The eyes were told by the touch
   screen alone (the first top picture after it the left one), so each frame without it had its left eye taken for a right
   one: the touch screen's menus, the title's prompt and the rupees were not drawn into it, and showed in every other
   picture only (issue #6, "menus flicker like crazy", 2026-12-12); its right eye was drawn though nothing shows it; and
   frame interpolation never had it. The eye is told by the framebuffer the picture goes to now (gsp.c gsp_eye_of; before
   the game has shown that one, by turns), and a frame also ends where the next one's draws begin right after the right
   eye (top_frame_begins). PWR_EYES_BY_TOUCH=1: as before (A/B). */
int g_pica_top_eye = -1;        /* the transfer being run: 0 the left eye's, 1 the right one's, -1 not the top screen's */
static int top_eye_last = 1;    /* the last top picture's eye (1 at the touch screen's: a left one comes next) */
static int one_eye;             /* the game draws only the left eye (a picture of it with no right one after it) */
static int after_right;         /* the right eye was sent out: the touch screen's draws come next, or a new frame's */
static int left_eye_next = 1;   /* the draws now are a left eye's */
unsigned g_frames_no_touch;     /* frames without the touch screen's (main.c: the log's) */
static int eyes_by_touch(void) { static int v = -1; if (v < 0) v = getenv("PWR_EYES_BY_TOUCH") != NULL; return v; }
void pica_top_eye(uint32_t out, uint32_t out_dim) {   /* gsp.c: before each display transfer the game sends */
    const uint32_t w = out_dim & 0xffff, h = out_dim >> 16;
    extern int gsp_eye_of(uint32_t addr);
    g_pica_top_eye = -1;
    if (w != 240) return;
    if (h == 320) { if (!top_eye_last) one_eye = 1; top_eye_last = 1; return; }
    if (h != 400) return;
    int eye = eyes_by_touch() ? !left_eye_next : gsp_eye_of(out);
    if (eye < 0) eye = left_eye_next ? 0 : !top_eye_last;
    if (eye) one_eye = 0; else if (!top_eye_last) one_eye = 1;
    top_eye_last = g_pica_top_eye = eye;
}
static int g_pica_eye_log;      /* PWR_EYE_LOG=1 (a test) */
static unsigned eye_count[2];   /* this frame's top-screen draws: drawn (the left eye), left out (the right eye's) */
unsigned long long g_right_eye_draws_skipped;
static int pica_right_eye_skip(void) {
    if (!right_eye_skip || g_fi_replaying || pica_overlay_replaying()) return 0;
    if (f24(regs[0x043]) != 200.f) { right_eye_skip = 0; return 0; }
    if (!g_right_eye_draws_skipped++) fprintf(stderr, "pica: the right eye's draws are left out (the game draws both eyes every frame; no stereoscopic 3D shown)\n");
    return 1;
}
/* gsp.c: at each display transfer the game sends (out: height << 16 | width) */
void pica_eye_transfer(uint32_t out_dim) {
    extern int video_stereo(void);
    static int both = -1; if (both < 0) both = getenv("PWR_BOTH_EYES") != NULL;
    const uint32_t h = out_dim >> 16;
    right_eye_skip = g_pica_top_eye == 0 && !one_eye && !both && !video_stereo();
    if (h == 320) { extern unsigned g_pica_ui_frame; g_pica_ui_frame++; }   /* a frame's end: its interface's groups (pica_sw.c) */
    if (h == 320) {   /* PWR_EYE_LOG=1 (a test): frames whose eyes' draw counts differ (a left eye's draw left out?) */
        static int el = -1, told; if (el < 0) g_pica_eye_log = el = getenv("PWR_EYE_LOG") != NULL;
        if (el && eye_count[1] && eye_count[0] != eye_count[1] && told++ < 200)
            fprintf(stderr, "eyes: frame with %u top draws drawn, %u left out as the right eye's\n", eye_count[0], eye_count[1]);
        eye_count[0] = eye_count[1] = 0;
    }
}
static void pica_order_draw(void);
static void pica_overlay_draw_note(int indexed);
static void pica_fade_note(int indexed);
/* the touch screen's menu being drawn again into the top screen (pica_sw.c: its draws are placed already) */
static int overlay_replaying;
int pica_overlay_replaying(void) { return overlay_replaying; }
/* The touch screen's menu drawn under the top screen's dim (2026-12-10, the user: paused over the Items or Gear screen,
   "only part of the screen dims. Like the Close button is not dimmed", "a smaller box within a box"). The game dims each
   screen with its own black quad: the top screen's over all of it, under the pause's window; the touch screen's over
   the touch screen, which the menu's replay placed where the touch screen sits (moved apart, the Items board at one
   side and the Close bar in the middle): the view darkened twice inside that box, the Close bar's part outside it not
   at all. So as the top screen comes to its dim (pica_sw.c pica_top_dim_draw), the menu is drawn there first, without
   the touch screen's own dim (ov_under), and the top screen's dim goes over the view and the menu alike, the pause's
   window over both; the replay after the frame (pica_overlay_transfer) is not made again (ov_under_done: the game's frame's
   [0], frame interpolation's picture's [1]; the pictures are made between the game's draws, and one flag for both had a
   picture's end take the game's frame's for its own: at 120 FPS the menu was gone from the pictures, and drawn after
   the game's frame, undimmed). */
static int ov_under, ov_under_done[2];
static void overlay_under_dim(int indexed);
uint32_t g_pica_list_va;   /* (a test, PWR_DRAWSTAT) the command buffer being read */
static struct { uint32_t va, dim, fmt, key; } tex_keys[64]; static int tex_keys_n;   /* tex_key: this list's */
static int jump_req = -1;   /* write_reg: the list jumps to command buffer 0 or 1 (0x23C, 0x23D) */
/* PWR_ALBW_SEQLOG=<s>: from that run time, the next 300 changes of color buffer (0x11D, its size 0x11E), each run of
   draws into one, and each DisplayTransfer (pica_overlay_transfer), in order: how the game lays out its frame (a test) */
static int seq_left = -1, seq_draws; static double seq_from, seq_t0;
static int seq_on(void) {
    if (seq_left < 0) { const char *e = getenv("PWR_ALBW_SEQLOG"); seq_left = e ? 300 : 0; seq_from = e ? atof(e) : 0;
                        struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); seq_t0 = (double)ts.tv_sec + ts.tv_nsec * 1e-9; }
    if (!seq_left || overlay_replaying || g_fi_replaying) return 0;
    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + ts.tv_nsec * 1e-9 - seq_t0 >= seq_from;
}
static void seq_flush(void) { if (seq_draws) { fprintf(stderr, "seq:   %d draws\n", seq_draws); seq_draws = 0; } }
void pica_seq_transfer(uint32_t in, uint32_t out, uint32_t in_dim, uint32_t out_dim) {
    if (!seq_on()) return;
    seq_flush(); seq_left--;
    fprintf(stderr, "seq: transfer %08x (%ux%u) -> %08x (%ux%u)\n", in, in_dim & 0xffff, in_dim >> 16, out, out_dim & 0xffff, out_dim >> 16);
}
static void top_frame_begins(void);
/* PWR_PICA_REGLOG=<hex reg>[,<hex reg>...]: log every write to those registers with the list number */
static long reglog[8]; static int reglog_n = -1;   /* -1: not looked yet */
static int rec_on;   /* (below) the touch screen's writes are being kept */
extern uint32_t pica_imm_n;   /* pica_sw.c: immediate-mode vertices waiting for their draw */
static void pica_overlay_rec(uint32_t id, uint32_t value, uint32_t mask);
static __attribute__((noinline)) void write_reg_tests(uint32_t id, uint32_t value, uint32_t mask) {
    if (reglog_n < 0) { const char *e = getenv("PWR_PICA_REGLOG"); reglog_n = 0; while (e && *e && reglog_n < 8) { char *x; reglog[reglog_n++] = strtol(e, &x, 16); e = *x ? x + 1 : x; } }
    if (dump_f) fprintf(dump_f, "%03x %08x %x\n", id, value, mask);
    for (int i = 0; i < reglog_n; i++)
        if (reglog[i] == (long)id) fprintf(stderr, "pica: list %u reg %03x = %08x mask %x (fb %08x)\n", n_lists, id, value, mask, regs[0x11D]);
}
#define RARE(x) __builtin_expect(!!(x), 0)
/* the color and depth buffers' registers and the draws: a test's log, and the top screen's frame beginning */
static __attribute__((noinline)) void write_reg_marks(uint32_t id, uint32_t value) {
    if ((id == 0x11D || id == 0x11C) && seq_on()) { seq_flush(); seq_left--; fprintf(stderr, "seq: %s = %08x (va %08x), 0x11E %08x\n", id == 0x11D ? "color" : "depth", value, pa_to_va((value & 0x0fffffffu) << 3), regs[0x11E]); }
    if ((id == 0x22E || id == 0x22F) && seq_on()) seq_draws++;
    if (after_right && (id == 0x22E || id == 0x22F) && !overlay_replaying && !g_fi_replaying) top_frame_begins();
}
static const uint32_t byte_mask[16] = {   /* a header's byte enables as bits */
    0x00000000, 0x000000ff, 0x0000ff00, 0x0000ffff, 0x00ff0000, 0x00ff00ff, 0x00ffff00, 0x00ffffff,
    0xff000000, 0xff0000ff, 0xff00ff00, 0xff00ffff, 0xffff0000, 0xffff00ff, 0xffffff00, 0xffffffff };
static __attribute__((noinline)) void write_reg_proctex(uint32_t id, uint32_t value) {
    static int seen; if (!seen) { seen = 1; fprintf(stderr, "pica: first procedural texture register write %03x = %08x, list %u\n", id, value, n_lists); }
}
/* a draw (0x22E, 0x22F): out of line, so the writes around it save no registers for it */
static __attribute__((noinline)) void write_reg_draw(uint32_t id) {
    {   /* first real use of fog / gas / stencil (none seen in the title, menus, trial flight or the first mission): say where */
        static int seen[3]; int fm = regs[0x0E0] & 7, k = fm == 5 ? 0 : fm == 7 ? 1 : (regs[0x105] & 1) && (regs[0x116] & 3) == 3 ? 2 : -1;
        if (k >= 0 && !seen[k]) { seen[k] = 1; static const char *nm[3] = { "fog", "gas (not implemented)", "stencil" };
            fprintf(stderr, "pica: first draw with %s, list %u, color buffer %08x, 0x0E0=%08x 0x105=%08x 0x106=%08x\n", nm[k], n_lists, regs[0x11D] << 3, regs[0x0E0], regs[0x105], regs[0x106]); }
        static int seen_pt;   /* texture unit 3 = procedural texture (not implemented; the game never looks up its uniforms) */
        if ((regs[0x080] & 0x400) && !seen_pt) { seen_pt = 1;
            fprintf(stderr, "pica: first draw with a procedural texture (not implemented), list %u, color buffer %08x, 0x080=%08x 0x0A8=%08x\n", n_lists, regs[0x11D] << 3, regs[0x080], regs[0x0A8]); }
    }
    /* renderer checks without a scene that uses these: PWR_TEST_FOG=1 forces fog on 3D draws (red, full at the far plane), PWR_TEST_STENCIL=1
       lets only the first fragment drawn at each pixel through (stencil == 0, increment on pass) on D24S8 targets */
    static int tfog = -1, tst; if (tfog < 0) { tfog = getenv("PWR_TEST_FOG") != NULL; tst = getenv("PWR_TEST_STENCIL") != NULL;
        /* z-buffer depth sits at 0.99+ for most of a scene: no fog up to entry 127, which ramps to full fog over depth 0.992-1 */
        if (tfog) for (int i = 0; i < 128; i++) { extern uint32_t fog_lut[128]; fog_lut[i] = 2047u << 13 | (i == 127 ? (uint32_t)-2047 & 0x1fff : 0); } }
    uint32_t s0e0 = regs[0x0E0], s0e1 = regs[0x0E1], s105 = regs[0x105], s106 = regs[0x106];
    if (tfog && (regs[0x107] & 1)) { regs[0x0E0] = (regs[0x0E0] & ~7u) | 5; regs[0x0E1] = 0x0000ff; }   /* depth-tested (3D) draws only */
    if (tst) { regs[0x105] = 1 | 2 << 4 | 0xffu << 8 | 0u << 16 | 0xffu << 24; regs[0x106] = 3u << 8; }
    pica_order_draw();
    pica_overlay_draw_note(id == 0x22F);
    pica_fade_note(id == 0x22F);
    if (pica_right_eye_skip()) { eye_count[1]++; goto skipped; }   /* the right eye, which only stereoscopic 3D shows */
    if (f24(regs[0x043]) == 200.f && !g_fi_replaying && !pica_overlay_replaying()) eye_count[0]++;
    if (!overlay_replaying && !ov_under_done[g_fi_replaying ? 1 : 0]) overlay_under_dim(id == 0x22F);
    fi_draw_pre(id == 0x22F);   /* frame interpolation: the draw's uniforms kept, or moved toward the frame before's */
    n_draws++; pica_sw_draw(id == 0x22F);
    fi_draw_post();
skipped:;
    if (tfog || tst) { regs[0x0E0] = s0e0; regs[0x0E1] = s0e1; regs[0x105] = s105; regs[0x106] = s106; }
}
/* Thousands of these run a frame (a third of the GX thread's time on a Cortex-A57), so what is seldom on costs one look */
static void write_reg(uint32_t id, uint32_t value, uint32_t mask) {
    if (RARE(g_fi_replaying)) value = fi_remap_reg(id, value);   /* frame interpolation: the shadow VRAM */
    if (RARE((id & ~1u) == 0x11C || (id & ~1u) == 0x22E)) write_reg_marks(id, value);
    if (rec_on && !overlay_replaying && !g_fi_replaying) pica_overlay_rec(id, value, mask);
    if (RARE(dump_f || reglog_n)) write_reg_tests(id, value, mask);
    if (id >= PICA_REG_COUNT) return;
    if (RARE(id - 0x0A8u < 0x10 && value)) write_reg_proctex(id, value);   /* procedural texture registers: say so the first time */
    /* immediate-mode vertices are drawn with the state they were sent under */
    if (RARE(pica_imm_n) && (id < 0x232 || id > 0x235)) pica_sw_imm_flush();
    const uint32_t m = byte_mask[mask & 15];
    regs[id] = (regs[id] & ~m) | (value & m);
    if (id >= 0x232 || (id >= 0x1C5 && id <= 0x1CF) || id == 0x0E6 || (id >= 0x0E8 && id <= 0x0EF)) pica_sw_write(id, regs[id]);
    /* any write starts the draw, whatever its value (as on the PICA and in Azahar): the game's effect library writes 0, and
       its particles (the world map's sparkle and rings as Mario jumps into a course, 2026-12-05) were never drawn */
    if (id == 0x22E || id == 0x22F) { write_reg_draw(id); return; }
    if (id == 0x23C || id == 0x23D) jump_req = (int)(id - 0x23C);   /* a jump to command buffer 0 or 1 (pica_run_buf) */
}

/* The depth range of a draw (pica_vk.c, pica_gl.c: 0 to 1 unless changed here). A neighbouring area's terrain
   (albw/neighbours.cpp: its vertices in its block) goes behind whatever the game draws itself, its depth range drawn
   toward the far end by a quarter (the far end as the game's depth test has it: 0 for "greater", 1 for "less"), so where
   both draw (the strips the game's own area reaches past its square, its low-detail copies of the areas around) the game's
   pixels stay. Such a draw is told by any of its vertex buffers or textures: a mesh can take some of its attributes from a
   buffer of the game's own. Frame interpolation's pictures draw from copies of the buffers: looked for where the game's
   list has them (fi_draw_buffers). A piece with the game's own textures was not known by its copies, and lay over the
   game's ground in every picture between, a pale square on the path by the weathervane below Link's house above 60 FPS;
   OpenGL had none of this, and the square always (2026-12-12). */
void pica_neighbour_depth(float range[2]) {
    extern int albw_neighbour_draw(uint32_t va);
    extern const uint32_t *fi_draw_buffers(void);
    const uint32_t *const fb = fi_draw_buffers(), b200 = fb ? fb[0] : regs[0x200];
    uint32_t va = 0;
    for (int l = 0; l < 12 && !va; l++) {
        const uint32_t off = fb ? fb[2 + l] : regs[0x203 + 3 * l];
        if (!(regs[0x205 + 3 * l] >> 16 & 0xff) && !off) continue;   /* (a loader with nothing) */
        const uint32_t a = pa_to_va(((b200 & 0x1fffffffu) << 3) + off);
        if (a && albw_neighbour_draw(a)) va = a;
    }
    const int kind = va ? albw_neighbour_draw(va) : 0, trees = kind == 2;   /* (a tree by the border leans over it) */
    static const uint16_t treg[3] = { 0x085, 0x095, 0x09D };
    for (int u = 0; u < 3 && !va; u++) if (regs[0x080] >> u & 1) { const uint32_t a = pa_to_va(regs[treg[u]] << 3); if (a && albw_neighbour_draw(a)) va = a; }
    {   /* PWR_ALBW_NEIGHBOUR_DRAWLOG=1: each second, the draws from the block by their depth test (a test) */
        static int dl = -1; static unsigned nb[9], other; static double last;
        if (dl < 0) dl = getenv("PWR_ALBW_NEIGHBOUR_DRAWLOG") != NULL;
        if (dl) {
            if (va) nb[(regs[0x107] & 1) ? (regs[0x107] >> 4 & 7) : 8]++; else other++;
            struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); const double now = ts.tv_sec + ts.tv_nsec * 1e-9;
            if (now - last > 1.) { last = now; fprintf(stderr, "nbdraw: block draws by depth func: never %u always %u eq %u ne %u lt %u le %u gt %u ge %u, no test %u; others %u\n",
                                                       nb[0], nb[1], nb[2], nb[3], nb[4], nb[5], nb[6], nb[7], nb[8], other); memset(nb, 0, sizeof nb); other = 0; }
        }
    }
    if (!va || !(regs[0x107] & 1)) return;
    static float push = -1.f; if (push < 0.f) { const char *e = getenv("PWR_ALBW_NEIGHBOUR_PUSH"); push = e ? (float)atof(e) : .25f; }
    static float far_push = -1.f; if (far_push < 0.f) { const char *e = getenv("PWR_ALBW_NEIGHBOUR_FAR"); far_push = e ? (float)atof(e) : .8f; }
    const int deep = kind == 3 || albw_neighbour_draw(va) == 3;   /* (behind Death Mountain's canyon, still before the sky) */
    const float by = deep ? far_push : trees ? .004f : push;   /* trees: where they stand, but for a hair (the game's own tree may stand at the very same place: the two showed in stripes) */
    const uint32_t fn = regs[0x107] >> 4 & 7;
    if (fn == 6 || fn == 7) range[1] = 1.f - by;   /* greater: the far end is 0 */
    else if (fn == 4 || fn == 5) range[0] = by;    /* less: the far end is 1 */
}

/* buf holds the list's bytes: guest memory, or the copy gsp.c took when the game queued the list */
void pica_run_buf(const uint8_t *buf, uint32_t va, uint32_t size) {
    #define LW(a) ({ uint32_t w_; memcpy(&w_, buf + ((a) - va), 4); w_; })
    pthread_mutex_lock(&P);
    n_lists++; tex_keys_n = 0;
    { static int ll = -1; if (ll < 0) ll = getenv("PWR_PICA_LISTLOG") != NULL;   /* PWR_PICA_LISTLOG=1: address/size of every list */
      if (ll) fprintf(stderr, "pica: run list %u va %08x size %x\n", n_lists, va, size); }
    if (dump_list < 0) { const char *e = getenv("PWR_PICA_DUMP"); dump_list = e ? atol(e) : 0; }   /* dump list #N's writes */
    if (dump_list > 0 && (long)n_lists == dump_list) dump_f = fopen("pica_dump.txt", "w");
    {   /* PWR_PICA_DUMP_AT=<seconds>: dump the first list after that much run time */
        static double at = -1, t0; struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); double now = ts.tv_sec + ts.tv_nsec * 1e-9;
        if (at < 0) { const char *e = getenv("PWR_PICA_DUMP_AT"); at = e ? atof(e) : 0; t0 = now; }
        if (at > 0 && now - t0 >= at) { at = 0; dump_f = fopen("pica_dump.txt", "w"); fprintf(stderr, "pica: dumping list %u\n", n_lists); }
    }
    {   /* PWR_PICA_DUMP_FB=<lo va>-<hi va>: dump every list that sets a color buffer in that range (at most 16) */
        static long lo = -2, hi; static int nd;
        if (lo == -2) { const char *e = getenv("PWR_PICA_DUMP_FB"); lo = -1; if (e) { lo = strtol(e, NULL, 16); const char *d = strchr(e, '-'); hi = d ? strtol(d + 1, NULL, 16) : lo + 1; } }
        for (uint32_t q = va; lo >= 0 && !dump_f && nd < 16 && q + 8 <= va + size; ) {
            uint32_t h = LW(q + 4), x = (h >> 20) & 0xff, cs = h >> 31, id = h & 0xffff;
            for (uint32_t i = 0; i <= x; i++) {
                uint32_t r = cs ? id + i : id, v = i ? LW(q + 4 + 4 * i) : LW(q);
                long cb = r == 0x11D ? (long)pa_to_va((v & 0x0fffffff) << 3) : -1;
                if (cb >= lo && cb < hi) { char fn[64]; snprintf(fn, sizeof fn, "pica_dump_fb_%u.txt", n_lists); dump_f = fopen(fn, "w"); nd++;
                    fprintf(dump_f, "# at start: 2ba %08x 11e %08x 11d %08x 1c5..: lists before %u\n", regs[0x2BA], regs[0x11E], regs[0x11D], n_lists);
                    fprintf(stderr, "pica: dumping list %u (color buffer %08lx)\n", n_lists, (unsigned long)cb); break; }
            }
            q += 8 + 4 * x + ((x & 1) ? 4 : 0);
        }
    }
    uint32_t p = va, end = va + size, jumps = 0; g_pica_list_va = va;
    jump_req = -1;
    while (p + 8 <= end) {
        uint32_t param = LW(p), hdr = LW(p + 4);
        uint32_t id = hdr & 0xffff, mask = (hdr >> 16) & 15, extra = (hdr >> 20) & 0xff, consec = hdr >> 31;
        if (extra && !consec && id - 0x2C1u < 8 && mask == 15 && !g_fi_replaying && !dump_f && !reglog_n && !pica_imm_n) {
            /* a run of float uniform words to one port: what write_reg does with each, without asking again every time */
            const uint8_t *more = buf + (p + 8 - va);
            if (rec_on && !overlay_replaying) { pica_overlay_rec(id, param, mask); for (uint32_t i = 0; i < extra; i++) { uint32_t w; memcpy(&w, more + 4 * i, 4); pica_overlay_rec(id, w, mask); } }
            pica_sw_uniforms(&param, 1); pica_sw_uniforms(more, extra);
            memcpy(&regs[id], more + 4 * (extra - 1), 4);
            p += 8 + 4 * extra + (extra & 1 ? 4 : 0);
            continue;
        }
        write_reg(id, param, mask);
        p += 8;
        for (uint32_t i = 0; i < extra && jump_req < 0; i++, p += 4) write_reg(consec ? id + 1 + i : id, LW(p), mask);
        if (extra & 1) p += 4;   /* keep 8-byte alignment */
        if (jump_req >= 0) {   /* the list goes on in command buffer 0 or 1 (its address and size in 8-byte units: 0x23A/0x23B,
                                  0x238/0x239); the rest of this one is left, as on the PICA. Read from guest memory as it is now
                                  (from recomp-force: Federation Force chains its lists so, and Super Mario 3D Land its 3D scenes). */
            const int b = jump_req; jump_req = -1;
            const uint32_t to = pa_to_va((regs[0x23A + b] & 0x1fffffffu) << 3), n = (regs[0x238 + b] & 0x1fffffu) << 3;
            if (!to || !n || ++jumps > 4096) {
                static int told; if (told++ < 5) fprintf(stderr, "pica: list %u: a jump to %08x (%u bytes) not taken\n", n_lists, to, n);
                break;
            }
            { static int jl = -1; if (jl < 0) jl = getenv("PWR_PICA_LISTLOG") != NULL; if (jl) fprintf(stderr, "pica: list %u jumps to %08x size %x\n", n_lists, to, n); }   /* (a test) */
            {   /* (a test) PWR_PICA_DUMP_JUMP=<hex lo>-<hex hi>,<seconds>[,<lists>]: from then on, each jump into that range
                   and the rest of its list written to pica_dump_jump_<list>.txt (default 4 lists) */
                static long jlo = -2, jhi; static double jat, jt0; static int jleft = 4;
                if (jlo == -2) { const char *e = getenv("PWR_PICA_DUMP_JUMP"); jlo = -1;
                    if (e) { char *x; jlo = strtol(e, &x, 16); jhi = *x == '-' ? strtol(x + 1, &x, 16) : jlo + 1; if (*x == ',') jat = strtod(x + 1, &x); if (*x == ',') jleft = atoi(x + 1);
                             struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); jt0 = ts.tv_sec + ts.tv_nsec * 1e-9; } }
                if (jlo >= 0 && jleft > 0 && (long)to >= jlo && (long)to < jhi) {
                    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
                    if (ts.tv_sec + ts.tv_nsec * 1e-9 - jt0 >= jat) {
                        if (!dump_f) { char fn[64]; snprintf(fn, sizeof fn, "pica_dump_jump_%u.txt", n_lists); dump_f = fopen(fn, "w"); jleft--; }
                    }
                }
                if (dump_f) fprintf(dump_f, "# jump to %08x size %x\n", to, n);
            }
            {   /* (frame interpolation: a frame's jumps kept as it is recorded, its runs again jump to those copies) */
                extern const uint8_t *fi_jump_bytes(uint32_t va, uint32_t n); extern void fi_note_jump(uint32_t va, uint32_t n);
                const uint8_t *kept = g_fi_replaying ? fi_jump_bytes(to, n) : NULL;
                if (!g_fi_replaying) fi_note_jump(to, n);
                buf = kept ? kept : g_mem + to;
            }
            va = to; p = to; end = to + n; g_pica_list_va = to;
        }
    }
    pica_sw_imm_flush();
    if (pica_vk_enabled()) pica_vk_flush();
    if (dump_f) { fclose(dump_f); dump_f = NULL; }
    pthread_mutex_unlock(&P);
    #undef LW
}

void pica_run(uint32_t va, uint32_t size) { pica_run_buf(g_mem + va, va, size); }
void pica_run_buf_timed(const uint8_t *buf, uint32_t va, uint32_t size) {
    extern unsigned long long g_prof_list_ns; extern uint64_t prof_ns(void);
    uint64_t t0 = prof_ns(); pica_run_buf(buf, va, size); g_prof_list_ns += prof_ns() - t0;
}

void pica_stats(uint32_t *lists, uint32_t *draws) { *lists = n_lists; *draws = n_draws; }

/* pica_int.h pica_logic_cmask: a logic op the renderers draw as Copy (once each) */
void pica_logic_op_unsupported(uint32_t op) {
    static uint32_t told;
    if (op < 16 && !(told >> op & 1)) { told |= 1u << op; fprintf(stderr, "pica: logic op %u drawn as Copy\n", op); }
}

static void pica_order_draw(void) {
    if (!order_on()) return;
    const uint32_t fb = pa_to_va((regs[0x11D] & 0x0fffffffu) << 3), dims = regs[0x11E];
    if (fb != order_fb || dims != order_dims) { order_flush(); order_fb = fb; order_dims = dims; }
    order_run++;
}
/* gsp.c: each display transfer, before it runs */
void pica_order_transfer(uint32_t in, uint32_t out, uint32_t in_dim, uint32_t out_dim) {
    pthread_mutex_lock(&P);
    if (order_on()) {
        order_flush();
        fprintf(stderr, "order: transfer %08x %ux%u -> %08x %ux%u\n", in, in_dim & 0xffff, in_dim >> 16, out, out_dim & 0xffff, out_dim >> 16);
        order_left--;
    }
    pthread_mutex_unlock(&P);
}

/* float -> float24 (1.7.16, as f24 reads it) */
static uint32_t to_f24(float f) {
    uint32_t b; memcpy(&b, &f, 4);
    uint32_t sign = b >> 31, e = (b >> 23) & 0xff, m = (b >> 7) & 0xffff;
    if (e == 0 || (int)e - 64 <= 0) return sign << 23;
    if ((int)e - 64 >= 0x7f) return sign << 23 | 0x7fu << 16;
    return sign << 23 | (e - 64) << 16 | m;
}

/* ---- the touch screen's menus on the top screen, by the game's own draws ----
   Super Mario 3D Land draws each frame's two eyes of the top screen into one color buffer (240 x 400, VRAM), each sent to
   its framebuffer by a DisplayTransfer, then the touch screen into the last 320 lines of the same buffer, sent out by a
   transfer of 240 x 320 (its input 80 lines in). Its menus there (the first start's notices, the title's prompt, the
   file select, dialogs) exist only there, and the touch screen is never shown: the register writes of its draws (from the
   last top-screen transfer to its own) are kept, and while screen.cpp wants a menu (albw_overlay_wanted), drawn again by the
   same draws, with the game's textures and text at the renderer's resolution, into the top screen's buffer just before
   its next (left eye's) transfer: each placed by its viewport and scissor (scaled about the screen's middle, at its own
   shape in the view's aspect), over a dimmed picture of the game. A draw across the whole touch screen (its backdrop) is
   left out (pica_overlay_skip). The PICA state is put back afterwards (pica_state_save / pica_state_load), so the game's
   next lists find it as they left it. One frame late: the touch screen is drawn after the top screen. Nothing of the touch
   screen's picture (its pixels or its framebuffer) is ever shown. */
typedef struct { uint16_t id; uint8_t mask; uint32_t value; } RecWrite;
static RecWrite *rec_cur, *rec_ready;
static size_t rec_n, rec_cap, rec_ready_n, rec_ready_cap;
static unsigned rec_ready_gen;   /* the touch screen's frames kept so far (hud_replay looks at each once) */
static int rec_on, rec_draws, rec_ready_draws;
static int touch_area; static uint32_t touch_used;   /* the touch screen's buffer copies (rec_draw): the area the frame being
                                                       recorded copies into, bytes taken */
static uint32_t rec_base_rows, rec_ready_base_rows;   /* the touch screen's first line in the buffer (80) */
static uint32_t top_fb[5], top_fb_ok;                  /* the top screen's 0x116, 0x117, 0x11C, 0x11D, 0x11E at its last draw */
/* Stereoscopic 3D (#4; 3DNewLand #8): the right eye's 0x116... as top_fb, from its draws (those between the left eye's
   transfer and its own). What is drawn into the left eye from the touch screen (the menus, the map, the rupees) is drawn
   into the right one too, or it showed in one eye only. */
static uint32_t top_fb_r[5]; static int top_fb_r_ok, right_eye_next;
static int overlay_shown_left;   /* this frame's left eye got the touch screen's menu */
static int ov_right_eye;         /* overlay_replay into the right eye: reported for the left one already */
static float ov_sx = 1.f, ov_sy = 1.f, ov_x0, ov_y0;   /* the placement in use while replaying */
static __attribute__((noinline)) int rec_grow(void);
static inline void rec_push(uint32_t id, uint32_t value, uint32_t mask) {
    if (RARE(rec_n == rec_cap) && !rec_grow()) return;
    rec_cur[rec_n++] = (RecWrite){ (uint16_t)id, (uint8_t)mask, value };
}
static int rec_grow(void) {
    {
        size_t cap = rec_cap ? rec_cap * 2 : 16384;
        if (cap > (1u << 22)) { rec_on = 0; return 0; }   /* far more than a menu draws */
        RecWrite *p = realloc(rec_cur, cap * sizeof *p); if (!p) { rec_on = 0; return 0; }
        rec_cur = p; rec_cap = cap;
    }
    return 1;
}
/* The touch screen's frame told by its textures: each draw's texture 0 (its first level's bytes, size and format) as a
   key (FNV-1a), the frame's keys kept (at most 64); screen.cpp decides from them which screen it is (albw_overlay_frame).
   Content, not addresses: the same for every player and session. PWR_ALBW_OVSIG=1 logs a frame's keys when they change. */
static uint32_t sig_cur[64], sig_ready[64]; static int sig_cur_n, sig_ready_n;
static int sig_covered;   /* the touch screen's last draw is a solid black over all of it: nothing drawn there shows */
static uint32_t tex_key(void) {
    if (!(regs[0x080] & 1)) return 0;
    static const uint8_t bits[16] = { 32, 24, 16, 16, 16, 16, 16, 8, 8, 8, 4, 4, 4, 8, 0, 0 };
    const uint32_t dim = regs[0x082], w = dim >> 16 & 0x7ff, h = dim & 0x7ff, fmt = regs[0x08E] & 15;
    uint32_t size = w * h * bits[fmt] / 8;
    if (!size) return 0;
    if (size > 0x10000u) size = 0x10000u;
    const uint32_t va = pa_to_va((regs[0x085] & 0x0fffffffu) << 3);
    if (!va || va < 0x00100000u) return 0;
    /* (once for each texture in a command list, not for each draw with it: the GPU reads it during the list, so the game
       leaves it alone; pica_run_buf and pica_overlay_transfer forget them) */
    for (int i = 0; i < tex_keys_n; i++) if (tex_keys[i].va == va && tex_keys[i].dim == dim && tex_keys[i].fmt == fmt) return tex_keys[i].key;
    uint32_t hsh = 2166136261u ^ (w << 20 | h << 8 | fmt);
    const uint8_t *p = g_mem + va;
    for (uint32_t i = 0; i < size; i += 4) { uint32_t v; memcpy(&v, p + i, 4); hsh = (hsh ^ v) * 16777619u; }
    if (!hsh) hsh = 1;
    if (tex_keys_n < (int)(sizeof tex_keys / sizeof *tex_keys)) { tex_keys[tex_keys_n].va = va; tex_keys[tex_keys_n].dim = dim; tex_keys[tex_keys_n].fmt = fmt; tex_keys[tex_keys_n++].key = hsh; }
    return hsh;
}
uint32_t pica_tex_key(void) { return tex_key(); }   /* (pica_sw.c: the top screen's draws left out by their texture) */
/* How far the game has faded the top screen out: the plain black sheet it lays over both screens as it leaves an area (a draw
   without a texture over all of the screen, its vertices' alpha the fade), 0 without one. The last whole picture's
   (pica_fade: albw/neighbours.cpp, the land round the area stays until the fade hides it). */
static volatile float fade_shown; static float fade_now;
static void pica_fade_note(int indexed) {
    extern float pica_fade_draw(int indexed);
    if (overlay_replaying || g_fi_replaying || (regs[0x080] & 7) || regs[0x228] != 6 || f24(regs[0x043]) != 200.f) return;
    const float a = pica_fade_draw(indexed);
    if (a > fade_now) fade_now = a;
}
float pica_fade(void) { return fade_shown; }
static void pica_overlay_draw_note(int indexed) {
    if (overlay_replaying || g_fi_replaying) return;
    if (rec_on) {
        const uint32_t k = tex_key();
        extern int pica_touch_cover_draw(int indexed);
        if (k == 0xdc38d7a7u) { if (pica_touch_cover_draw(indexed)) sig_covered = 1; }   /* (a dim after it changes nothing) */
        else if (k) sig_covered = 0;   /* (nor a draw without a texture: the plain black sheet the game fades both screens with) */
        int seen = 0;
        for (int i = 0; i < sig_cur_n; i++) seen |= sig_cur[i] == k;
        if (k && !seen && sig_cur_n < 64) sig_cur[sig_cur_n++] = k;
    }
    const uint32_t fh = ((regs[0x11E] >> 12) & 0x3ff) + 1, fw = regs[0x11E] & 0x7ff;
    if (fw == 240 && fh == 400 && !rec_on) { top_fb[0] = regs[0x116]; top_fb[1] = regs[0x117]; top_fb[2] = regs[0x11C]; top_fb[3] = regs[0x11D]; top_fb[4] = regs[0x11E]; top_fb_ok = 1; }
    if (fw == 240 && fh == 400 && rec_on && right_eye_next) { top_fb_r[0] = regs[0x116]; top_fb_r[1] = regs[0x117]; top_fb_r[2] = regs[0x11C]; top_fb_r[3] = regs[0x11D]; top_fb_r[4] = regs[0x11E]; top_fb_r_ok = 1; }
    if (rec_on) rec_draws++;
}
/* the touch screen's viewport and scissor registers placed in the top screen: scaled by ov_sx across the 240 and ov_sy
   along the 400 and offset by (ov_x0, ov_y0). (Its viewport starts at 0: the PICA's buffers run bottom-up, so its 320
   lines are the buffer's last, where the transfer reads them.) */
static uint32_t overlay_reg(uint32_t id, uint32_t v) {
    switch (id) {
    case 0x041: return to_f24(f24(v) * ov_sx);
    case 0x043: return to_f24(f24(v) * ov_sy);
    case 0x068: case 0x066: case 0x067: {
        int x = (int)(v & 0x3ff), y = (int)(v >> 16 & 0x3ff);
        if (id == 0x068) { if (x & 0x200) x -= 0x400; if (y & 0x200) y -= 0x400; }
        x = (int)lroundf(ov_x0 + (float)x * ov_sx); y = (int)lroundf(ov_y0 + (float)y * ov_sy);
        if (id != 0x068) { if (x < 0) x = 0; if (y < 0) y = 0; if (x > 0x3ff) x = 0x3ff; if (y > 0x3ff) y = 0x3ff; }
        return (v & ~0x03ff03ffu) | ((uint32_t)y & 0x3ff) << 16 | ((uint32_t)x & 0x3ff);
    }
    default: return v;
    }
}
/* four f24 components in the attribute port's three words (as pica_sw.c's unpack_f24x4 reads them) */
static void put_f24x4(float x, float y, float z, float w) {
    const uint32_t X = to_f24(x), Y = to_f24(y), Z = to_f24(z), W = to_f24(w);
    write_reg(0x233, W << 8 | Z >> 16, 0xf);
    write_reg(0x234, (Z & 0xffff) << 16 | Y >> 8, 0xf);
    write_reg(0x235, (Y & 0xff) << 24 | X, 0xf);
}
/* A rectangle of one color blended over the top screen (r: x0, y0, x1, y1 in its color buffer, 240 x 400): a shader of two
   moves at the end of the program memory, immediate-mode vertices, the primary color through the combiner, alpha
   blending, no textures, depth or culling (recomp-force's overlay card) */
static void overlay_tris(const float *xy, int n, const float c[4]);
static void overlay_tris_rgba(const float *xy, int n, const float *c, int per_vertex);
static void overlay_card(const float r[4], const float c[4]) {
    if (!(c[3] > 0.f) || r[2] <= r[0] || r[3] <= r[1]) return;
    const float x0 = r[0] / 120.f - 1.f, y0 = r[1] / 200.f - 1.f, x1 = r[2] / 120.f - 1.f, y1 = r[3] / 200.f - 1.f;
    const float xy[12] = { x0, y0, x1, y0, x1, y1, x0, y0, x1, y1, x0, y1 };
    overlay_tris(xy, 6, c);
}
/* triangles (n vertices, a list; xy: clip x across the 240, y along the 400) of one color, as overlay_card's */
static void overlay_tris(const float *xy, int n, const float c[4]) { overlay_tris_rgba(xy, n, c, 0); }
/* ...or each vertex its own color (c: four a vertex, blended between them) */
static void overlay_tris_rgba(const float *xy, int n, const float *c, int per_vertex) {
    if ((!per_vertex && !(c[3] > 0.f)) || n < 3) return;
    static const uint32_t prog[3] = { 0x4C00007Fu,    /* mov o0, v0 */
                                      0x4C20107Fu,    /* mov o1, v1 */
                                      0x88000000u };  /* end */
    write_reg(0x2CB, 4090, 0xf); for (int i = 0; i < 3; i++) write_reg(0x2CC, prog[i], 0xf);
    write_reg(0x2D5, 127, 0xf); write_reg(0x2D6, 0x0006C36Fu, 0xf);
    write_reg(0x2BA, 0x7FFF0000u | 4090, 0xf);
    write_reg(0x2B9, 0xA0000001u, 0xf); write_reg(0x2BB, 0x76543210u, 0xf); write_reg(0x2BC, 0xFEDCBA98u, 0xf);
    write_reg(0x242, 1, 0xf); write_reg(0x201, 0xFFu, 0xf); write_reg(0x202, 0x10000000u, 0xf);
    write_reg(0x04F, 2, 0xf); write_reg(0x050, 0x03020100u, 0xf); write_reg(0x051, 0x0B0A0908u, 0xf);
    for (uint32_t i = 0x052; i <= 0x056; i++) write_reg(i, 0x1F1F1F1Fu, 0xf);
    write_reg(0x2BD, 3, 0xf); write_reg(0x229, 0, 0xf);
    write_reg(0x041, to_f24(120.f), 0xf); write_reg(0x043, to_f24(200.f), 0xf); write_reg(0x068, 0, 0xf); write_reg(0x065, 0, 0xf);
    write_reg(0x04D, to_f24(-1.f), 0xf); write_reg(0x04E, 0, 0xf);
    write_reg(0x040, 0, 0xf); write_reg(0x080, 0, 0xf); write_reg(0x08F, 0, 0xf); write_reg(0x0E0, 0, 0xf);
    static const uint16_t tev[6] = { 0xC0, 0xC8, 0xD0, 0xD8, 0xF0, 0xF8 };
    for (int t = 0; t < 6; t++) {   /* stage 0: the primary color; the others pass it on */
        write_reg(tev[t], t ? 0x000F000Fu : 0, 0xf); write_reg(tev[t] + 1, 0, 0xf); write_reg(tev[t] + 2, 0, 0xf);
        write_reg(tev[t] + 3, 0, 0xf); write_reg(tev[t] + 4, 0, 0xf);
    }
    write_reg(0x100, 0x00E40100u, 0xf); write_reg(0x101, 0x01760000u, 0xf);   /* src alpha, 1 - src alpha */
    write_reg(0x104, 0, 0xf); write_reg(0x105, 0, 0xf); write_reg(0x107, 0x00000F00u, 0xf);
    write_reg(0x112, 0xF, 0xf); write_reg(0x113, 0xF, 0xf); write_reg(0x114, 0, 0xf); write_reg(0x115, 0, 0xf);
    write_reg(0x25E, regs[0x25E] & ~0x300u, 0xf);   /* a triangle list */
    write_reg(0x232, 0xF, 0xf);
    for (int i = 0; i < n; i++) {
        const float *v = per_vertex ? c + 4 * i : c;
        put_f24x4(xy[2 * i], xy[2 * i + 1], 0.f, 1.f); put_f24x4(v[0], v[1], v[2], v[3]);
    }
    write_reg(0x245, 1, 0xf);   /* back to configuration: the vertices are drawn */
    write_reg(0x245, 0, 0xf);
}
/* The top screen's depth buffer cleared before the course's HUD from the touch screen is drawn into it (just before the
   left eye's transfer, the course finished): a quad over the whole screen with the depth test always passing, depth
   written (0.999 with the game's mapping, scale -1 and offset 0: just inside its clear of 1.0) and no color (overlay_card's
   shader). The HUD's draws then test depth as their lists set them, as on the touch screen, whose own buffer the game
   cleared: the stocked item is a model (a fire flower's head, petals, face and leaves), drawn without the test its head's
   back showed over its face (2026-12-06, the user's clip at 6:59), and against the course it could sink behind it. */
static void hud_depth_reset(void) {
    static const uint32_t prog[3] = { 0x4C00007Fu, 0x4C20107Fu, 0x88000000u };   /* (overlay_card's: mov o0, v0; mov o1, v1) */
    write_reg(0x2CB, 4090, 0xf); for (int i = 0; i < 3; i++) write_reg(0x2CC, prog[i], 0xf);
    write_reg(0x2D5, 127, 0xf); write_reg(0x2D6, 0x0006C36Fu, 0xf);
    write_reg(0x2BA, 0x7FFF0000u | 4090, 0xf);
    write_reg(0x2B9, 0xA0000001u, 0xf); write_reg(0x2BB, 0x76543210u, 0xf); write_reg(0x2BC, 0xFEDCBA98u, 0xf);
    write_reg(0x242, 1, 0xf); write_reg(0x201, 0xFFu, 0xf); write_reg(0x202, 0x10000000u, 0xf);
    write_reg(0x04F, 2, 0xf); write_reg(0x050, 0x03020100u, 0xf); write_reg(0x051, 0x0B0A0908u, 0xf);
    for (uint32_t i = 0x052; i <= 0x056; i++) write_reg(i, 0x1F1F1F1Fu, 0xf);
    write_reg(0x2BD, 3, 0xf); write_reg(0x229, 0, 0xf);
    write_reg(0x041, to_f24(120.f), 0xf); write_reg(0x043, to_f24(200.f), 0xf); write_reg(0x068, 0, 0xf); write_reg(0x065, 0, 0xf);
    write_reg(0x04D, to_f24(-1.f), 0xf); write_reg(0x04E, 0, 0xf); write_reg(0x06D, regs[0x06D] | 1u, 0xf);
    write_reg(0x040, 0, 0xf); write_reg(0x080, 0, 0xf); write_reg(0x08F, 0, 0xf); write_reg(0x0E0, 0, 0xf);
    write_reg(0x100, 0x00E40000u, 0xf); write_reg(0x104, 0, 0xf); write_reg(0x105, 0, 0xf);
    write_reg(0x107, 0x00001011u, 0xf);   /* depth test on, always passing, depth written, no color */
    write_reg(0x112, 0, 0xf); write_reg(0x113, 0, 0xf); write_reg(0x114, 3, 0xf); write_reg(0x115, 3, 0xf);
    write_reg(0x25E, regs[0x25E] & ~0x300u, 0xf);
    static const float vx[6] = { -1.f, 1.f, 1.f, -1.f, 1.f, -1.f }, vy[6] = { -1.f, -1.f, 1.f, -1.f, 1.f, 1.f };
    write_reg(0x232, 0xF, 0xf);
    for (int i = 0; i < 6; i++) { put_f24x4(vx[i], vy[i], -.999f, 1.f); put_f24x4(0.f, 0.f, 0.f, 0.f); }
    write_reg(0x245, 1, 0xf);
    write_reg(0x245, 0, 0xf);
}
/* pica_vk.c / pica_gl.c / pica_sw.c (while replaying): a draw across the whole touch screen is its backdrop, left out. The
   box is the draw's, in its own clip space (before the viewport places it). */
static int overlay_card_drawing;   /* the cards are the port's own, never left out */
/* The course's HUD from the touch screen on the top screen (hud_replay): its draws looked at first (hud_classify: each
   one's box, nothing drawn), then drawn by group, each group placed on its own. */
enum { HUD_NONE = -1, HUD_RING, HUD_NAME, HUD_MEDALS, HUD_LIVES, HUD_MAP, HUD_GROUPS };   /* (here: the rupees, the X and Y slots, -, the minimap) */
#define HUD_MAX_DRAWS 256
static int hud_classify, hud_placing, hud_draw;   /* the passes; the draw being replayed (its index) */
/* pica_sw.c: the placing pass's draws (each in a group, every vertex in front: hud_classify's boxes) need no shading on
   the CPU */
int pica_hud_placing(void) { return hud_placing && !overlay_card_drawing; }
static float hud_box[HUD_MAX_DRAWS][4]; static signed char hud_group[HUD_MAX_DRAWS]; static int hud_boxed[HUD_MAX_DRAWS];
static uint32_t hud_key[HUD_MAX_DRAWS];   /* each draw's texture key (tex_key: screen.cpp's groups go by it) */
static uint32_t hud_tex[HUD_MAX_DRAWS], hud_cb[HUD_MAX_DRAWS], hud_dim[HUD_MAX_DRAWS], hud_fmt[HUD_MAX_DRAWS];   /* (PWR_ALBW_HUDLOG=2: each draw's texture, 0x085, and color buffer as
                                                                    its lists set it, 0x11D) */
static uint32_t hud_scis[HUD_MAX_DRAWS][3], hud_blend[HUD_MAX_DRAWS];   /* each draw's scissor as its lists set it (0x065 to 0x067), its blending (0x101) */
static signed char hud_ground[HUD_MAX_DRAWS]; static float hud_window[4];   /* the minimap's ground (screen.cpp albw_hud_map), drawn see-through and cut to its window (clip units) */
static float hud_place[HUD_GROUPS][4];   /* each group's scale (across, along) and offset (x0, y0), as ov_sx, ov_sy, ov_x0, ov_y0 */
static int hud_shown;   /* the game's last frame had it (frame interpolation's pictures do as it did: pica_overlay_hud_shown) */
int pica_overlay_hud_shown(void) { return hud_shown; }
static int ov_menu_seen;   /* overlay_replay: a draw of the menu's own (screen.cpp albw_overlay_menu_texture) has come */
static float ov_vp[4];     /* overlay_replay: the draw's own viewport as its lists set it (half across, half along, offset x, y) */
static int ov_report;      /* overlay_replay of the game's frame (not the pictures between): its draws reported (albw_overlay_draw_seen) */
/* A bar the touch screen's bottom edge cuts (the Items and Gear screens' Close: screen.cpp albw_overlay_mirror_bottom) is
   drawn whole and rounded: as the game draws it down to its middle, then again mirrored about that line below it (its
   rounded top made its bottom too; 2026-12-09, the user: "round the bottom of the Close thing. you can mirror the top
   part"). pica_vk.c / pica_gl.c draw with the clip space's x turned (g_overlay_mirror) and moved (g_overlay_mirror_mox). */
static int ov_mirror_pending, ov_in_mirror; static float ov_mirror_axis, ov_mirror_top;   /* (touch-screen lines) */
int g_overlay_mirror; float g_overlay_mirror_mox;
/* A draw of the touch screen's moved along the 400 on its own (screen.cpp albw_overlay_draw_shift: the Items and Gear
   screens' Close bar in the view's middle while the menu is at a side): its viewport and scissor moved (from the viewport
   as placed, ov_068: a bar's mirrored half is drawn again after it, the registers as the first half left them). Moved in
   clip space instead, it went past its viewport and was clipped there: only the part over the menu's place showed. */
static uint32_t ov_068;
int pica_overlay_skip(const Vtx *shaded, const uint32_t *slots, uint32_t count) {
    if (!overlay_replaying || overlay_card_drawing || !shaded) return 0;
    float x0 = 1e9f, x1 = -1e9f, y0 = 1e9f, y1 = -1e9f;
    for (uint32_t i = 0; i < count; i++) {
        const Vtx *v = &shaded[slots[i]];
        if (v->pos.w <= 1e-6f) return hud_classify || hud_placing;
        const float x = v->pos.x / v->pos.w, y = v->pos.y / v->pos.w;
        if (x < x0) x0 = x; if (x > x1) x1 = x;
        if (y < y0) y0 = y; if (y > y1) y1 = y;
    }
    if (hud_classify) {   /* (its box kept; nothing drawn) */
        if (count && hud_draw >= 0 && hud_draw < HUD_MAX_DRAWS) {
            hud_box[hud_draw][0] = x0; hud_box[hud_draw][1] = x1; hud_box[hud_draw][2] = y0; hud_box[hud_draw][3] = y1; hud_boxed[hud_draw] = 1;
        }
        return 1;
    }
    if (hud_placing) return hud_draw < 0 || hud_draw >= HUD_MAX_DRAWS || hud_group[hud_draw] == HUD_NONE;
    if (count && x0 <= -.97f && x1 >= .97f && y0 <= -.97f && y1 >= .97f) {
        static int dbgw = -1, toldw; if (dbgw < 0) dbgw = getenv("PWR_ALBW_OVKEYS") != NULL;
        if (dbgw && toldw < 40) { toldw++; fprintf(stderr, "ovkeys: whole %08x box x %.2f..%.2f y %.2f..%.2f (%u vertices) tex %08x %ux%u fmt %u scissor %08x %08x %08x\n", tex_key(), x0, x1, y0, y1, count,
                                                    (regs[0x085] & 0x0fffffffu) << 3, regs[0x082] >> 16 & 0x7ff, regs[0x082] & 0x7ff, regs[0x08E] & 15, regs[0x065], regs[0x066], regs[0x067]); }
        /* a scissor that clips it to part of the screen: not the backdrop (A Link Between Worlds' map window, filled by two
           such quads under the map) */
        if (ov_under && tex_key() == 0xdc38d7a7u) return 1;   /* (its dim: the top screen's covers it, ov_under) */
        const uint32_t sm = regs[0x065] & 3, s0 = regs[0x066], s1 = regs[0x067];
        const int clipped = sm == 3 && ((s1 & 0x3ff) - (s0 & 0x3ff) < 228 || (s1 >> 16 & 0x3ff) - (s0 >> 16 & 0x3ff) < 304);
        extern int albw_overlay_whole_kept(uint32_t key);
        if (!clipped && !albw_overlay_whole_kept(tex_key())) return 1;
    }
    /* the course's HUD under a menu (screen.cpp albw_overlay_hidden_texture: the item ring, the camera arrows): left out */
    const uint32_t key = tex_key();
    static int dbg = -1, told; static double dbg_from, dbg_t0;   /* PWR_ALBW_OVKEYS=<s>: from that long after the first */
    if (dbg < 0) { const char *e = getenv("PWR_ALBW_OVKEYS"); dbg = e != NULL; dbg_from = e ? atof(e) : 0;
                   struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); dbg_t0 = (double)ts.tv_sec + ts.tv_nsec * 1e-9; }
    int dbg_now = dbg;
    if (dbg && dbg_from > 1) { struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); dbg_now = (double)ts.tv_sec + ts.tv_nsec * 1e-9 - dbg_t0 >= dbg_from; }
    /* its box in touch-screen pixels (x across, y down), by its own viewport */
    const float X0 = (x0 + 1.f) * ov_vp[0] + ov_vp[2], X1 = (x1 + 1.f) * ov_vp[0] + ov_vp[2];
    const float Y0 = (y0 + 1.f) * ov_vp[1] + ov_vp[3], Y1 = (y1 + 1.f) * ov_vp[1] + ov_vp[3];
    const float tx0 = 320.f - Y1, tx1 = 320.f - Y0, ty0 = 240.f - X1, ty1 = 240.f - X0;
    {   /* PWR_ALBW_OVAT=<x>,<y>: the draws over that touch-screen pixel, each new one (a test) */
        static int at = -1, told; static float ax, ay; static uint32_t seen[64]; static int nseen;
        if (at < 0) { const char *e = getenv("PWR_ALBW_OVAT"); at = e && sscanf(e, "%f,%f", &ax, &ay) == 2; }
        static long long ok_key = -2;   /* PWR_ALBW_OVKEY=<hex key>: the draws with that texture key instead, wherever they are */
        if (ok_key == -2) { const char *e = getenv("PWR_ALBW_OVKEY"); ok_key = !e ? -1 : !strcmp(e, "all") ? 0x100000000LL : (long long)strtoul(e, NULL, 16); }
        if (ok_key >= 0) { at = 1; ax = tx0; ay = ty0; if (ok_key != 0x100000000LL && (uint32_t)ok_key != key) ax = -1e9f; }   /* ("all": every draw) */
        if (at && count && ax >= tx0 && ax <= tx1 && ay >= ty0 && ay <= ty1 && told < 60) {
            const uint32_t sig = key ^ (uint32_t)(tx0 * 7 + ty0 * 131 + tx1 * 1009);
            int dup = 0; for (int i = 0; i < nseen; i++) dup |= seen[i] == sig;
            if (!dup && nseen < 64) { seen[nseen++] = sig; told++;
                extern uint64_t albw_texture_new_hash(const uint8_t *level0, uint32_t w, uint32_t h, int fmt);
                extern uint32_t pa_to_va(uint32_t pa);
                const uint32_t ta = pa_to_va((regs[0x085] & 0x0fffffffu) << 3), tw = regs[0x082] >> 16 & 0x7ff, th = regs[0x082] & 0x7ff;
                fprintf(stderr, "ovat: %08x touch x %.1f..%.1f y %.1f..%.1f (%u vertices) tex %08x %ux%u fmt %u (hash %016llX), units %x, tev0 %08x %08x\n", key, tx0, tx1, ty0, ty1, count,
                        (regs[0x085] & 0x0fffffffu) << 3, tw, th, regs[0x08E] & 15,
                        ta ? (unsigned long long)albw_texture_new_hash(g_mem + ta, tw, th, (int)(regs[0x08E] & 15)) : 0ull, regs[0x080] & 7, regs[0x0C0], regs[0x0C1]); }
        }
    }
    if (dbg_now && told < 400) { told++; fprintf(stderr, "ovkeys: %08x box x %.2f..%.2f y %.2f..%.2f, touch x %.0f..%.0f y %.0f..%.0f (%u vertices) tex %08x %ux%u fmt %u units %x stencil %08x\n", key, x0, x1, y0, y1,
                                                 tx0, tx1, ty0, ty1, count, (regs[0x085] & 0x0fffffffu) << 3, regs[0x082] >> 16 & 0x7ff, regs[0x082] & 0x7ff, regs[0x08E] & 15, regs[0x080] & 7, regs[0x105]); }
    extern int albw_overlay_menu_texture(uint32_t key);
    extern int albw_overlay_hidden_texture(uint32_t key, float x0, float x1, float y0, float y1, int after_menu);
    if (key && albw_overlay_menu_texture(key)) ov_menu_seen = 1;   /* (the menu's first draw: what came before is under it) */
    if (ov_report && count) {   /* (screen.cpp: the file select's touch-only buttons) */
        extern void albw_overlay_draw_seen(uint32_t key, float x0, float x1, float y0, float y1);
        albw_overlay_draw_seen(key, tx0, tx1, ty0, ty1);
        extern void albw_overlay_draw_alpha(uint32_t key, float alpha);
        albw_overlay_draw_alpha(key, (float)(regs[0x0DB] >> 24) / 255.f);   /* (a text's color and opacity: the fourth combiner's constant) */
    }
    if (!ov_in_mirror && count) {   /* a bar the bottom edge cuts: this draw down to its middle (above), the rest mirrored after */
        extern int albw_overlay_mirror_bottom(uint32_t key, float x0, float x1, float y0, float y1, float *axis);
        float axis;
        if (albw_overlay_mirror_bottom(key, tx0, tx1, ty0, ty1, &axis)) {
            ov_mirror_pending = 1; ov_mirror_axis = axis; ov_mirror_top = ty0;
            { static int told; if (!told) { told = 1; fprintf(stderr, "pica: a bar the touch screen's bottom cuts (%08x, lines %.0f to %.0f): mirrored below line %.0f\n", key, ty0, ty1, axis); } }
            const int px0 = (int)floorf(ov_x0 + (240.f - axis) * ov_sx);   /* (the buffer's x: up the touch screen) */
            if (!(regs[0x065] & 3)) { write_reg(0x065, 3, 0xf); write_reg(0x066, 0, 0xf); write_reg(0x067, 0x3ff03ffu, 0xf); }
            if ((int)(regs[0x066] & 0x3ff) < px0) write_reg(0x066, (regs[0x066] & ~0x3ffu) | ((uint32_t)px0 & 0x3ff), 0xf);
        }
    }
    if (count) {   /* a draw moved on its own (above), its viewport and scissor */
        extern float albw_overlay_draw_shift(uint32_t key, float x0, float x1, float y0, float y1, float *dx);
        float dxf = 0.f;
        const float dy = albw_overlay_draw_shift(key, tx0, tx1, ty0, ty1, &dxf);
        if (dy != 0.f || dxf != 0.f) {
            const int d = (int)lroundf(dy), e = (int)lroundf(dxf);
            int vx = (int)(ov_068 & 0x3ff), vy = (int)(ov_068 >> 16 & 0x3ff);
            if (vx & 0x200) vx -= 0x400; if (vy & 0x200) vy -= 0x400;
            write_reg(0x068, (ov_068 & ~0x03ff03ffu) | ((uint32_t)(vy + d) & 0x3ff) << 16 | ((uint32_t)(vx + e) & 0x3ff), 0xf);
            if ((regs[0x065] & 3) && !ov_in_mirror) {   /* (a bar's mirrored half: its scissor is the upper half's, moved already) */
                int a = (int)(regs[0x066] >> 16 & 0x3ff) + d, b = (int)(regs[0x067] >> 16 & 0x3ff) + d;
                int c = (int)(regs[0x066] & 0x3ff) + e, f = (int)(regs[0x067] & 0x3ff) + e;
                if (a < 0) a = 0; if (a > 0x3ff) a = 0x3ff; if (b < 0) b = 0; if (b > 0x3ff) b = 0x3ff;
                if (c < 0) c = 0; if (c > 0x3ff) c = 0x3ff; if (f < 0) f = 0; if (f > 0x3ff) f = 0x3ff;
                write_reg(0x066, (uint32_t)a << 16 | (uint32_t)c, 0xf);
                write_reg(0x067, (uint32_t)b << 16 | (uint32_t)f, 0xf);
            }
        }
    }
    return albw_overlay_hidden_texture(key, tx0, tx1, ty0, ty1, ov_menu_seen);
}
/* the replays leave out the touch screen's writes to its color and depth buffers' places, sizes and formats and their
   flushes (0x110, 0x111, 0x116 to 0x11F): the top screen's stay. Its depth and stencil access (0x112 to 0x115) are
   its own: left out, a draw kept the top screen's last one, and around a coin taken, the sparkle's turned the stocked
   item's depth test on against the course: the ring empty for half a second (2026-12-06, the user's clip at 9 s). */
/* The selection's corner marks round a box of the touch screen (touch-screen pixels: x0, x1 across, y0, y1 down), in the
   colors of the game's own (dark red, an orange rim), breathing as they do: the file select's touch-only buttons chosen
   on the controller (screen.cpp albw_overlay_focus_box). Placed as the touch screen's draws are (ov_x0, ov_sx...). */
static void overlay_focus_marks(const float b[4]) {
    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
    const float t = (float)((double)ts.tv_sec + ts.tv_nsec * 1e-9), pulse = 1.5f + 1.5f * sinf(t * 6.2832f * .9f);
    const float m = 3.f + pulse, L = 8.f, T = 2.6f, R = 1.f;   /* margin, arm length, thickness, rim (pixels) */
    const float x0 = b[0] - m, x1 = b[1] + m, y0 = b[2] - m, y1 = b[3] + m;
    for (int pass = 0; pass < 2; pass++) {   /* the rim (orange, a pixel wider), then the marks (dark red) */
        const float g = pass ? 0.f : R;
        const float c[4] = { pass ? .40f : .70f, pass ? .02f : .32f, 0.f, 1.f };
        const float arms[8][4] = {   /* each corner's two arms (x0, x1, y0, y1) */
            { x0 - g, x0 + L + g, y0 - g, y0 + T + g }, { x0 - g, x0 + T + g, y0 - g, y0 + L + g },
            { x1 - L - g, x1 + g, y0 - g, y0 + T + g }, { x1 - T - g, x1 + g, y0 - g, y0 + L + g },
            { x0 - g, x0 + L + g, y1 - T - g, y1 + g }, { x0 - g, x0 + T + g, y1 - L - g, y1 + g },
            { x1 - L - g, x1 + g, y1 - T - g, y1 + g }, { x1 - T - g, x1 + g, y1 - L - g, y1 + g } };
        for (int k = 0; k < 8; k++) {   /* touch pixels -> the touch screen's buffer (240 across = 240 - y, 320 along = 320 - x) -> placed */
            const float *a = arms[k];
            const float r[4] = { ov_x0 + (240.f - a[3]) * ov_sx, ov_y0 + (320.f - a[1]) * ov_sy,
                                 ov_x0 + (240.f - a[2]) * ov_sx, ov_y0 + (320.f - a[0]) * ov_sy };
            overlay_card(r, c);
        }
    }
}
/* The world map's course ring (screen.cpp albw_overlay_focus_ring: touch-screen pixels, its middle and radius): a ring in
   the colors of the game's selection marks (dark red, an orange rim), breathing, about the track's circle chosen on
   the controller. The touch screen's pixels placed as its draws are (ov_x0, ov_sx...), so it stays round. */
/* A ring a piece of the touch screen sits in where it was moved to (screen.cpp albw_overlay_slot_ring: the map's bell beside
   the touch screen): dark wood inside a gold ring with a dark edge, as the item slots' (touch-screen pixels: its middle and
   radius; place: the touch screen's in the buffer, as overlay_replay's) */
static void overlay_slot_ring(const float ring[3], const float place[4]) {
    enum { SEG = 48 };
    static float xy[SEG * 12];
    const float r[4] = { 0.f, ring[2] - 4.5f, ring[2], ring[2] + 1.5f };
    static const float col[3][4] = { { .27f, .15f, .06f, 1.f }, { .80f, .58f, .17f, 1.f }, { .40f, .24f, .07f, 1.f } };
    for (int l = 0; l < 3; l++) {
        int k = 0;
        for (int i = 0; i < SEG; i++) {
            const float a0 = 6.2831853f * (float)i / SEG, a1 = 6.2831853f * (float)(i + 1) / SEG;
            const float p[4][2] = { { ring[0] + r[l] * cosf(a0), ring[1] + r[l] * sinf(a0) }, { ring[0] + r[l + 1] * cosf(a0), ring[1] + r[l + 1] * sinf(a0) },
                                    { ring[0] + r[l + 1] * cosf(a1), ring[1] + r[l + 1] * sinf(a1) }, { ring[0] + r[l] * cosf(a1), ring[1] + r[l] * sinf(a1) } };
            static const int tri[6] = { 0, 1, 2, 0, 2, 3 };
            for (int v = 0; v < 6; v++) {
                const float bx = place[0] + (240.f - p[tri[v]][1]) * place[2], by = place[1] + (320.f - p[tri[v]][0]) * place[3];
                xy[k++] = bx / 120.f - 1.f; xy[k++] = by / 200.f - 1.f;
            }
        }
        overlay_tris(xy, SEG * 6, col[l]);
    }
}
/* A card under a piece of the touch screen (screen.cpp albw_overlay_card: the title's prompt), its corners rounded and its
   edge soft (b: touch-screen pixels, x0, x1 across, y0, y1 down; place: the touch screen's in the buffer, as
   overlay_replay's, so it keeps its shape in the view): a fan from its middle to its rounded outline, then a band 3 pixels
   out from that, fading to nothing */
static void overlay_round_card(const float b[4], const float c[4], const float place[4]) {
    enum { ARC = 6, N = 4 * (ARC + 1) };
    static float px[2][N], py[2][N], xy[N * 12], col[N * 24];
    const float soft = 3.f;
    float rad = 6.f;
    if (rad > (b[1] - b[0]) * .5f) rad = (b[1] - b[0]) * .5f;
    if (rad > (b[3] - b[2]) * .5f) rad = (b[3] - b[2]) * .5f;
    if (!(rad > 0.f) || !(c[3] > 0.f)) return;
    const float cx[4] = { b[0] + rad, b[1] - rad, b[1] - rad, b[0] + rad }, cy[4] = { b[2] + rad, b[2] + rad, b[3] - rad, b[3] - rad };
    for (int k = 0; k < 4; k++)   /* the corners from the upper left round (y down: from the left, up, right, down) */
        for (int i = 0; i <= ARC; i++) {
            const float a = 3.1415927f * (1.f + .5f * (float)k + .5f * (float)i / ARC);
            for (int e = 0; e < 2; e++) {
                const float r = rad + (e ? soft : 0.f);
                px[e][k * (ARC + 1) + i] = cx[k] + r * cosf(a);
                py[e][k * (ARC + 1) + i] = cy[k] + r * sinf(a);
            }
        }
    /* touch pixels -> the touch screen's buffer (240 across = 240 - y, 320 along = 320 - x) -> placed -> clip */
#define CARD_XY(k, X, Y) (xy[2 * (k)] = (place[0] + (240.f - (Y)) * place[2]) / 120.f - 1.f, xy[2 * (k) + 1] = (place[1] + (320.f - (X)) * place[3]) / 200.f - 1.f)
    const float mx = (b[0] + b[1]) * .5f, my = (b[2] + b[3]) * .5f;
    int k = 0;
    for (int i = 0; i < N; i++) {
        const int j = (i + 1) % N;
        CARD_XY(k, mx, my); k++; CARD_XY(k, px[0][i], py[0][i]); k++; CARD_XY(k, px[0][j], py[0][j]); k++;
    }
    overlay_tris(xy, k, c);
    k = 0;
    for (int i = 0; i < N; i++) {
        const int j = (i + 1) % N;
        const int e[6] = { 0, 1, 1, 0, 1, 0 }, at[6] = { i, i, j, i, j, j };
        for (int v = 0; v < 6; v++) {
            CARD_XY(k, px[e[v]][at[v]], py[e[v]][at[v]]);
            col[4 * k] = c[0]; col[4 * k + 1] = c[1]; col[4 * k + 2] = c[2]; col[4 * k + 3] = e[v] ? 0.f : c[3];
            k++;
        }
    }
#undef CARD_XY
    overlay_tris_rgba(xy, k, col, 1);
}
static void overlay_focus_ring(const float ring[3]) {
    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
    const float t = (float)((double)ts.tv_sec + ts.tv_nsec * 1e-9), pulse = 1.2f + 1.2f * sinf(t * 6.2832f * .9f);
    enum { SEG = 40 };
    static float xy[SEG * 12];
    extern float albw_overlay_draw_shift(uint32_t key, float x0, float x1, float y0, float y1, float *dx);
    float ring_dx = 0.f;
    const float ring_dy = albw_overlay_draw_shift(0, ring[0], ring[0], ring[1], ring[1], &ring_dx);   /* (over the Close bar, moved) */
    for (int pass = 0; pass < 2; pass++) {   /* the rim (orange, a pixel wider each side), then the ring (dark red) */
        const float g = pass ? 0.f : 1.f, r0 = ring[2] + pulse - g, r1 = ring[2] + pulse + 3.f + g;
        const float c[4] = { pass ? .40f : .70f, pass ? .02f : .32f, 0.f, 1.f };
        int k = 0;
        for (int i = 0; i < SEG; i++) {
            const float a0 = 6.2831853f * (float)i / SEG, a1 = 6.2831853f * (float)(i + 1) / SEG;
            const float p[4][2] = { { ring[0] + r0 * cosf(a0), ring[1] + r0 * sinf(a0) }, { ring[0] + r1 * cosf(a0), ring[1] + r1 * sinf(a0) },
                                    { ring[0] + r1 * cosf(a1), ring[1] + r1 * sinf(a1) }, { ring[0] + r0 * cosf(a1), ring[1] + r0 * sinf(a1) } };
            static const int tri[6] = { 0, 1, 2, 0, 2, 3 };
            for (int v = 0; v < 6; v++) {   /* touch pixels -> the touch screen's buffer -> placed -> clip */
                const float bx = ov_x0 + (240.f - p[tri[v]][1]) * ov_sx + ring_dx, by = ov_y0 + (320.f - p[tri[v]][0]) * ov_sy + ring_dy;
                xy[k++] = bx / 120.f - 1.f; xy[k++] = by / 200.f - 1.f;
            }
        }
        overlay_tris(xy, SEG * 6, c);
    }
}
static int target_reg(uint32_t id) { return id >= 0x110 && id <= 0x11F && (id < 0x112 || id > 0x115); }
/* A replayed draw's scissor: the game's (its lists' 0x065-0x067), within the touch screen's own 240 x 320 (and a few lines
   more below it where `below` says), placed as its draws are. The 3DS's touch screen ends at its edges: what the game
   draws beyond them never shows there. Replayed onto the top screen without that edge, it did: the Items screen's
   "Equip your items" strip below the touch screen's bottom, the wood frame's pieces left and right of it (2026-12-09,
   the user: "remove the background popups ... the down-arrow equip your something down-arrow"). */
static void overlay_scissor(uint32_t L065, uint32_t L066, uint32_t L067, int below) {
    int ax = 0, ay = 0, bx = 239, by = 319;
    const uint32_t mode = L065 & 3;
    if (mode == 1) {   /* (outside the rectangle: as the game set it, placed) */
        write_reg(0x065, L065, 0xf); write_reg(0x066, overlay_reg(0x066, L066), 0xf); write_reg(0x067, overlay_reg(0x067, L067), 0xf);
        return;
    }
    if (mode) {
        const int gx0 = (int)(L066 & 0x3ff), gy0 = (int)(L066 >> 16 & 0x3ff), gx1 = (int)(L067 & 0x3ff), gy1 = (int)(L067 >> 16 & 0x3ff);
        if (gx0 > ax) ax = gx0; if (gy0 > ay) ay = gy0; if (gx1 < bx) bx = gx1; if (gy1 < by) by = gy1;
    }
    ax -= below;   /* (the buffer's x runs up the touch screen: lines below its bottom are x below 0) */
    int px0 = (int)floorf(ov_x0 + (float)ax * ov_sx), py0 = (int)floorf(ov_y0 + (float)ay * ov_sy);
    int px1 = (int)ceilf(ov_x0 + (float)(bx + 1) * ov_sx) - 1, py1 = (int)ceilf(ov_y0 + (float)(by + 1) * ov_sy) - 1;
    if (px0 < 0) px0 = 0; if (py0 < 0) py0 = 0; if (px1 > 0x3ff) px1 = 0x3ff; if (py1 > 0x3ff) py1 = 0x3ff;
    if (px1 < px0) px1 = px0 - 1;
    write_reg(0x065, 3, 0xf);
    write_reg(0x066, (uint32_t)py0 << 16 | (uint32_t)(px0 & 0x3ff), 0xf);
    write_reg(0x067, (uint32_t)(py1 < 0 ? 0 : py1) << 16 | (uint32_t)(px1 < 0 ? 0 : px1 & 0x3ff), 0xf);
}
static void overlay_replay(void) {
    float place[4], dim, sx, sy;   /* where the touch screen goes in the top screen's buffer (x0, y0 across, along), scale */
    if (!albw_overlay_place(place, &dim)) return;
    SBuf saved = { 0 };
    pica_state_save(&saved);
    overlay_replaying = 1;
    ov_menu_seen = 0;
    extern void albw_overlay_frame_begin(void); extern void albw_overlay_frame_end(void);
    ov_report = !g_fi_replaying && !ov_right_eye;
    if (ov_report) albw_overlay_frame_begin();
    static const uint16_t fbr[5] = { 0x116, 0x117, 0x11C, 0x11D, 0x11E };
    for (int i = 0; i < 5; i++) if (regs[fbr[i]] != top_fb[i]) write_reg(fbr[i], top_fb[i], 0xf);
    {   /* the game behind dimmed */
        const float all[4] = { 0.f, 0.f, 240.f, 400.f }, c[4] = { 0.f, 0.f, 0.f, dim };
        overlay_card_drawing = 1;
        overlay_card(all, c);
        extern int albw_overlay_slot_ring(float ring[3]);
        float ring[3];
        if (albw_overlay_slot_ring(ring)) overlay_slot_ring(ring, place);
        extern int albw_overlay_card(float box[4], float color[4]);
        float card[4], card_c[4];
        if (albw_overlay_card(card, card_c)) overlay_round_card(card, card_c, place);
        overlay_card_drawing = 0;
    }
    {   /* the card's shader and settings undone: the touch screen's lists set only what they change */
        SRd r = { saved.p, saved.n, 0, 0 };
        pica_state_load(&r);
        for (int i = 0; i < 5; i++) if (regs[fbr[i]] != top_fb[i]) write_reg(fbr[i], top_fb[i], 0xf);
    }
    sx = place[2]; sy = place[3];
    ov_sx = sx; ov_sy = sy; ov_x0 = place[0]; ov_y0 = place[1];
    /* its viewport and scissor as its lists set them; written, placed, at each draw */
    uint32_t L041 = 0x45e000, L043 = 0x464000, L068 = 0, L065 = regs[0x065], L066 = regs[0x066], L067 = regs[0x067];
    for (size_t i = 0; i < rec_ready_n; i++) {
        const RecWrite *w = &rec_ready[i];
        const uint32_t id = w->id, m = w->mask;
        if (target_reg(id)) continue;   /* the top screen's color and depth buffers stay (and no flushes) */
        const uint32_t M = (m & 1 ? 0xffu : 0) | (m & 2 ? 0xff00u : 0) | (m & 4 ? 0xff0000u : 0) | (m & 8 ? 0xff000000u : 0);
        if (id == 0x041) { L041 = (L041 & ~M) | (w->value & M); continue; }
        if (id == 0x043) { L043 = (L043 & ~M) | (w->value & M); continue; }
        if (id == 0x068) { L068 = (L068 & ~M) | (w->value & M); continue; }
        if (id == 0x065) { L065 = (L065 & ~M) | (w->value & M); continue; }
        if (id == 0x066) { L066 = (L066 & ~M) | (w->value & M); continue; }
        if (id == 0x067) { L067 = (L067 & ~M) | (w->value & M); continue; }
        if (id == 0x22E || id == 0x22F) {   /* (any write draws: write_reg) */
            static int tr = -1, told; if (tr < 0) tr = getenv("PWR_ALBW_OVTRACE") != NULL;
            if (tr && told < 12) { told++; fprintf(stderr, "ovtrace: draw vp %.1f x %.1f off %08x scissor %08x %08x %08x -> vp %.1f x %.1f off %08x (base %u, place %.1f %.1f %.3f %.3f)\n",
                                                f24(L041), f24(L043), L068, L065, L066, L067, f24(overlay_reg(0x041, L041)), f24(overlay_reg(0x043, L043)), overlay_reg(0x068, L068),
                                                rec_ready_base_rows, ov_x0, ov_y0, ov_sx, ov_sy); }
            write_reg(0x041, overlay_reg(0x041, L041), 0xf);
            write_reg(0x043, overlay_reg(0x043, L043), 0xf);
            write_reg(0x068, ov_068 = overlay_reg(0x068, L068), 0xf);
            overlay_scissor(L065, L066, L067, 0);
            {   int ox = (int)(L068 & 0x3ff), oy = (int)(L068 >> 16 & 0x3ff);
                if (ox & 0x200) ox -= 0x400; if (oy & 0x200) oy -= 0x400;
                ov_vp[0] = f24(L041); ov_vp[1] = f24(L043); ov_vp[2] = (float)ox; ov_vp[3] = (float)oy; }
        }
        write_reg(id, w->value, m);
        if (ov_mirror_pending && (id == 0x22E || id == 0x22F)) {   /* the bar's lower half: its upper half mirrored */
            ov_mirror_pending = 0;
            const uint32_t s040 = regs[0x040], s065 = regs[0x065], s066 = regs[0x066], s067 = regs[0x067];
            const float vw = f24(regs[0x041]);
            int vx = (int)(regs[0x068] & 0x3ff); if (vx & 0x200) vx -= 0x400;
            const float xm = ov_x0 + (240.f - ov_mirror_axis) * ov_sx;   /* the mirror line in the buffer */
            if (vw > 0.f) {
                g_overlay_mirror = 1; g_overlay_mirror_mox = 2.f * (xm - (float)vx - vw) / vw;
                const float below = 2.f * ov_mirror_axis - ov_mirror_top;   /* (the bar's bottom, mirrored from its top) */
                int px0 = (int)floorf(ov_x0 + (240.f - below) * ov_sx), px1 = (int)ceilf(xm) - 1;
                if (px0 < 0) px0 = 0;
                /* (along the 400: as the upper half was cut, the game's scissor within the touch screen, moved with it:
                   cut at the touch screen's own edges instead, the lower half came out a pixel or two wider each side, a
                   second bar behind the first, 2026-12-10, the user's zelda4.png) */
                const int py0 = (int)(s066 >> 16 & 0x3ff), py1 = (int)(s067 >> 16 & 0x3ff);
                write_reg(0x040, s040 & ~3u, 0xf);   /* (no culling: the turn reverses the triangles' winding) */
                write_reg(0x065, 3, 0xf);
                write_reg(0x066, (uint32_t)py0 << 16 | ((uint32_t)px0 & 0x3ff), 0xf);
                write_reg(0x067, (uint32_t)py1 << 16 | ((uint32_t)(px1 < 0 ? 0 : px1) & 0x3ff), 0xf);
                ov_in_mirror = 1;
                write_reg(id, w->value, m);
                ov_in_mirror = 0; g_overlay_mirror = 0;
                write_reg(0x040, s040, 0xf); write_reg(0x065, s065, 0xf); write_reg(0x066, s066, 0xf); write_reg(0x067, s067, 0xf);
            }
        }
    }
    pica_sw_imm_flush();
    if (ov_report) albw_overlay_frame_end();
    ov_report = 0;
    {   float box[4], ring[3]; extern int albw_overlay_focus_box(float box[4]); extern int albw_overlay_focus_ring(float ring[3]);
        if (albw_overlay_focus_box(box)) { overlay_card_drawing = 1; overlay_focus_marks(box); overlay_card_drawing = 0; pica_sw_imm_flush(); }
        if (albw_overlay_focus_ring(ring)) { overlay_card_drawing = 1; overlay_focus_ring(ring); overlay_card_drawing = 0; pica_sw_imm_flush(); }
    }
    overlay_replaying = 0;
    SRd r = { saved.p, saved.n, 0, 0 };
    pica_state_load(&r);
    free(saved.p);
}
/* The course's HUD of the touch screen on the top screen (2026-12-06, the user: the item ring "re-drawn from the code" at the
   top's middle, the course's number at the bottom left, the medals at the bottom's middle, the lives at the bottom right,
   each as tall as the timer). The touch screen's own draws (its last frame's lists, as the menus' are run) go into the top
   screen, each group placed on its own: its viewport moved and scaled so the group's box lands where it goes, at its own
   shape in the view (the 2D's squeeze, albw_ui_scale). The groups, by each draw's box on the touch screen (clip units: x up,
   y from the right): its top bar (x above 0.6) the course's name (left), the medals (middle) and the lives (right), its
   backdrop across it left out; the stocked item's ring and what is in it (the middle, within x -0.8..0.6, y -0.5..0.5);
   the rest (the camera's arrows, the corner panel, the backdrop) left out. Placed by the timer (pica_top_hud_timer): as
   tall as it; the ring's top at its top, in the middle; the bottom row as far from the bottom as the timer is from the
   top, the name and the lives as far in from the sides as the timer. */
static void hud_run(int classify) {
    static const uint16_t fbr[5] = { 0x116, 0x117, 0x11C, 0x11D, 0x11E };
    uint32_t L11D = regs[0x11D];   /* (its lists' color buffer, for PWR_ALBW_HUDLOG=2) */
    for (int i = 0; i < 5; i++) if (regs[fbr[i]] != top_fb[i]) write_reg(fbr[i], top_fb[i], 0xf);
    uint32_t L041 = 0x45e000, L043 = 0x464000, L068 = 0, L065 = regs[0x065], L066 = regs[0x066], L067 = regs[0x067];
    hud_draw = -1;
    for (size_t i = 0; i < rec_ready_n; i++) {
        const RecWrite *w = &rec_ready[i];
        const uint32_t id = w->id, m = w->mask;
        if (id >= 0x230) { write_reg(id, w->value, m); continue; }   /* (no target, viewport, scissor or draw up there) */
        if (id == 0x11D) L11D = w->value;
        if (target_reg(id)) continue;
        const uint32_t M = (m & 1 ? 0xffu : 0) | (m & 2 ? 0xff00u : 0) | (m & 4 ? 0xff0000u : 0) | (m & 8 ? 0xff000000u : 0);
        if (id == 0x041) { L041 = (L041 & ~M) | (w->value & M); continue; }
        if (id == 0x043) { L043 = (L043 & ~M) | (w->value & M); continue; }
        if (id == 0x068) { L068 = (L068 & ~M) | (w->value & M); continue; }
        if (id == 0x065) { L065 = (L065 & ~M) | (w->value & M); continue; }
        if (id == 0x066) { L066 = (L066 & ~M) | (w->value & M); continue; }
        if (id == 0x067) { L067 = (L067 & ~M) | (w->value & M); continue; }
        if (id == 0x22E || id == 0x22F) {
            hud_draw++;
            if (classify && hud_draw < HUD_MAX_DRAWS) { hud_tex[hud_draw] = regs[0x085]; hud_cb[hud_draw] = L11D; hud_dim[hud_draw] = regs[0x082]; hud_fmt[hud_draw] = regs[0x08E] & 15; hud_key[hud_draw] = tex_key();
                hud_scis[hud_draw][0] = L065; hud_scis[hud_draw][1] = L066; hud_scis[hud_draw][2] = L067; hud_blend[hud_draw] = regs[0x101]; }
            /* (a draw in no group is not started: nothing of it shaded) */
            if (!classify && (hud_draw >= HUD_MAX_DRAWS || hud_group[hud_draw] == HUD_NONE)) continue;
            if (!classify) {   /* its group's place */
                const float *t = hud_place[(int)hud_group[hud_draw]];
                ov_sx = t[0]; ov_sy = t[1]; ov_x0 = t[2]; ov_y0 = t[3];
            }
            write_reg(0x041, overlay_reg(0x041, L041), 0xf);
            write_reg(0x043, overlay_reg(0x043, L043), 0xf);
            write_reg(0x068, overlay_reg(0x068, L068), 0xf);
            write_reg(0x065, L065, 0xf);
            write_reg(0x066, overlay_reg(0x066, L066), 0xf);
            write_reg(0x067, overlay_reg(0x067, L067), 0xf);
            /* (its depth test and writes as its lists set them, against a depth buffer cleared first: hud_depth_reset) */
            static int no_depth = -1; if (no_depth < 0) no_depth = getenv("PWR_ALBW_HUD_NO_DEPTH") != NULL;   /* (=1: off, the old way; a test) */
            if (!classify && no_depth) write_reg(0x107, regs[0x107] & ~0x1001u, 0xf);
            if (!classify && hud_ground[hud_draw]) {   /* the minimap's ground: by the blend constant's alpha, in its window */
                extern float albw_hud_map_opacity(void);
                const uint32_t bl = regs[0x101], kc = regs[0x103];
                const int wx0 = (int)lroundf((hud_window[0] + 1.f) * 120.f), wx1 = (int)lroundf((hud_window[1] + 1.f) * 120.f) - 1;
                const int wy0 = (int)lroundf((hud_window[2] + 1.f) * 160.f), wy1 = (int)lroundf((hud_window[3] + 1.f) * 160.f) - 1;
                write_reg(0x065, 3, 0xf);
                write_reg(0x066, overlay_reg(0x066, (uint32_t)wy0 << 16 | (uint32_t)wx0), 0xf);
                write_reg(0x067, overlay_reg(0x067, (uint32_t)wy1 << 16 | (uint32_t)wx1), 0xf);
                write_reg(0x101, 0x76DC0000u, 0xf);
                write_reg(0x103, (uint32_t)lroundf(albw_hud_map_opacity() * 255.f) << 24, 0xf);
                write_reg(id, w->value, m);
                write_reg(0x101, bl, 0xf); write_reg(0x103, kc, 0xf);
                continue;
            }
        }
        write_reg(id, w->value, m);
    }
    pica_sw_imm_flush();
}
static int hud_replay(void) {
    extern int albw_hud_reference(float box[4]);
    extern void albw_ui_scale(float *sx, float *sy);
    float tb[4];
    static float saved_tb[4]; static int saved_ok;   /* (frame interpolation's pictures: the game's frame's timer) */
    if (g_fi_replaying) { if (!saved_ok) return 0; memcpy(tb, saved_tb, sizeof tb); }
    else if (!albw_hud_reference(tb)) { saved_ok = 0; return 0; }   /* (Super Mario 3D Land's: its timer, pica_top_hud_timer) */
    else { memcpy(saved_tb, tb, sizeof tb); saved_ok = 1; }
    SBuf saved = { 0 };
    pica_state_save(&saved);
    overlay_replaying = 1;
    ov_sx = ov_sy = 1.f; ov_x0 = ov_y0 = 0.f;
    /* the looking pass once for each of the touch screen's frames (not again for frame interpolation's pictures of it:
       twice for each of those it took 0.4-0.7 ms of the GX thread's time a picture, and some came late) */
    static unsigned looked_gen = ~0u; static int looked_n;
    const int look = looked_gen != rec_ready_gen;
    if (look) {
        memset(hud_boxed, 0, sizeof hud_boxed);
        hud_classify = 1; hud_run(1); hud_classify = 0;
        looked_n = hud_draw + 1 < HUD_MAX_DRAWS ? hud_draw + 1 : HUD_MAX_DRAWS;
        looked_gen = rec_ready_gen;
    }
    const int n = looked_n;
    float gb[HUD_GROUPS][4];
    for (int g = 0; g < HUD_GROUPS; g++) { gb[g][0] = gb[g][2] = 1e9f; gb[g][1] = gb[g][3] = -1e9f; }
    for (int i = 0; i < n; i++) {
        const float *b = hud_box[i];
        int g = HUD_NONE;
        if (hud_boxed[i]) {   /* (the game's groups: screen.cpp) */
            extern int albw_hud_group(uint32_t key, const float box[4]);
            const int whole = b[0] <= -.97f && b[1] >= .97f && b[2] <= -.97f && b[3] >= .97f;
            extern int albw_hud_map(int draw, uint32_t key, const float box[4], const uint32_t scissor[3], float window[4]);
            const int map = albw_hud_map(i, hud_key[i], b, hud_scis[i], hud_window);
            hud_ground[i] = map == 1;
            g = map ? HUD_MAP : whole ? HUD_NONE : albw_hud_group(hud_key[i], b);
            if (g < 0 || g >= HUD_GROUPS) g = HUD_NONE;
        }
        hud_group[i] = (signed char)g;
        if (g == HUD_MAP) memcpy(gb[g], hud_window, sizeof hud_window);   /* (its window, whatever its draws reach) */
        else if (g != HUD_NONE) {
            if (b[0] < gb[g][0]) gb[g][0] = b[0]; if (b[1] > gb[g][1]) gb[g][1] = b[1];
            if (b[2] < gb[g][2]) gb[g][2] = b[2]; if (b[3] > gb[g][3]) gb[g][3] = b[3];
        }
    }
    for (int i = n; i < HUD_MAX_DRAWS; i++) hud_group[i] = HUD_NONE;
    {   /* PWR_ALBW_HUDLOG=2: each touch-screen frame whose ring group differs from the one before, with every draw's box,
           texture and color buffer; =3: the draws with a VRAM texture every frame (tests) */
        static int hl = -1; if (hl < 0) { const char *e = getenv("PWR_ALBW_HUDLOG"); hl = e && atoi(e) == 2; }
        static char last[HUD_MAX_DRAWS + 1]; static int nlogs;
        static int hl3 = -1; if (hl3 < 0) { const char *e = getenv("PWR_ALBW_HUDLOG"); hl3 = e && atoi(e) == 3; }
        if (hl3 && look) {   /* PWR_ALBW_HUDLOG=3: the draws with a VRAM texture (the stocked item's quad), every touch frame */
            for (int i = 0; i < n; i++) if ((hud_tex[i] << 3) >= 0x18000000u && (hud_tex[i] << 3) < 0x18600000u)
                fprintf(stderr, "hud item: touch frame %u draw %d %s x %.3f..%.3f y %.3f..%.3f tex %08x dim %08x fmt %u\n", rec_ready_gen, i, hud_boxed[i] ? "box" : "no box",
                        hud_box[i][0], hud_box[i][1], hud_box[i][2], hud_box[i][3], hud_tex[i] << 3, hud_dim[i], hud_fmt[i]);
        }
        if (hl && look && nlogs < 200) {
            char cur[HUD_MAX_DRAWS + 1]; int k = 0;
            for (int i = 0; i < n; i++) cur[k++] = hud_group[i] == HUD_RING ? 'R' : hud_boxed[i] ? '.' : 'u';
            cur[k] = 0;
            if (strcmp(cur, last)) {
                nlogs++;
                fprintf(stderr, "hud frame %u: %s\n", rec_ready_gen, cur);
                for (int i = 0; i < n; i++) {
                    const float *b = hud_box[i];
                    if (!hud_boxed[i]) { fprintf(stderr, "  draw %d: no box (a vertex at w <= 0, or none), tex %08x cb %08x\n", i, hud_tex[i] << 3, hud_cb[i] << 3); continue; }
                    fprintf(stderr, "  draw %d: x %.3f..%.3f y %.3f..%.3f key %08x scissor %u %08x %08x blend %08x tex %08x cb %08x -> %s\n", i, b[0], b[1], b[2], b[3], hud_key[i], hud_scis[i][0], hud_scis[i][1], hud_scis[i][2], hud_blend[i], hud_tex[i] << 3, hud_cb[i] << 3, hud_group[i] == HUD_RING ? "ring" : hud_group[i] == HUD_NONE ? "none" : "other");
                }
                strcpy(last, cur);
            }
        }
    }
    {   /* each group's place: its scale (across the 240, along the 400) and offset (top-screen buffer pixels) */
        float ux = 1.f, uy = 1.f; albw_ui_scale(&ux, &uy);
        const float h = tb[1] - tb[0];
        for (int g = 0; g < HUD_GROUPS; g++) {
            hud_place[g][0] = 0.f;
            const float *s = gb[g];
            if (!(s[1] > s[0]) || !(s[3] > s[2]) || !(h > 0.f)) continue;
            float sx = h / (s[1] - s[0]);
            { extern float albw_hud_group_scale(int group); const float fs = albw_hud_group_scale(g); if (fs > 0.f) sx = fs; }   /* (a scale of its own) */
            const float sy = sx * uy / ux, hg = (s[1] - s[0]) * sx;
            const float wy = (s[3] - s[2]) * 160.f * sy / 200.f;   /* its width in the top screen's clip units */
            float dx0 = -tb[1], dy0 = -wy * .5f;   /* its bottom edge (clip x) and its right edge (clip y: from the right) */
            { extern void albw_hud_anchor(int group, const float ref[4], float h, float wy, float *dx0, float *dy0);
              albw_hud_anchor(g, tb, hg, wy, &dx0, &dy0); }
            hud_place[g][0] = sx; hud_place[g][1] = sy;
            hud_place[g][2] = (dx0 + 1.f) * 120.f - (s[0] + 1.f) * 120.f * sx;
            hud_place[g][3] = (dy0 + 1.f) * 200.f - (s[2] + 1.f) * 160.f * sy;
        }
        for (int i = 0; i < n; i++) if (hud_group[i] != HUD_NONE && !(hud_place[(int)hud_group[i]][0] > 0.f)) hud_group[i] = HUD_NONE;
        static int told = -1; if (told < 0) told = getenv("PWR_ALBW_HUDLOG") != NULL ? 0 : 99;   /* PWR_ALBW_HUDLOG=1 (a test) */
        static int every = -1; if (every < 0) { const char *e = getenv("PWR_ALBW_HUDLOG"); every = e && atoi(e) == 4; }   /* =4: each touch frame */
        if (told < 8 || (every && look)) {
            told++;
            fprintf(stderr, "hud: timer x %.3f..%.3f y %.3f..%.3f; %d draws;", tb[0], tb[1], tb[2], tb[3], n);
            static const char *const name[HUD_GROUPS] = { "ring", "name", "medals", "lives", "map" };
            for (int g = 0; g < HUD_GROUPS; g++) fprintf(stderr, " %s x %.2f..%.2f y %.2f..%.2f scale %.3f %.3f at %.1f %.1f;", name[g], gb[g][0], gb[g][1], gb[g][2], gb[g][3],
                                                       hud_place[g][0], hud_place[g][1], hud_place[g][2], hud_place[g][3]);
            fputc('\n', stderr);
        }
    }
    if (look) {   /* the state the looking pass left undone, then the groups drawn */
        SRd r = { saved.p, saved.n, 0, 0 };
        pica_state_load(&r);
    }
    {   /* the depth cleared under them first (hud_depth_reset), then the state as the game left it */
        static int no_depth = -1; if (no_depth < 0) no_depth = getenv("PWR_ALBW_HUD_NO_DEPTH") != NULL;
        if (!no_depth) {
            static const uint16_t fbr[5] = { 0x116, 0x117, 0x11C, 0x11D, 0x11E };
            for (int i = 0; i < 5; i++) if (regs[fbr[i]] != top_fb[i]) write_reg(fbr[i], top_fb[i], 0xf);
            overlay_card_drawing = 1; hud_depth_reset(); overlay_card_drawing = 0;
            pica_sw_imm_flush();
            SRd r = { saved.p, saved.n, 0, 0 };
            pica_state_load(&r);
        }
    }
    hud_placing = 1; hud_run(0); hud_placing = 0;
    overlay_replaying = 0;
    SRd r = { saved.p, saved.n, 0, 0 };
    pica_state_load(&r);
    free(saved.p);
    return 1;
}
/* stereoscopic 3D: the next thing drawn from the touch screen goes into the right eye's buffers, or the left one's again */
static void overlay_eye_right(int on) {
    static uint32_t keep[5];
    if (on) { memcpy(keep, top_fb, sizeof keep); memcpy(top_fb, top_fb_r, sizeof keep); } else memcpy(top_fb, keep, sizeof keep);
    ov_right_eye = on;
}
/* the draws now are the right eye's, shown, and the left one had the touch screen's menu or HUD this frame */
static int right_eye_wants(int shown) {
    extern int video_stereo(void);
    return !left_eye_next && right_eye_next && top_fb_r_ok && shown && video_stereo();
}
static void overlay_under_dim(int indexed) {
    static int off = -1; if (off < 0) off = getenv("PWR_ALBW_NO_UNDER_DIM") != NULL;   /* (=1: the menu after the frame, as before; a test) */
    static int lg = -1; if (lg < 0) lg = getenv("PWR_ALBW_UNDERLOG") != NULL;   /* (=1: each time it is asked, a test) */
    if (off || !top_fb_ok || !rec_ready_n || !rec_ready_draws) return;
    extern int pica_top_dim_draw(int indexed);
    const int dim = pica_top_dim_draw(indexed);
    if (lg && dim) { static unsigned n; if (n++ < 5000) fprintf(stderr, "under: dim, fi %d, left eye's %d, menu %d/%d\n", g_fi_replaying, left_eye_next, fi_frame_menu(), albw_overlay_wanted()); }
    /* (the game's frame: its left eye's, as after it, pica_overlay_transfer; a picture between: as the game's frame had it) */
    extern int albw_touch_dimmed(void);   /* (the game dims its touch screen too: else the menu stays bright, after the frame) */
    const int right = !g_fi_replaying && right_eye_wants(overlay_shown_left);
    if (!dim || !(g_fi_replaying ? fi_frame_menu() : right || (left_eye_next && albw_overlay_wanted())) || !albw_touch_dimmed()) return;
    static int told; if (!told) { told = 1; fprintf(stderr, "pica: the touch screen's menu drawn under the top screen's dim\n"); }
    ov_under = 1; ov_under_done[g_fi_replaying ? 1 : 0] = 1;
    if (right) overlay_eye_right(1);
    overlay_replay();   /* (the state saved and put back: this draw goes on as it was) */
    if (right) overlay_eye_right(0);
    ov_under = 0;
}
/* gsp.c: a DisplayTransfer from the color buffer at in (in_dim, out_dim: height << 16 | width), before it runs: a top
   screen's (240 x 400 out) or the touch screen's (240 x 320 out, its input the buffer's last 320 lines) */
void pica_overlay_transfer(uint32_t in, uint32_t in_dim, uint32_t out_dim) {
    const uint32_t w = out_dim & 0xffff, h = out_dim >> 16;
    if ((in_dim & 0xffff) != 240 || w != 240 || (h != 400 && h != 320)) return;
    pthread_mutex_lock(&P);
    tex_keys_n = 0;
    { static int lg = -1; if (lg < 0) lg = getenv("PWR_ALBW_UNDERLOG") != NULL; static unsigned n;   /* (PWR_ALBW_UNDERLOG=1, a test) */
      if (lg && h == 400 && n++ < 5000) fprintf(stderr, "under: transfer, picture between %d, drawn under %d, menu %d\n", g_fi_replaying, ov_under_done[g_fi_replaying ? 1 : 0],
                                               g_fi_replaying ? fi_frame_menu() : albw_overlay_wanted()); }
    if (g_fi_replaying) {   /* frame interpolation's picture: the menu drawn into it too, nothing else changed */
        const uint32_t cb = fi_remap_va(pa_to_va((top_fb[3] & 0x0fffffffu) << 3));
        if (h == 400 && top_fb_ok && cb == in && rec_ready_n && rec_ready_draws && fi_frame_menu()) {   /* (as the game's frame had it) */
            if (!ov_under_done[1]) overlay_replay();   /* (drawn already, under the top screen's dim) */
            if (pica_vk_enabled()) pica_vk_flush();
        } else if (h == 400 && top_fb_ok && cb == in && rec_ready_n && rec_ready_draws && fi_frame_hud()) {   /* the course's HUD too */
            if (hud_replay() && pica_vk_enabled()) pica_vk_flush();
        }
        if (h == 400) { extern void pica_top_dim_reset(int picture); ov_under_done[1] = 0; pica_top_dim_reset(1); }
        pthread_mutex_unlock(&P);
        return;
    }
    if (h == 400) {   /* a top screen (an eye): the touch screen's last frame drawn into the left eye's, then its next kept */
        const uint32_t cb = pa_to_va((top_fb[3] & 0x0fffffffu) << 3);
        const int left_eye = g_pica_top_eye == 0;
        int shown = 0;
        int hud = 0;
        if (left_eye && top_fb_ok && cb == in && rec_ready_n && rec_ready_draws && albw_overlay_wanted()) {
            if (!ov_under_done[0]) overlay_replay();   /* (drawn already, under the top screen's dim) */
            if (pica_vk_enabled()) pica_vk_flush();
            shown = 1;
        } else if (left_eye && top_fb_ok && cb == in && rec_ready_n && rec_ready_draws && albw_course_hud_on_top()) {
            hud = hud_replay();   /* (the course's HUD from the touch screen: only with the top's own HUD shown) */
            if (hud && pica_vk_enabled()) pica_vk_flush();
        }
        if (left_eye) { albw_overlay_menu_set(shown); hud_shown = hud; }
        if (!left_eye && right_eye_wants(overlay_shown_left || hud_shown) && in == pa_to_va((top_fb_r[3] & 0x0fffffffu) << 3) && rec_ready_n && rec_ready_draws) {
            /* stereoscopic 3D: the right eye gets what the left one got this frame, into its own buffers */
            overlay_eye_right(1);
            if (!overlay_shown_left) hud_replay();
            else if (!ov_under_done[0]) overlay_replay();   /* (drawn already, under the top screen's dim) */
            overlay_eye_right(0);
            if (pica_vk_enabled()) pica_vk_flush();
            static int told; if (!told++) fprintf(stderr, "pica: stereoscopic 3D: the touch screen's menus and HUD drawn into the right eye too\n");
        }
        if (left_eye) overlay_shown_left = shown;
        right_eye_next = left_eye; if (left_eye) top_fb_r_ok = 0;   /* (the right eye's draws come next, if any) */
        ov_under_done[0] = 0;
        fade_shown = fade_now; fade_now = 0.f;
        { extern void pica_top_dim_reset(int picture); pica_top_dim_reset(0); }
        left_eye_next = 0; after_right = !left_eye && !eyes_by_touch();
        rec_on = 1; rec_n = 0; rec_draws = 0;   /* the touch screen's writes come next (after the right eye's, if any) */
        touch_used = 0;
        sig_cur_n = sig_covered = 0;
    } else {   /* the touch screen: its writes since the last top transfer are its frame */
        if (rec_on && rec_draws) {
            RecWrite *t = rec_ready; size_t tc = rec_ready_cap;
            rec_ready = rec_cur; rec_ready_cap = rec_cap; rec_ready_n = rec_n; rec_ready_draws = rec_draws; rec_ready_gen++;
            touch_area ^= 1; touch_used = 0;   /* (its copies stay with it: the next frame copies into the other area) */
            rec_cur = t; rec_cap = tc;
            rec_ready_base_rows = top_fb_ok ? (in - pa_to_va((top_fb[3] & 0x0fffffffu) << 3)) / (240u * 4u) : 80u;
            if (rec_ready_base_rows > 400) rec_ready_base_rows = 80;
            /* its textures' keys: logged when they change (PWR_ALBW_OVSIG), handed to screen.cpp */
            static int log = -1; if (log < 0) log = getenv("PWR_ALBW_OVSIG") != NULL;
            int same = sig_cur_n == sig_ready_n;
            for (int i = 0; same && i < sig_cur_n; i++) { int f = 0; for (int j = 0; j < sig_ready_n; j++) f |= sig_cur[i] == sig_ready[j]; same = f; }
            if (log && !same) {
                fprintf(stderr, "ovsig: %d draws, %d textures:", rec_draws, sig_cur_n);
                for (int i = 0; i < sig_cur_n; i++) fprintf(stderr, " %08x", sig_cur[i]);
                fprintf(stderr, "\n");
                /* (the color buffers its writes set, and the one it is sent out from) */
                uint32_t cbs[8]; int ncb = 0;
                for (size_t i = 0; i < rec_ready_n; i++) if (rec_ready[i].id == 0x11D) {
                    int f = 0; for (int j = 0; j < ncb; j++) f |= cbs[j] == rec_ready[i].value;
                    if (!f && ncb < 8) cbs[ncb++] = rec_ready[i].value;
                }
                fprintf(stderr, "ovsig: sent from %08x (pa %08x), top %08x; its color buffers:", in, 0, top_fb[3]);
                for (int j = 0; j < ncb; j++) fprintf(stderr, " %08x", cbs[j]);
                fprintf(stderr, "\n");
            }
            memcpy(sig_ready, sig_cur, sizeof sig_cur); sig_ready_n = sig_cur_n;
            albw_overlay_textures(sig_ready, sig_ready_n, sig_covered);
        }
        sig_cur_n = sig_covered = 0;
        rec_on = 0; rec_n = 0; rec_draws = 0;
        if (g_pica_eye_log && !after_right && left_eye_next) fprintf(stderr, "eyes: the touch screen's picture after a draw taken for a new frame's\n");
        left_eye_next = 1; after_right = 0;
    }
    pthread_mutex_unlock(&P);
}
int pica_touch_viewport(void) { return f24(regs[0x041]) == 120.f && f24(regs[0x043]) == 160.f; }   /* (frame_interp.c) */
/* a draw right after the right eye was sent out: one into the whole top screen begins a new frame, without the touch
   screen's (the game behind). What was kept since is no touch screen's, and the HUD's frame (pica_sw.c) ends here. */
static void top_frame_begins(void) {
    if (f24(regs[0x041]) != 120.f || f24(regs[0x043]) != 200.f || (regs[0x11E] & 0x7ff) != 240 || ((regs[0x11E] >> 12) & 0x3ff) + 1 != 400) return;
    after_right = 0; left_eye_next = 1;
    rec_on = 0; rec_n = 0; rec_draws = 0; sig_cur_n = sig_covered = 0;
    { extern unsigned g_pica_ui_frame; g_pica_ui_frame++; }
    if (!g_frames_no_touch++) fprintf(stderr, "pica: the game leaves its touch screen out of a frame when it falls behind (its menus stay from the frame before)\n");
}

/* The touch screen's draws replayed a frame later (overlay_replay, hud_replay) read their vertices from copies taken as
   its lists were recorded: the game writes its next frame's into the same buffers meanwhile (the stocked item's quad,
   which bounces after a coin is taken, came out collapsed to a sliver in some frames, 2026-12-06). Each draw's recorded
   writes point the buffer registers at the copy around it and put them back after. Two areas after frame
   interpolation's copies (FI_VTX_PA): the frame being recorded and the one kept (rec_ready). */
#define TOUCH_VTX_PA   (FI_VTX_PA + 3u * FI_VTX_AREA)
#define TOUCH_VTX_AREA 0x20000u
static void rec_draw(uint32_t id, uint32_t value, uint32_t mask) {
    extern int pica_buffers_copy(int indexed, uint32_t at_pa, uint32_t room, uint32_t *used, uint32_t loff[12], uint32_t *ioff);
    uint32_t loff[12], ioff, used;
    const uint32_t at = TOUCH_VTX_PA + (uint32_t)touch_area * TOUCH_VTX_AREA + touch_used;
    static int off_ = -1; if (off_ < 0) off_ = getenv("PWR_ALBW_NO_TOUCH_COPY") != NULL;
    if (off_ || touch_used >= TOUCH_VTX_AREA || !pica_buffers_copy(id == 0x22F, at, TOUCH_VTX_AREA - touch_used, &used, loff, &ioff)) {
        rec_push(id, value, mask);
        return;
    }
    touch_used += used;
    const uint32_t b200 = regs[0x200], b227 = regs[0x227];
    rec_push(0x200, (b200 & ~0x1fffffffu) | (at >> 3), 0xf);
    if (id == 0x22F) rec_push(0x227, (b227 & 0xf0000000u) | ioff, 0xf);
    for (int l = 0; l < 12; l++) if (loff[l] != (regs[0x203 + 3 * l] & 0x0fffffffu)) rec_push(0x203 + 3 * l, (regs[0x203 + 3 * l] & 0xf0000000u) | loff[l], 0xf);
    rec_push(id, value, mask);
    rec_push(0x200, b200, 0xf);
    if (id == 0x22F) rec_push(0x227, b227, 0xf);
    for (int l = 0; l < 12; l++) rec_push(0x203 + 3 * l, regs[0x203 + 3 * l], 0xf);
}
static void pica_overlay_rec(uint32_t id, uint32_t value, uint32_t mask) {
    /* (write_reg and pica_run_buf ask first: rec_on, and neither replay) */
    if (RARE(id == 0x22E || id == 0x22F)) { rec_draw(id, value, mask); return; }
    if (id < 0x238 || id > 0x23D) rec_push(id, value, mask);   /* (jumps are followed: their targets' writes come in order) */
}
