/* dsp::DSP: HLE of the audio DSP firmware's host interface.
 * The sound library loads a DSP component, registers interrupt events, then talks over pipe 2 ("audio"): it writes a
 * 4-byte state change (0 = initialize) and reads back {u16 count = 15, u16 address[15]}, the DSP word addresses of the
 * shared structures (frame counter, source configurations, ...). Those live in two double-buffered regions of DSP RAM
 * (guest 0x1FF50000 and 0x1FF70000; DSP word address a <-> guest (a << 1) + 0x1FF40000). Every audio frame
 * (160 samples at 32728 Hz, ~4.9 ms) the DSP bumps the frame counter and raises the pipe-2 interrupt.
 * Each tick the DSP reads the source configurations of the region the
 * application wrote last (the one with the higher frame counter, which the application writes, not the DSP), advances
 * every enabled source through its buffer queue by 160 * rate_multiplier input samples, and writes the source statuses
 * (enabled, buffer position, current/last buffer id, sync count) into the other region. The title screen's clock follows
 * the music stream position read from there. The sources are also decoded (PCM8/PCM16/DSP-ADPCM, linear resampling), mixed with their
 * gains into the three intermediate mixes (main, aux A/B, see dsp_tick), combined into 160 stereo frames per tick, and played through SDL
 * (unless --mute; PWR_DSP_WAV=<file> writes the mix to a WAV file even when muted). The sources' filters, the DSP's delay
 * and reverb and its soft limiter follow measurements of the DSP's own firmware (2026-12-12, issue #5). Structure layout: see Azahar audio_core/hle/shared_memory.h (read only). */
#include "kernel.h"
#include "gpu.h"
#include <SDL.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define HDR(id, normal, translate) (((uint32_t)(id) << 16) | ((normal) << 6) | (translate))
#define DSP_REGION0 0x1FF50000u
#define DSP_REGION1 0x1FF70000u
#define N_STRUCTS 15
#define N_SRC 24
#define CFG_OFF 0x3D24u                  /* source_configurations in a region: 24 x 192 bytes */
#define STAT_OFF 0x0D00u                 /* source_statuses: 24 x 12 bytes */
#define CNT_OFF 0x7FFEu                  /* frame counter */
#define MAXQ 16
#define COEF_OFF 0x4F24u                 /* adpcm_coefficients: 24 x 16 s16 */
#define DSPCFG_OFF 0x2860u               /* dsp_configuration (master volume at +4, aux return volumes +8/+0xC, aux bus enables +0x28/+0x2A) */
#define IMIX_OFF 0x2924u                 /* intermediate_mix_samples: aux A then aux B, s32 [4 channels][160] each (plain little endian) */
extern int g_mute;
extern double albw_test_clock(double t0);   /* input.c (tests) */

#include "state.h"
static pthread_mutex_t D = PTHREAD_MUTEX_INITIALIZER;
static KObject *pipe_irq[4];          /* event registered for (interrupt 2 = pipe, channel n) */
static KObject *sem_event;            /* GetSemaphoreEventHandle */
static int running;                   /* initialized through the audio pipe */
static uint8_t pipe2_out[64]; static uint32_t pipe2_len;
static uint16_t frame;
static int dsp_dbg = -1;             /* PWR_DSP_TRACE */

static void audio_pipe_write(const uint8_t *buf, uint32_t size) {
    if (size < 1) return;
    uint32_t state = buf[0];
    k_trace("dsp: audio pipe state change %u", state);
    if (state == 0 || state == 2) {   /* initialize / wakeup: report the structure addresses */
        running = 1;
        pipe2_out[0] = N_STRUCTS; pipe2_out[1] = 0;
        for (int i = 0; i < N_STRUCTS; i++) {
            static const uint16_t addr[N_STRUCTS] = { 0xBFFF, 0x9E92, 0x8680, 0xA792, 0x9430, 0x8400, 0x8540, 0x9492,
                                                       0x8710, 0x8410, 0xA912, 0xAA12, 0xAAD2, 0xAC52, 0xAC5C };
            uint16_t a = addr[i];
            pipe2_out[2 + 2 * i] = (uint8_t)a; pipe2_out[3 + 2 * i] = (uint8_t)(a >> 8);
        }
        pipe2_len = 2 + 2 * N_STRUCTS;
    } else running = 0;
    if (pipe_irq[2]) k_signal(pipe_irq[2]);
}

typedef struct { uint32_t len, pos, va; uint16_t id; uint8_t loop, from_queue, played, fmt, stereo, ad_dirty; int16_t yn[2]; } Buf;
typedef struct {
    int enabled, buffer_update, have_cur, starved;
    uint16_t sync, cur_id, last_id;
    float rate, gain[3][4], gstart[3][4];   /* gain[mix]: intermediate mixes 0 (main), 1 and 2 (aux A/B); each left/right front, left/right rear */
    int ramp[3];                         /* gains changed: ramp from gstart over this frame, as the DSP does */
    uint8_t fmt, stereo;                 /* 0 PCM8, 1 PCM16, 2 ADPCM; channels (2 = stereo) */
    Buf q[MAXQ]; int nq;                 /* queued buffers, lowest id first */
    Buf cur; double cur_pos;             /* current buffer and samples consumed in it */
    int ci; int c0[2], c1[2];            /* integer sample index whose value is c0 (c1 = the one before), for linear interpolation */
    int af_idx, af_next, yn1, yn2, ys1, ys2; int16_t af[14]; int16_t coef[16];   /* ADPCM: decoded frame, history (ys = at the buffer start), coefficients */
    double dc_sum; unsigned dc_n;        /* PWR_DSP_DC (a test): its samples' sum and count over the last second */
} Src;
static Src src[N_SRC];
/* A source's "current buffer changed" flag (buffer_update) is the application's only word that a buffer finished: it
   stays set until an interrupt has carried it (upd_sent) and the application has since finished two frames of its own
   (its frame counter; upd_cnt, the one then). Cleared as soon as an interrupt carried it, it was lost when the next
   tick came before the application's sound thread had read the statuses (that thread late): the application then took
   the finished buffer for the one playing until the next change, that source behind its stream's other channels (see
   albw/sound_fixes.cpp). Seen twice, the flag is harmless: the buffers before the current one are gone by then. Kept
   apart from Src (save states keep Src as it is). PWR_DSP_UPDATE_ONCE=1: as before. */
static uint16_t upd_cnt[N_SRC]; static uint8_t upd_sent[N_SRC];
static void set_update(Src *s) { s->buffer_update = 1; upd_sent[s - src] = 0; }
/* A source whose queue ran dry waits for the application's next buffer (below), but the 3DS's DSP does not wait: its
   sources keep time. What it waited (input samples: dry_debt) is skipped when the buffer comes, so the channels of a
   stream (a source each) stay together: fed a frame apart while the game ran late (as it saved at the weathervane),
   they ran dry for different times and came back out of step by the difference (and see albw/sound_fixes.cpp).
   PWR_DSP_DRY_WAIT=1: as before (no skip). */
static double dry_debt[N_SRC];
static int dequeue(Src *s, int cont);

/* A source's filters, run on its resampled samples before its gains, as the 3DS's DSP does: the "simple" one (one pole)
   and the biquad, either or both, with the game's coefficients. Kept apart from Src (save states keep Src as it is).
   PWR_DSP_NOFILTER=1: as before (2026-12-12), without them. */
typedef struct { uint8_t simple, biquad; int16_t b0, a1, b[3], a[2]; int y1[2], bx[2][2], by[2][2]; } Filt;
static Filt filt[N_SRC];
static void filt_enable(Filt *f, int on) {   /* one that is off forgets its coefficients and its past */
    f->simple = on & 1; f->biquad = (on >> 1) & 1;
    if (!f->simple) { f->b0 = f->a1 = 0; memset(f->y1, 0, sizeof f->y1); }
    if (!f->biquad) { memset(f->b, 0, sizeof f->b); memset(f->a, 0, sizeof f->a); memset(f->bx, 0, sizeof f->bx); memset(f->by, 0, sizeof f->by); }
}
static void src_skip(Src *s, double n) {   /* through the queued buffers; what is past the last one is lost */
    for (int guard = 0; n > 0 && guard < 32; guard++) {
        const double left = (double)s->cur.len - s->cur_pos;
        if (n < left) { s->cur_pos += n; return; }
        if (left > 0) n -= left;
        s->cur_pos = s->cur.len; s->have_cur = 0;
        if (!dequeue(s, 0)) return;
    }
}
static float dsp_vol[3] = { 1.0f, 0.0f, 0.0f }; static int dsp_aux_on[2];   /* the mixer's volumes and aux buses (dsp_tick) */
void dsp_hang_report(void) {
    fprintf(stderr, "hang: dsp running %d frame %u pipe irq events", running, frame);
    for (int i = 0; i < 4; i++) fprintf(stderr, " %s", pipe_irq[i] ? (pipe_irq[i]->signaled ? "signaled" : "clear") : "-");
    fprintf(stderr, ", semaphore event %s\n", sem_event ? (sem_event->signaled ? "signaled" : "clear") : "-");
}

static uint32_t dsp32(uint32_t a) { uint32_t v = rd32(a); return (v << 16) | (v >> 16); }   /* DSP words are half-swapped */
static void dsp_w32(uint32_t a, uint32_t v) { wr32(a, (v << 16) | (v >> 16)); }

static void q_push(Src *s, Buf b) {
    if (s->nq >= MAXQ) return;
    int i = s->nq++;
    while (i > 0 && s->q[i - 1].id > b.id) { s->q[i] = s->q[i - 1]; i--; }
    s->q[i] = b;
}

static int clamp16(int v) { return v > 32767 ? 32767 : v < -32768 ? -32768 : v; }

/* the sample with index i of the current buffer (stereo: l, r; mono: both the same), decoded on demand; ADPCM is decoded forward only */
static void fetch(Src *s, int i, int out[2]) {
    const Buf *b = &s->cur;
    if (!b->va || i < 0 || (uint32_t)i >= b->len) { out[0] = out[1] = 0; return; }
    if (b->fmt == 2) {
        int fi = i / 14;
        if (fi < s->af_idx) { s->af_next = 0; s->yn1 = s->ys1; s->yn2 = s->ys2; s->af_idx = -1; }
        while (s->af_next <= fi) {       /* DSP-ADPCM: 8-byte frames, header (predictor, scale) + 14 nibbles */
            uint32_t a = b->va + 8u * (uint32_t)s->af_next; uint8_t h = g_mem[a]; int sc = 1 << (h & 15), ix = (h >> 4) & 7;
            int c1 = s->coef[2 * ix], c2 = s->coef[2 * ix + 1];
            for (int k = 0; k < 14; k++) {
                uint8_t by = g_mem[a + 1 + (uint32_t)k / 2]; int n = (k & 1) ? (by & 15) : (by >> 4); if (n >= 8) n -= 16;
                int v = clamp16((((sc * n) << 11) + 0x400 + c1 * s->yn1 + c2 * s->yn2) >> 11);
                s->af[k] = (int16_t)v; s->yn2 = s->yn1; s->yn1 = v;
            }
            s->af_idx = s->af_next++;
        }
        out[0] = out[1] = s->af[i % 14]; return;
    }
    int ch = b->stereo == 2 ? 2 : 1;
    for (int c = 0; c < 2; c++) {
        uint32_t idx = (uint32_t)i * (uint32_t)ch + (uint32_t)(ch == 2 ? c : 0);
        out[c] = b->fmt == 1 ? (int16_t)(g_mem[b->va + idx * 2] | g_mem[b->va + idx * 2 + 1] << 8) : (int)(int8_t)g_mem[b->va + idx] * 256;
    }
}

/* the current buffer was just chosen: prime the decoder and the interpolator. ADPCM history comes from the buffer only when the
 * application marked it (adpcm_dirty); otherwise decoding continues from the previous buffer, as one stream split in buffers.
 * cont: the previous buffer was playing right up to this one, so its last sample is the interpolator's previous sample */
static void start_cur(Src *s, int cont) {
    if (s->cur.ad_dirty) { s->yn1 = s->cur.yn[0]; s->yn2 = s->cur.yn[1]; }
    s->ys1 = s->yn1; s->ys2 = s->yn2; s->af_idx = -1; s->af_next = 0;
    int prev[2] = { s->c0[0], s->c0[1] };
    s->ci = (int)s->cur_pos; fetch(s, s->ci, s->c0);
    s->c1[0] = cont ? prev[0] : s->c0[0]; s->c1[1] = cont ? prev[1] : s->c0[1];
}

static int dequeue(Src *s, int cont) {
    if (!s->nq) return 0;
    Buf b = s->q[0]; memmove(s->q, s->q + 1, (size_t)(--s->nq) * sizeof(Buf));
    s->cur = b; s->have_cur = 1; s->cur_id = b.id; s->last_id = 0;
    s->cur_pos = b.played ? 0 : b.pos;
    if (b.from_queue && !b.played) set_update(s);
    if (b.loop) { b.played = 1; q_push(s, b); }
    start_cur(s, cont);
    return 1;
}

static void src_parse(Src *s, uint32_t c, uint32_t coef) {
    uint32_t dirty = rd32(c);
    if (!dirty) return;
    if (dirty & (1u << 29)) { memset(s, 0, sizeof *s); s->rate = 1.0f; s->stereo = 1; dry_debt[s - src] = 0; }
    if (dirty & (1u << 4)) s->nq = 0;
    if (dirty & (1u << 16)) s->enabled = g_mem[c + 0xA0] != 0;
    if (dirty & (1u << 28)) s->sync = (uint16_t)rd16(c + 0xA2);
    if (dirty & (1u << 2)) for (int k = 0; k < 16; k++) s->coef[k] = (int16_t)rd16(coef + 2u * (uint32_t)k);   /* only when marked: the other region's copy is stale */
    if (dirty & (1u << 18)) { float r; memcpy(&r, g_mem + c + 0x34, 4); s->rate = r > 0 ? r : 1.0f; }
    Filt *f = &filt[s - src];
    if (dirty & (1u << 29)) filt_enable(f, 0);
    if (dsp_dbg > 0 && (dirty & (1u << 17))) fprintf(stderr, "dsp: frame %u src %d interpolation %d %02x rate %.3f\n", frame, (int)(s - src), g_mem[c + 0x38], g_mem[c + 0x39], s->rate);
    if (dirty & (1u << 22)) filt_enable(f, (int)rd16(c + 0x3A) & 3);
    if (dirty & (1u << 23)) { f->b0 = (int16_t)rd16(c + 0x3C); f->a1 = (int16_t)rd16(c + 0x3E); }
    if (dirty & (1u << 24)) {            /* a2, a1, b2, b1, b0 */
        f->a[1] = (int16_t)rd16(c + 0x40); f->a[0] = (int16_t)rd16(c + 0x42);
        f->b[2] = (int16_t)rd16(c + 0x44); f->b[1] = (int16_t)rd16(c + 0x46); f->b[0] = (int16_t)rd16(c + 0x48);
    }
    if (dsp_dbg > 0 && (dirty & (7u << 22)))
        fprintf(stderr, "dsp: frame %u src %d filters %d%d simple b0 %d a1 %d biquad b %d %d %d a %d %d\n", frame, (int)(s - src),
                f->simple, f->biquad, f->b0, f->a1, f->b[0], f->b[1], f->b[2], f->a[0], f->a[1]);
    for (int m = 0; m < 3; m++) if (dirty & (1u << (25 + m))) {   /* gain_0/1/2_dirty */
        if (dsp_dbg > 0) { float g[4]; memcpy(g, g_mem + c + 4 + 16u * (uint32_t)m, 16);
            if (memcmp(g, s->gain[m], 16)) fprintf(stderr, "dsp: frame %u src %d gain %d: %.3f %.3f %.3f %.3f\n", frame, (int)(s - src), m, g[0], g[1], g[2], g[3]); }
        if (!s->ramp[m]) memcpy(s->gstart[m], s->gain[m], 16);
        memcpy(s->gain[m], g_mem + c + 4 + 16u * (uint32_t)m, 16); s->ramp[m] = 1;
    }
    if (dirty & (1u << 30 | 3u)) { uint16_t f = (uint16_t)rd16(c + 0xB4); s->stereo = f & 3; s->fmt = (uint8_t)((f >> 2) & 3); }
    uint32_t play_pos = (dirty & (1u << 21)) ? dsp32(c + 0xA4) : 0;
    if (dirty & (1u << 30)) {            /* embedded buffer */
        uint32_t len = dsp32(c + 0xB0);
        if ((int32_t)len >= 0) {
            Buf b = { len, play_pos, pa_to_va(dsp32(c + 0xAC)), (uint16_t)rd16(c + 0xBE), (uint8_t)((rd16(c + 0xBC) >> 1) & 1), 0, 0, s->fmt, s->stereo, (uint8_t)(rd16(c + 0xBC) & 1),
                      { (int16_t)rd16(c + 0xB8), (int16_t)rd16(c + 0xBA) } };
            q_push(s, b);
        }
    }
    if (dirty & (1u << 19)) {            /* buffer queue */
        uint32_t bd = rd16(c + 0x4A);
        for (int i = 0; i < 4; i++) if (bd & (1u << i)) {
            uint32_t o = c + 0x4C + 20u * (uint32_t)i, len = dsp32(o + 4);
            if ((int32_t)len >= 0) {
                Buf b = { len, 0, pa_to_va(dsp32(o)), (uint16_t)rd16(o + 0x10), g_mem[o + 0xF] != 0, 1, 0, s->fmt, s->stereo, g_mem[o + 0xE],
                          { (int16_t)rd16(o + 0xA), (int16_t)rd16(o + 0xC) } };
                q_push(s, b);
            }
        }
        wr16(c + 0x4A, 0);
    }
    wr32(c, 0);                          /* the DSP clears the dirty flags it handled */
}

static int32_t mixq[3][160][4];          /* this tick's intermediate mixes (main, aux A, aux B), 4 channels each */

static int biquad(Filt *f, int c, int x) {
    int *px = f->bx[c], *py = f->by[c];
    const int y = clamp16((int)(((int64_t)f->b[0] * x + (int64_t)f->b[1] * px[0] + (int64_t)f->b[2] * px[1]
                                 + (int64_t)f->a[0] * py[0] + (int64_t)f->a[1] * py[1]) >> 14));
    px[1] = px[0]; px[0] = x; py[1] = py[0]; py[0] = y;
    return y;
}
/* one audio frame of a source: advance 160 output samples (160 * rate input samples), mix them into the three intermediate mixes
 * with their gains (a stereo source feeds its left sample to channels 0/2, right to 1/3; gains that changed ramp over the frame) */
static void src_frame(Src *s) {
    const int si = (int)(s - src);
    Filt *f = &filt[si];
    static int nofilt = -1; if (nofilt < 0) nofilt = getenv("PWR_DSP_NOFILTER") != NULL;
    static int wait_only = -1; if (wait_only < 0) wait_only = getenv("PWR_DSP_DRY_WAIT") != NULL;
    if (!s->have_cur) {
        const int was = s->starved;
        if (dequeue(s, 0)) {
            s->starved = 0;
            if (dry_debt[si] > 0 && !wait_only) {
                static int told;
                if (told < 12 && ++told)
                    fprintf(stderr, "dsp: source %d ran dry for %d frames (the game fed it late): it went on as far, as the 3DS's DSP does%s\n",
                            si, was, told == 12 ? " (no more of these)" : "");
                src_skip(s, dry_debt[si]);
            }
            dry_debt[si] = 0;
            if (!s->have_cur) return;   /* (dry again) */
        }
        else {
            /* the application feeds buffers from its own threads, which can lag the host's fixed audio clock by more than the
             * hardware would allow: wait a little for the next buffer instead of ending the stream at once */
            if (s->starved++ < 40) { if (s->cur.len) dry_debt[si] += 160.0 * s->rate; return; }
            dry_debt[si] = 0;
            s->enabled = 0; set_update(s); s->last_id = s->cur_id; s->cur_id = 0; return;
        }
    }
    for (int k = 0; k < 160; k++) {
        int guard = 0;
        while (s->cur_pos >= s->cur.len && guard++ < 8) { s->have_cur = 0; if (!dequeue(s, 1)) break; }
        if (!s->have_cur) { dry_debt[si] += (160 - k) * (double)s->rate; break; }   /* (ran dry within this frame) */
        if (s->cur_pos >= s->cur.len) break;
        int fl = (int)s->cur_pos;
        while (s->ci < fl) { s->c1[0] = s->c0[0]; s->c1[1] = s->c0[1]; s->ci++; fetch(s, s->ci, s->c0); }
        float fr = (float)(s->cur_pos - fl), l = (float)s->c1[0] + (float)(s->c0[0] - s->c1[0]) * fr, r = (float)s->c1[1] + (float)(s->c0[1] - s->c1[1]) * fr;
        if (f->simple && !nofilt) {
            l = (float)(f->y1[0] = clamp16((f->b0 * (int)l + f->a1 * f->y1[0]) >> 15));
            r = (float)(f->y1[1] = clamp16((f->b0 * (int)r + f->a1 * f->y1[1]) >> 15));
        }
        if (f->biquad && !nofilt) { l = (float)biquad(f, 0, (int)l); r = (float)biquad(f, 1, (int)r); }
        s->dc_sum += l; s->dc_n++;
        float t = (float)k / 159.f;
        for (int m = 0; m < 3; m++) {
            const float *g = s->gain[m], *g0 = s->gstart[m];
            if (!s->ramp[m] && !g[0] && !g[1] && !g[2] && !g[3]) continue;
            float a0 = s->ramp[m] ? g0[0] + (g[0] - g0[0]) * t : g[0], a1 = s->ramp[m] ? g0[1] + (g[1] - g0[1]) * t : g[1];
            float a2 = s->ramp[m] ? g0[2] + (g[2] - g0[2]) * t : g[2], a3 = s->ramp[m] ? g0[3] + (g[3] - g0[3]) * t : g[3];
            mixq[m][k][0] += (int32_t)(l * a0); mixq[m][k][1] += (int32_t)(r * a1); mixq[m][k][2] += (int32_t)(l * a2); mixq[m][k][3] += (int32_t)(r * a3);
        }
        s->cur_pos += s->rate;
    }
    for (int m = 0; m < 3; m++) if (s->ramp[m]) { s->ramp[m] = 0; memcpy(s->gstart[m], s->gain[m], 16); }
    if (s->have_cur && s->cur_pos >= s->cur.len) { s->have_cur = 0; if (!dequeue(s, 1)) { /* queue ran dry exactly now: next tick starves */ } }
}

/* ---- the aux buses' effects (2026-12-12, issue #5): a delay and a reverb for each bus, which the DSP runs itself ----
 * What the sources send to a bus comes back only through its effect, or through the application (aux_on): a bus with
 * neither is silent. Both effects were measured on the DSP's own firmware (impulses and noise; this follows it to within
 * its 16-bit rounding). The game sets them once, at its start; a source's sends are its gains 1 and 2. Merged into a wall,
 * it sends the music to both at more than its own level, and cuts its lows with the filter: as it was before (the sends added
 * as they are, no filters), the music came out at full bass and some 20 dB too loud.
 * PWR_DSP_NOFX=1: as before, the sends added as they are. */
typedef struct { float *v; int n, at; } Line;       /* a delay line: n samples of 4 channels; at: the oldest one */
typedef struct {
    int on; float fb, la, lb, lp[4]; Line line;     /* delay: its output (low-passed) fed back negated */
    int r_on; float early, late, ap, c1, c2, ra, rb, rlp[4];   /* reverb */
    Line le, lp_, l1, l2, la_;                      /* ... the early reflection, the pre-delay, the two combs, the all-pass */
} Fx;
static Fx fx[2];
static uint16_t fx_cfg[2][36];                      /* as the game set them (delay's 10 words, reverb's 26), for the save state */
static void line_set(Line *l, int frames) {
    const int n = frames < 1 ? 160 : frames > 400 ? 400 * 160 : frames * 160;
    if (l->n != n) { free(l->v); l->v = malloc(sizeof(float) * 4u * (size_t)n); l->n = l->v ? n : 0; }
    if (l->v) memset(l->v, 0, sizeof(float) * 4u * (size_t)l->n);
    l->at = 0;
}
static void line_next(Line *l) { if (++l->at >= l->n) l->at = 0; }
static void fx_set_delay(Fx *f, const uint16_t *w) {
    f->on = w[1] != 0; memset(f->lp, 0, sizeof f->lp);
    f->fb = (int16_t)w[7] / 128.f; f->la = (int16_t)w[8] / 128.f; f->lb = (int16_t)w[9] / 128.f;
    if (f->on) { line_set(&f->line, w[6]); f->on = f->line.n > 0; }
}
static void fx_set_reverb(Fx *f, const uint16_t *w) {
    f->r_on = w[1] != 0; memset(f->rlp, 0, sizeof f->rlp);
    f->early = (int16_t)w[19] / 128.f; f->late = (int16_t)w[20] / 128.f; f->ap = (int16_t)w[21] / 128.f;
    f->c1 = (int16_t)w[22] / 128.f; f->c2 = (int16_t)w[23] / 128.f; f->ra = (int16_t)w[24] / 128.f; f->rb = (int16_t)w[25] / 128.f;
    if (f->r_on) {
        line_set(&f->le, w[14]); line_set(&f->lp_, w[15]); line_set(&f->l1, w[16]); line_set(&f->l2, w[17]); line_set(&f->la_, w[18]);
        f->r_on = f->le.n && f->lp_.n && f->l1.n && f->l2.n && f->la_.n;
    }
}
static void fx_quiet(void) {                        /* the echoes still on their way are dropped (a save state was loaded) */
    for (int b = 0; b < 2; b++) {
        Line *l[6] = { &fx[b].line, &fx[b].le, &fx[b].lp_, &fx[b].l1, &fx[b].l2, &fx[b].la_ };
        for (int i = 0; i < 6; i++) if (l[i]->v) memset(l[i]->v, 0, sizeof(float) * 4u * (size_t)l[i]->n);
        memset(fx[b].lp, 0, sizeof fx[b].lp); memset(fx[b].rlp, 0, sizeof fx[b].rlp);
    }
}
static float fz(float v) { return v > -1e-9f && v < 1e-9f ? 0.f : v; }   /* (a fading echo ends: no denormals) */
static void fx_run(Fx *f, int32_t mix[160][4]) {    /* this frame's sends in, what the effects make of them out */
    for (int k = 0; k < 160; k++) {
        for (int c = 0; c < 4; c++) {
            const float x = (float)mix[k][c]; float y = 0;
            if (f->on) {
                float *d = &f->line.v[f->line.at * 4 + c];
                f->lp[c] = fz(f->la * *d + f->lb * f->lp[c]);
                *d = fz(x - f->fb * f->lp[c]); y += f->lp[c];
            }
            if (f->r_on) {
                float *e = &f->le.v[f->le.at * 4 + c], *p = &f->lp_.v[f->lp_.at * 4 + c], *d1 = &f->l1.v[f->l1.at * 4 + c];
                float *d2 = &f->l2.v[f->l2.at * 4 + c], *a = &f->la_.v[f->la_.at * 4 + c];
                const float er = *e, in = *p, o1 = *d1, o2 = *d2, oa = *a;
                *e = x; *p = x; *d1 = fz(in + f->c1 * o1); *d2 = fz(in + f->c2 * o2);
                f->rlp[c] = fz(f->ra * (o1 - o2) + f->rb * f->rlp[c]);
                const float v = fz(f->rlp[c] + f->ap * oa); *a = v;
                y += f->early * er + f->late * (oa - f->ap * v);
            }
            mix[k][c] = (int32_t)y;
        }
        if (f->on) line_next(&f->line);
        if (f->r_on) { line_next(&f->le); line_next(&f->lp_); line_next(&f->l1); line_next(&f->l2); line_next(&f->la_); }
    }
}

/* ---- audio output: a ring of stereo s16 frames filled by dsp_tick, drained by SDL's audio thread ---- */
#define RING 16384                       /* frames (~0.5 s) */
static int16_t ring[RING][2];
static volatile unsigned rhead, rtail;   /* produced / consumed, free-running */
static volatile unsigned a_underruns, a_dropped;   /* device ran dry while playing / frames skipped because the device fell behind */
static volatile unsigned a_taken, a_skips;         /* frames the device asked for / times it skipped ahead */
static SDL_AudioDeviceID adev;
static FILE *wavf; static uint32_t wav_frames;

#define PREFILL 1600                     /* frames (~50 ms) collected before playback starts or resumes after an underrun */
#define TARGET_FILL 2048.0               /* frames (~63 ms) the DSP clock keeps in the ring while playing */
#define BEHIND 8192u                     /* frames (~250 ms) in the ring: the device fell behind; on to TARGET_FILL, over FADE frames */
#define FADE 256u
static volatile float volume = 1.f;   /* the settings overlay's Volume (--volume) */
void dsp_set_volume(float v) { volume = v < 0 ? 0 : v > 1 ? 1 : v; }
static void audio_cb(void *u, Uint8 *stream, int len) {
    (void)u; int16_t *o = (int16_t *)stream; int n = len / 4; static int playing; const float g = volume;
    {   /* PWR_AUDIO_LATE=<n>:<ms> (a test): every n-th call that much late, as with a device whose signals come unevenly */
        static int every = -1, ms, k; if (every < 0) { const char *e = getenv("PWR_AUDIO_LATE"); every = 0; if (e && sscanf(e, "%d:%d", &every, &ms) != 2) every = 0; }
        if (every > 0 && ++k % every == 0) SDL_Delay((Uint32)ms);
    }
    a_taken += (unsigned)n;
    if (!playing && rhead - rtail >= PREFILL) playing = 1;
    if (playing && rhead - rtail > BEHIND && n >= (int)FADE) {   /* late by more than that stays late: on to the newest sound, the two faded into one another */
        const unsigned from = rtail, to = rhead - (unsigned)TARGET_FILL;
        for (unsigned i = 0; i < FADE; i++) for (int c = 0; c < 2; c++) {
            const float w = (float)i / FADE;
            o[2 * i + c] = (int16_t)(((1 - w) * ring[(from + i) % RING][c] + w * ring[(to + i) % RING][c]) * g);
        }
        a_dropped += to - from; a_skips++; rtail = to + FADE; o += 2 * FADE; n -= (int)FADE;
    }
    for (int i = 0; i < n; i++) {
        if (playing && rtail != rhead) { o[2 * i] = (int16_t)(ring[rtail % RING][0] * g); o[2 * i + 1] = (int16_t)(ring[rtail % RING][1] * g); rtail++; }
        else { if (playing) a_underruns++; o[2 * i] = o[2 * i + 1] = 0; playing = 0; }
    }
}

void dsp_close_wav(void) {   /* also main.c, which ends without atexit on Linux */
    if (!wavf) return;
    uint32_t data = wav_frames * 4, rate = 32728, br = rate * 4, v;
    fseek(wavf, 4, SEEK_SET); v = 36 + data; fwrite(&v, 4, 1, wavf);
    fseek(wavf, 40, SEEK_SET); fwrite(&data, 4, 1, wavf); (void)br;
    fclose(wavf); wavf = NULL;
}

/* Windows: SDL's usual output (WASAPI) writes one 10 ms block each time the device signals, so a signal that came late, or
 * two that came as one, is a block that is never made up: a gap, and the device takes less sound than it plays. With a
 * thread 14 ms late every third time it takes 83% of it, as a Logitech G733 (a wireless headset) did for 18 s in #5's log:
 * choppy, and half a second late once the ring was full. SDL's DirectSound output keeps up in that test. A device that
 * takes under 97% in two of three seconds is opened again through it, and the settings keep that ([native]
 * audio_directsound; overlay_host.cpp). One that is gone (a headset switched off, a TV asleep) is SDL's to bring back, and if
 * none opens, it is tried again every 3 s. PWR_AUDIO_STAY=1: never; SDL_AUDIODRIVER set (the tests' dummy) neither. */
static volatile int a_direct;                       /* 1: DirectSound */
static volatile int a_direct_new;                   /* chosen in this session, not saved yet */
void dsp_set_directsound(int on) { a_direct = on; }
int dsp_take_directsound_new(void) { const int n = a_direct_new; a_direct_new = 0; return n; }
static void audio_open_device(int quiet);
static void audio_watch(double now) {               /* the DSP clock's thread, every tick */
#ifdef _WIN32
    static double t0, tried; static unsigned taken0, hist; static int stay = -1;
    if (stay < 0) stay = getenv("PWR_AUDIO_STAY") != NULL || (getenv("SDL_AUDIODRIVER") && !getenv("PWR_AUDIO_LATE"));
    if (!adev && tried && now - tried > 3) { tried = now; audio_open_device(1); t0 = 0; }
    if (!adev || a_direct || stay) return;
    if (SDL_GetAudioDeviceStatus(adev) != SDL_AUDIO_PLAYING) { t0 = 0; return; }
    if (!t0 || now - t0 > 3) { t0 = now; taken0 = a_taken; hist = 0; return; }   /* (just opened; the PC slept) */
    if (now - t0 < 1) return;
    const double part = (a_taken - taken0) / ((now - t0) * 32728.0);
    t0 = now; taken0 = a_taken;
    hist = (hist << 1 | (part < 0.97)) & 7u;
    if (hist != 3u && hist != 5u && hist != 6u && hist != 7u) return;
    fprintf(stderr, "pwr: audio: the output took %.0f%% of the sound in the last second (late again and again): opening it again through DirectSound\n", part * 100);
    SDL_AudioDeviceID was = adev; adev = 0; SDL_CloseAudioDevice(was); SDL_QuitSubSystem(SDL_INIT_AUDIO);
    a_direct = 1; tried = now; audio_open_device(0);
    if (adev) a_direct_new = 1;
    else { a_direct = 0; stay = 1; audio_open_device(0); }   /* (no DirectSound: as it was) */
#else
    (void)now;
#endif
}

static void audio_open(void) {
    static int done; if (done) return; done = 1;
    const char *w = getenv("PWR_DSP_WAV");
    if (w && (wavf = fopen(w, "wb"))) {
        uint8_t h[44] = { 'R','I','F','F',0,0,0,0,'W','A','V','E','f','m','t',' ',16,0,0,0,1,0,2,0, 0xD8,0x7F,0,0, 0x60,0xFF,1,0, 4,0,16,0, 'd','a','t','a',0,0,0,0 };
        fwrite(h, 1, 44, wavf); atexit(dsp_close_wav);
    }
    if (g_mute) {   /* PWR_DSP_DUMMY_TEST=1: exercise the SDL path while muted, on SDL's dummy driver (cannot make a sound) */
        if (!getenv("PWR_DSP_DUMMY_TEST")) return;
        SDL_setenv("SDL_AUDIODRIVER", "dummy", 1);
    }
    audio_open_device(0);
    if (!adev && a_direct) { a_direct = 0; audio_open_device(0); }
}
static void audio_open_device(int quiet) {
#ifdef _WIN32
    SDL_SetHint(SDL_HINT_AUDIODRIVER, a_direct ? "directsound" : NULL);   /* (SDL_AUDIODRIVER in the environment goes first) */
#endif
    if (SDL_InitSubSystem(SDL_INIT_AUDIO)) { if (!quiet) fprintf(stderr, "dsp: SDL audio: %s\n", SDL_GetError()); return; }
    SDL_AudioSpec want = { .freq = 32728, .format = AUDIO_S16SYS, .channels = 2, .samples = 512, .callback = audio_cb }, got;
    adev = SDL_OpenAudioDevice(NULL, 0, &want, &got, 0);
    if (!adev) { if (!quiet) fprintf(stderr, "dsp: SDL_OpenAudioDevice: %s\n", SDL_GetError()); SDL_QuitSubSystem(SDL_INIT_AUDIO); return; }
    SDL_PauseAudioDevice(adev, 0);
    {   /* and the system's output it plays on, for the log (2026-11-19: which device, and as how many channels) */
        char *name = NULL; SDL_AudioSpec dev; memset(&dev, 0, sizeof dev);
        const int known = SDL_GetDefaultAudioInfo(&name, &dev, 0) == 0;
        fprintf(stderr, "pwr: audio output opened (%d Hz, %d channels, %d-frame buffer; SDL's %s driver) on %s", got.freq, got.channels, got.samples,
                SDL_GetCurrentAudioDriver() ? SDL_GetCurrentAudioDriver() : "?", known && name ? name : "the system's default output");
        if (known) fprintf(stderr, " (the device: %d Hz, %d channels)", dev.freq, dev.channels);
        fputc('\n', stderr);
        SDL_free(name);
    }
}
unsigned dsp_underruns(void) { return a_underruns + a_skips; }   /* main.c's stats: a gap in the sound since the last block */

/* final mix: each intermediate mix times its volume (master, aux return A/B), downmixed to stereo (left = front + rear), and
 * the DSP's soft limiter (as this game sets it; measured on its firmware): v - 4/27 v^3 in units of full scale, flat from 1.5 on */
static void audio_push(const float vol[3]) {
    int16_t out[160][2];
    static int hard = -1; if (hard < 0) hard = getenv("PWR_DSP_NOFX") != NULL;
    for (int k = 0; k < 160; k++) for (int c = 0; c < 2; c++) {
        float v = 0;
        for (int m = 0; m < 3; m++) v += vol[m] * (float)(mixq[m][k][c] + mixq[m][k][c + 2]);
        if (!hard) { v *= 1.f / 32768.f; v = v > 1.5f ? 1.5f : v < -1.5f ? -1.5f : v; v = (v - 4.f / 27.f * v * v * v) * 32768.f; }
        out[k][c] = (int16_t)clamp16((int)v);
    }
    if (wavf) { fwrite(out, 4, 160, wavf); wav_frames += 160; }
    if (adev) {
        for (int k = 0; k < 160; k++) {
            if (rhead - rtail >= RING) { a_dropped += 160 - (unsigned)k; break; }   /* the device stands still: drop */
            ring[rhead % RING][0] = out[k][0]; ring[rhead % RING][1] = out[k][1]; rhead++;
        }
    }
}

/* one line for the 2 s stats block when sound is playing: an underrun is a gap (a click) on the user's device */
void dsp_stats(void) {
    if (adev) fprintf(stderr, "pwr: audio ring fill %u frames, underruns %u, dropped %u in %u skips\n", rhead - rtail, a_underruns, a_dropped, a_skips);
}

/* host tick, called every 160 / 32728 s by the audio thread (below) */
static void dsp_tick(void) {
    pthread_mutex_lock(&D);
    if (dsp_dbg < 0) dsp_dbg = getenv("PWR_DSP_TRACE") != NULL;
    /* The DSP runs in real time whatever the guest does: sources keep playing and the mix keeps coming. Only the frame interrupt is paced:
     * the guest's audio threads run slower than the 200 Hz clock at times (single run token, heavy scenes), and a message queue between
     * them overflows when frames are signaled faster than they are picked up, so an interrupt is raised only when the previous one
     * has been taken (PWR_DSP_NOPACE=1: always). The "buffer finished" flag stays set until an interrupt has carried it. */
    static int nopace = -1; if (nopace < 0) nopace = getenv("PWR_DSP_NOPACE") != NULL;
    int notify = nopace || !pipe_irq[2] || !pipe_irq[2]->signaled;
    if (running) {
        uint16_t c0 = (uint16_t)rd16(DSP_REGION0 + CNT_OFF), c1 = (uint16_t)rd16(DSP_REGION1 + CNT_OFF);
        int cur = (c0 == 0xFFFF && c1 != 0xFFFE) ? 1 : (c1 == 0xFFFF && c0 != 0xFFFE) ? 0 : (c0 > c1 ? 0 : 1);
        uint32_t rd = cur ? DSP_REGION1 : DSP_REGION0, wr = cur ? DSP_REGION0 : DSP_REGION1;
        static int nosrc = -1; if (nosrc < 0) nosrc = getenv("PWR_DSP_NOSRC") != NULL;   /* A/B: statuses stay all zero */
        /* DSP configuration: master volume (bit 16), aux return volumes (24/25), aux bus enables (8/9). An enabled aux bus hands its mix to
         * the application through the intermediate-mix area (written to the other region, read back from this one next frame, where the
         * application may have processed it); on a disabled one the DSP's own effects run (fx_run). Not done: surround/mono output */
        float *vol = dsp_vol; int *aux_on = dsp_aux_on;
        { uint32_t dc = rd + DSPCFG_OFF, d = rd32(dc);
          if (d & (1u << 16)) memcpy(&vol[0], g_mem + dc + 4, 4);
          if (d & (1u << 24)) memcpy(&vol[1], g_mem + dc + 8, 4);
          if (d & (1u << 25)) memcpy(&vol[2], g_mem + dc + 12, 4);
          if (d & (1u << 8)) aux_on[0] = rd16(dc + 0x28) != 0;
          if (d & (1u << 9)) aux_on[1] = rd16(dc + 0x2A) != 0;
          for (int b = 0; b < 2; b++) {   /* the delay (bits 10, 11) and the reverb (12, 13) of each bus */
              if (d & (1u << (10 + b))) { for (uint32_t w = 0; w < 10; w++) fx_cfg[b][w] = (uint16_t)rd16(dc + 0x2C + 20u * (uint32_t)b + 2u * w); fx_set_delay(&fx[b], fx_cfg[b]); }
              if (d & (1u << (12 + b))) { for (uint32_t w = 0; w < 26; w++) fx_cfg[b][10 + w] = (uint16_t)rd16(dc + 0x54 + 52u * (uint32_t)b + 2u * w); fx_set_reverb(&fx[b], fx_cfg[b] + 10); }
          }
          if (dsp_dbg && d) {   /* PWR_DSP_TRACE: one line when the mixer or effect settings change */
              static uint32_t pk[8]; uint32_t k[8] = { (uint32_t)aux_on[0], (uint32_t)aux_on[1], rd16(dc + 0x2C + 2), rd16(dc + 0x40 + 2), 0, 0, 0, 0 };
              memcpy(&k[4], vol, 12); for (int w = 1; w < 26; w++) k[7] |= rd16(dc + 0x54 + 2u * (uint32_t)w) | rd16(dc + 0x88 + 2u * (uint32_t)w);
              if (memcmp(k, pk, sizeof k)) { memcpy(pk, k, sizeof k);
                  fprintf(stderr, "dsp: frame %u mixer: volumes %.3f %.3f %.3f aux bus %d %d delay enable %u %u reverb %s\n", frame, vol[0], vol[1], vol[2],
                          aux_on[0], aux_on[1], k[2], k[3], k[7] ? "configured" : "off"); } }
          if (dsp_dbg && d) {   /* the effects' own settings, as the game marks them new */
              static uint8_t seen[0xB8]; if (memcmp(seen, g_mem + dc + 4, sizeof seen)) { memcpy(seen, g_mem + dc + 4, sizeof seen);
                  fprintf(stderr, "dsp: frame %u effects, new %08x:", frame, d);
                  for (uint32_t w = 4; w < 0xBC; w += 2) fprintf(stderr, "%s%04x", w == 0x2C || w == 0x40 || w == 0x54 || w == 0x88 ? " | " : " ", (unsigned)rd16(dc + w) & 0xFFFFu);
                  fputc('\n', stderr); } }
          wr32(dc, 0); }
        audio_open(); memset(mixq, 0, sizeof mixq);
        for (int i = 0; i < N_SRC && !nosrc; i++) {
            Src *s = &src[i];
            if (!s->rate) s->rate = 1.0f;
            src_parse(s, rd + CFG_OFF + 192u * (uint32_t)i, rd + COEF_OFF + 32u * (uint32_t)i);
            /* PWR_DSP_LAG=<source>@<s>:<frames> (a test): that source stands still that many frames from that time on the
               test clock, as if fed late: one channel of a stream behind the other (albw/sound_fixes.cpp) */
            static int lag_src = -2; static double lag_at; static unsigned lag_n;
            if (lag_src == -2) { const char *e = getenv("PWR_DSP_LAG"); lag_src = -1;
                                 if (e && sscanf(e, "%d@%lf:%u", &lag_src, &lag_at, &lag_n) != 3) lag_src = -1; }
            if (i == lag_src && s->enabled && lag_n && albw_test_clock(0) >= lag_at) {
                static int told; if (!told++) fprintf(stderr, "dsp: PWR_DSP_LAG: source %d stands still from frame %u\n", i, frame);
                lag_n--;
            } else
            if (s->enabled) src_frame(s);
            else for (int m = 0; m < 3; m++) { s->ramp[m] = 0; memcpy(s->gstart[m], s->gain[m], 16); }
            {   /* PWR_DSP_DC=1 (a test): each second, the sources whose samples sat far from zero on average */
                static int dc = -1; if (dc < 0) dc = getenv("PWR_DSP_DC") != NULL;
                if (dc && s->dc_n >= 32728) {
                    const double mean = s->dc_sum / s->dc_n;
                    if (mean > 300 || mean < -300)
                        fprintf(stderr, "dspdc: source %d mean %.0f over %u samples (format %d, %s, rate %.3f, buffer %08x len %u, coef %d %d)\n",
                                (int)(s - src), mean, s->dc_n, s->fmt, s->stereo == 2 ? "stereo" : "mono", s->rate, s->cur.va, s->cur.len,
                                s->coef[0], s->coef[1]);
                    s->dc_sum = 0; s->dc_n = 0;
                }
            }
            uint32_t st = wr + STAT_OFF + 12u * (uint32_t)i;
            if (s->buffer_update) {
                const uint16_t appc = (uint16_t)rd16(rd + CNT_OFF);   /* the application's newest frame */
                static int oneshot = -1; if (oneshot < 0) oneshot = getenv("PWR_DSP_UPDATE_ONCE") != NULL;   /* A/B: as before */
                if (oneshot) { if (notify) upd_sent[i] = 2; }
                else if (!upd_sent[i]) { if (notify) { upd_sent[i] = 1; upd_cnt[i] = appc; } }
                else if ((uint16_t)(appc - upd_cnt[i]) >= 2) { s->buffer_update = 0; upd_sent[i] = 0; }
            }
            g_mem[st] = (uint8_t)s->enabled; g_mem[st + 1] = (uint8_t)s->buffer_update;
            if (upd_sent[i] == 2) { s->buffer_update = 0; upd_sent[i] = 0; }
            wr16(st + 2, s->sync); dsp_w32(st + 4, (uint32_t)s->cur_pos);
            wr16(st + 8, s->cur_id); wr16(st + 10, s->last_id);
            if (dsp_dbg) {                /* PWR_DSP_TRACE=1: one line when a source's enable/buffer/queue state changes */
                static uint32_t prev[N_SRC]; uint32_t key = (uint32_t)s->enabled | (uint32_t)s->cur_id << 1 | (uint32_t)s->last_id << 17 ^ (uint32_t)s->nq << 28;
                if (key != prev[i]) { prev[i] = key; fprintf(stderr, "dsp: frame %u src %d enabled=%d cur_id=%u last_id=%u queue=%d sync=%u rate=%.3f cur_len=%u pos=%.0f\n",
                    frame, i, s->enabled, s->cur_id, s->last_id, s->nq, s->sync, s->rate, s->cur.len, s->cur_pos); }
            }
        }
        for (int b = 0; b < 2; b++) if (aux_on[b]) {   /* aux bus: send this frame's mix, take back what the application returned */
            uint32_t sendp = wr + IMIX_OFF + 0xA00u * (uint32_t)b, retp = rd + IMIX_OFF + 0xA00u * (uint32_t)b;
            for (int k = 0; k < 160; k++) for (int ch = 0; ch < 4; ch++) {
                wr32(sendp + 4u * (uint32_t)(ch * 160 + k), (uint32_t)mixq[b + 1][k][ch]);
                mixq[b + 1][k][ch] = (int32_t)rd32(retp + 4u * (uint32_t)(ch * 160 + k));
            }
        }
        static int nofx = -1; if (nofx < 0) nofx = getenv("PWR_DSP_NOFX") != NULL;
        for (int b = 0; b < 2 && !nofx; b++) if (!aux_on[b]) fx_run(&fx[b], mixq[b + 1]);
        audio_push(vol);
        frame++;
        if (dsp_dbg && frame % 500 == 0) { struct timespec tn; clock_gettime(CLOCK_MONOTONIC, &tn); fprintf(stderr, "dsp: t=%.2f frame %u, ring fill %u, consumed %u\n", (double)tn.tv_sec + tn.tv_nsec * 1e-9, frame, rhead - rtail, rtail); }
        if (notify && pipe_irq[2]) k_signal(pipe_irq[2]);
    }
    pthread_mutex_unlock(&D);
}

/* the DSP's clock: one frame every 160 samples at 32728 Hz, on its own thread (from the 60 Hz main loop the frames came in bursts of 3-4,
   and all but the first of a burst were skipped by the pacing above, so audio ran at 60 frames/s instead of 200) */
static void *dsp_clock(void *arg) {
    (void)arg; k_game_thread(); struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
    double next = (double)ts.tv_sec + ts.tv_nsec * 1e-9;
    const char *hz = getenv("PWR_DSP_HZ");   /* A/B: tick rate (default 32728/160 = 204.55); the guest sound engine runs once per tick */
    double period = hz ? 1.0 / atof(hz) : 160.0 / 32728.0, fill = TARGET_FILL;
    for (;;) {
        /* with a sound device, its clock sets the pace: run up to 5% fast or slow to keep the ring near TARGET_FILL (our timer and
           the device's crystal drift apart, and a ring that runs dry is a ~50 ms gap, heard as a click) */
        double adj = 0;
        if (adev) {
            fill += ((double)(rhead - rtail) - fill) * 0.01;
            adj = (fill - TARGET_FILL) / TARGET_FILL * 0.1; adj = adj > 0.05 ? 0.05 : adj < -0.05 ? -0.05 : adj;
        }
        next += period * (1 + adj);
        clock_gettime(CLOCK_MONOTONIC, &ts); double now = (double)ts.tv_sec + ts.tv_nsec * 1e-9;
        if (next > now) { struct timespec d = { 0, (long)((next - now) * 1e9) }; nanosleep(&d, NULL); }
        else if (now - next > 0.25) next = now;
        dsp_tick();
        audio_watch(now);
    }
    return NULL;
}

void dsp_handle(KThread *t, uint32_t *cmd, KObject *s) {
    static int clock_started;
    if (!clock_started) { clock_started = 1; pthread_t th; pthread_create(&th, NULL, dsp_clock, NULL); pthread_detach(th); }
    (void)t; (void)s;
    uint32_t id = cmd[0] >> 16;
    pthread_mutex_lock(&D);
    switch (id) {
    case 0x01: cmd[0] = HDR(1, 2, 0); cmd[1] = RES_OK; cmd[2] = 1; break;               /* RecvData(register) */
    case 0x02: cmd[0] = HDR(2, 2, 0); cmd[1] = RES_OK; cmd[2] = 1; break;               /* RecvDataIsReady */
    case 0x03: case 0x07: case 0x12: case 0x13: case 0x14: case 0x17: case 0x21:
        cmd[0] = HDR(id, 1, 0); cmd[1] = RES_OK; break;  /* SendData, SetSemaphore, Unload, Flush/Invalidate, SetSemaphoreMask, ForceHeadphoneOut */
    case 0x04: cmd[0] = HDR(4, 2, 0); cmd[1] = RES_OK; cmd[2] = 1; break;               /* SendDataIsEmpty */
    case 0x0C: { uint32_t a = cmd[1];                                                   /* ConvertProcessAddressFromDspDram */
        cmd[0] = HDR(0xC, 2, 0); cmd[1] = RES_OK; cmd[2] = (a << 1) + 0x1FF40000u; break; }
    case 0x0D: { uint32_t ch = cmd[1], size = cmd[2], buf = cmd[4];                     /* WriteProcessPipe(channel, size, buffer) */
        if (ch == 2) audio_pipe_write(g_mem + buf, size);
        cmd[0] = HDR(0xD, 1, 0); cmd[1] = RES_OK; break; }
    case 0x10: case 0x0E: {                                                             /* ReadPipeIfPossible / ReadPipe(channel, peer, size) */
        uint32_t ch = cmd[1], size = cmd[3] & 0xffff, buf = cmd[0x41], n = 0;
        if (ch == 2) { n = size < pipe2_len ? size : pipe2_len; if (buf) memcpy(g_mem + buf, pipe2_out, n); memmove(pipe2_out, pipe2_out + n, pipe2_len - n); pipe2_len -= n; }
        cmd[0] = HDR(id, 2, 2); cmd[1] = RES_OK; cmd[2] = n; cmd[3] = (n << 14) | 2; cmd[4] = buf; break; }
    case 0x0F: cmd[0] = HDR(0xF, 2, 0); cmd[1] = RES_OK; cmd[2] = (cmd[1] == 2) ? pipe2_len : 0; break;   /* GetPipeReadableSize */
    case 0x11: cmd[0] = HDR(0x11, 2, 2); cmd[1] = RES_OK; cmd[2] = 1; cmd[3] = (cmd[1] << 4) | 0xA; break;   /* LoadComponent -> loaded */
    case 0x15: { uint32_t irq = cmd[1], ch = cmd[2]; KObject *e = k_obj(cmd[4]);       /* RegisterInterruptEvents(interrupt, channel, event) */
        if (irq == 2 && ch < 4) pipe_irq[ch] = e;
        k_trace("dsp: RegisterInterruptEvents irq=%u ch=%u event=%x", irq, ch, cmd[4]);
        cmd[0] = HDR(0x15, 1, 0); cmd[1] = RES_OK; break; }
    case 0x16: if (!sem_event) { sem_event = k_alloc(KO_EVENT); }                      /* GetSemaphoreEventHandle */
        cmd[0] = HDR(0x16, 1, 2); cmd[1] = RES_OK; cmd[2] = 0; cmd[3] = k_new_handle(sem_event); sem_event->refs++; break;
    case 0x1F: cmd[0] = HDR(0x1F, 2, 0); cmd[1] = RES_OK; cmd[2] = 0; break;            /* GetHeadphoneStatus: none */
    default:
        fprintf(stderr, "svc: unhandled dsp::DSP command %08x (replying success)\n", cmd[0]);
        cmd[0] = HDR(id, 1, 0); cmd[1] = RES_OK;
    }
    pthread_mutex_unlock(&D);
}

/* ---- save states (state.h) ---- */
void dsp_pause(int on) { if (on) pthread_mutex_lock(&D); else pthread_mutex_unlock(&D); }
void dsp_state_save(SBuf *b) {   /* under D (dsp_pause) */
    for (int i = 0; i < 4; i++) sb_u32(b, ks_id(pipe_irq[i]));
    sb_u32(b, ks_id(sem_event)); sb_u32(b, (uint32_t)running); sb_put(b, pipe2_out, sizeof pipe2_out); sb_u32(b, pipe2_len); sb_u32(b, frame);
    sb_put(b, src, sizeof src); sb_put(b, dsp_vol, sizeof dsp_vol); sb_put(b, dsp_aux_on, sizeof dsp_aux_on);
    SB(b, filt); SB(b, fx_cfg);   /* (since 0.0.3: a state without them has the filters off and the effects as this session's game set them) */
}
void dsp_state_load(SRd *r) {
    for (int i = 0; i < 4; i++) pipe_irq[i] = ks_obj(sr_u32(r));
    sem_event = ks_obj(sr_u32(r)); running = (int)sr_u32(r); sr_get(r, pipe2_out, sizeof pipe2_out); pipe2_len = sr_u32(r); frame = (uint16_t)sr_u32(r);
    if (pipe2_len > sizeof pipe2_out) pipe2_len = 0;
    sr_get(r, src, sizeof src); sr_get(r, dsp_vol, sizeof dsp_vol); sr_get(r, dsp_aux_on, sizeof dsp_aux_on);
    if (r->off + sizeof filt + sizeof fx_cfg <= r->n) {
        uint16_t was[2][36]; memcpy(was, fx_cfg, sizeof was);
        SR(r, filt); SR(r, fx_cfg);
        for (int i = 0; i < 2; i++) if (memcmp(was[i], fx_cfg[i], sizeof was[i])) { fx_set_delay(&fx[i], fx_cfg[i]); fx_set_reverb(&fx[i], fx_cfg[i] + 10); }
    } else memset(filt, 0, sizeof filt);
    fx_quiet();
    memset(upd_sent, 0, sizeof upd_sent); memset(dry_debt, 0, sizeof dry_debt);
    rtail = rhead;   /* what was queued for the speakers belongs to the other timeline */
}
