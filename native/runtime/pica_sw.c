/* Software PICA200 pipeline: vertex fetch -> vertex shader interpreter -> clip -> rasterize -> texture -> TEV ->
 * alpha/depth test -> blend -> tiled framebuffer in guest memory. Reference implementation; a Vulkan renderer can
 * replace it later. Register numbers are PICA200 register indices (word offsets).
 * Fragment lighting follows the DMP model (per-light LUT lookups, normal from the interpolated quaternion, optional
 * normal map), fog (mode 5) and stencil (D24S8). Not yet: shadows, gas, procedural texture, geometry shader, logic ops. */
#include "pica_int.h"
#include <math.h>
#include <stdio.h>
#include <time.h>
#include <string.h>
#include <stdlib.h>
#include <stddef.h>
#include <pthread.h>

#include <stdatomic.h>
#include "state.h"
#include "albw/albw.h"
#define R(i) pica_regs[i]

/* ---------------- shader state ---------------- */
uint32_t pica_vs_prog[4096 + 128], pica_vs_version;   /* program words, then the 128 swizzle descriptors */
#define prog pica_vs_prog
#define swz (pica_vs_prog + 4096)
static uint32_t prog_ptr, swz_ptr;
V4 pica_vs_cf[96];                      /* float uniforms */
#define cf pica_vs_cf
static uint32_t uni_idx, uni_buf[4], uni_n;
static V4 fixed_attr[16];
static uint32_t fixed_idx, fixed_buf[3], fixed_n;
/* immediate mode (0x232 = 0xF): vertices written through the attribute port, drawn as one non-indexed batch when the GPU
   goes back to configuration mode (0x245 bit 0) or the command list ends (pica_sw_imm_flush) */
#define IMM_MAX 4096
static V4 imm_v[IMM_MAX][12];
uint32_t pica_imm_n;   /* (pica.c looks before each register write) */
#define imm_n pica_imm_n
static uint32_t imm_attr;
static int imm_active;   /* pica_fetch_attrs reads imm_v while the batch is drawn */
void pica_sw_draw(int indexed);
void pica_sw_imm_flush(void) {
    if (!imm_n) return;
    imm_active = 1; pica_sw_draw(0); imm_active = 0;
    imm_n = 0;
}
uint32_t light_lut[24][256], light_lut_version, fog_lut[128];
static uint32_t lut_idx, lut_type, fog_idx;

float f24(uint32_t v) {
    v &= 0xffffff;
    if (!(v & 0x7fffff)) return (v & 0x800000) ? -0.0f : 0.0f;
    uint32_t sign = v >> 23, exp = (v >> 16) & 0x7f, mant = v & 0xffff, bits;
    if (exp == 0x7f) bits = sign << 31 | 0xffu << 23 | mant << 7;
    else bits = sign << 31 | (exp + 64) << 23 | mant << 7;
    float f; memcpy(&f, &bits, 4); return f;
}
static float f32u(uint32_t v) { float f; memcpy(&f, &v, 4); return f; }
static V4 unpack_f24x4(const uint32_t w[3]) {
    V4 r; r.w = f24(w[0] >> 8); r.z = f24((w[0] & 0xff) << 16 | w[1] >> 16); r.y = f24((w[1] & 0xffff) << 8 | w[2] >> 24); r.x = f24(w[2] & 0xffffff);
    return r;
}

static int getenv_sample(void) { static int on = -1; if (on < 0) on = getenv("PWR_SW_SAMPLE") != NULL; return on; }
/* register side effects of the shader/attribute upload ports */
void pica_sw_write(uint32_t id, uint32_t v) {
    switch (id) {
    case 0x2C0: uni_idx = v & 0xff; uni_n = 0; break;
    case 0x2C1: case 0x2C2: case 0x2C3: case 0x2C4: case 0x2C5: case 0x2C6: case 0x2C7: case 0x2C8:
        uni_buf[uni_n++] = v;
        if (getenv_sample()) { static int nn; uint32_t ex = (v >> 23) & 0xff;
            if (nn < 6 && (R(0x2C0) >> 31) && ex == 0xff) { nn++; fprintf(stderr, "sw: NaN uniform word %08x idx=%u n=%u mode=%08x reg=%03x\n", v, uni_idx, uni_n, R(0x2C0), id); } }
        if (R(0x2C0) >> 31) {   /* f32 mode: w, z, y, x */
            if (uni_n == 4) { if (uni_idx < 96) cf[uni_idx] = (V4){ f32u(uni_buf[3]), f32u(uni_buf[2]), f32u(uni_buf[1]), f32u(uni_buf[0]) }; uni_idx++; uni_n = 0; }
        } else if (uni_n == 3) { if (uni_idx < 96) cf[uni_idx] = unpack_f24x4(uni_buf); uni_idx++; uni_n = 0; }
        break;
    case 0x2CB: prog_ptr = v & 0xfff; break;
    case 0x2CC: case 0x2CD: case 0x2CE: case 0x2CF: case 0x2D0: case 0x2D1: case 0x2D2: case 0x2D3:
        prog[prog_ptr++ & 4095] = v; pica_vs_version++; break;
    case 0x2D5: swz_ptr = v & 0x7f; break;
    case 0x2D6: case 0x2D7: case 0x2D8: case 0x2D9: case 0x2DA: case 0x2DB: case 0x2DC: case 0x2DD:
        swz[swz_ptr++ & 127] = v; pica_vs_version++; break;
    case 0x1C5: lut_idx = v & 0xff; lut_type = (v >> 8) & 0x1f; break;
    case 0x1C8: case 0x1C9: case 0x1CA: case 0x1CB: case 0x1CC: case 0x1CD: case 0x1CE: case 0x1CF:
        if (lut_type < 24) light_lut[lut_type][lut_idx & 255] = v;
        lut_idx++; light_lut_version++; break;
    case 0x0E6: fog_idx = v & 0x7f; break;
    case 0x0E8: case 0x0E9: case 0x0EA: case 0x0EB: case 0x0EC: case 0x0ED: case 0x0EE: case 0x0EF:
        fog_lut[fog_idx++ & 127] = v; light_lut_version++; break;
    case 0x232: fixed_idx = v & 0xf; fixed_n = 0; if (fixed_idx == 0xf) imm_attr = 0; break;
    case 0x233: case 0x234: case 0x235:
        fixed_buf[fixed_n++] = v;
        if (fixed_n == 3) {
            fixed_n = 0;
            if (fixed_idx == 0xf) {   /* immediate-mode vertex: attributes 0..max input index in order */
                if (imm_attr < 12) imm_v[imm_n][imm_attr] = unpack_f24x4(fixed_buf);
                if (++imm_attr > (R(0x242) & 0xf)) { imm_attr = 0; if (++imm_n == IMM_MAX) pica_sw_imm_flush(); }
            } else { if (fixed_idx < 12) fixed_attr[fixed_idx] = unpack_f24x4(fixed_buf); fixed_idx++; }
        }
        break;
    case 0x245: if (v & 1) pica_sw_imm_flush(); break;
    }
}

/* n words for the float uniform port (0x2C1-0x2C8), as pica_sw_write takes them one by one */
void pica_sw_uniforms(const void *words, uint32_t n) {
    const uint8_t *w = words;
    if (getenv_sample()) { for (; n; n--, w += 4) { uint32_t v; memcpy(&v, w, 4); pica_sw_write(0x2C1, v); } return; }
    const int f32 = R(0x2C0) >> 31; const uint32_t per = f32 ? 4 : 3;
    while (n) {
        if (!uni_n && n >= per) {   /* a whole register */
            uint32_t b[4]; memcpy(b, w, per * 4); w += per * 4; n -= per;
            if (uni_idx < 96) cf[uni_idx] = f32 ? (V4){ f32u(b[3]), f32u(b[2]), f32u(b[1]), f32u(b[0]) } : unpack_f24x4(b);
            uni_idx++; memcpy(uni_buf, b, per * 4);
            continue;
        }
        uint32_t v; memcpy(&v, w, 4); w += 4; n--;
        pica_sw_write(0x2C1, v);
    }
}

/* ---------------- vertex shader interpreter ---------------- */
typedef struct { V4 in[16], out[16], r[16]; int a0x, a0y, aL; int cx, cy; } VS;

static inline float pmul(float a, float b) { return (a == 0 || b == 0) ? 0.0f : a * b; }   /* PICA: 0 * inf = 0 */
static inline float comp(V4 v, int i) { return i == 0 ? v.x : i == 1 ? v.y : i == 2 ? v.z : v.w; }

static V4 src_reg(VS *s, uint32_t idx, uint32_t sel, int neg, int rel) {
    V4 v;
    if (idx < 0x10) v = s->in[idx];
    else if (idx < 0x20) v = s->r[idx - 0x10];
    else {
        int ci = (int)idx - 0x20 + (rel == 1 ? s->a0x : rel == 2 ? s->a0y : rel == 3 ? s->aL : 0);
        v = (ci >= 0 && ci < 96) ? cf[ci] : (V4){ 1, 1, 1, 1 };
    }
    V4 o = { comp(v, (sel >> 6) & 3), comp(v, (sel >> 4) & 3), comp(v, (sel >> 2) & 3), comp(v, sel & 3) };
    if (neg) { o.x = -o.x; o.y = -o.y; o.z = -o.z; o.w = -o.w; }
    return o;
}
static void dst_write(VS *s, uint32_t d, uint32_t mask, V4 v) {
    V4 *t = d < 0x10 ? &s->out[d] : &s->r[d - 0x10 & 15];
    if (mask & 8) t->x = v.x;
    if (mask & 4) t->y = v.y;
    if (mask & 2) t->z = v.z;
    if (mask & 1) t->w = v.w;
}
static int cond_ok(VS *s, uint32_t ins) {
    int refx = (ins >> 25) & 1, refy = (ins >> 24) & 1, op = (ins >> 22) & 3;
    int x = s->cx == refx, y = s->cy == refy;
    return op == 0 ? (x || y) : op == 1 ? (x && y) : op == 2 ? x : y;
}
static int cmp_op(float a, float b, int op) {
    switch (op) { case 0: return a == b; case 1: return a != b; case 2: return a < b; case 3: return a <= b; case 4: return a > b; case 5: return a >= b; }
    return 0;
}

#ifdef __aarch64__
/* The arithmetic instructions four components at a time (the HUD's and the 2D's corners are shaded here: a quarter of the
   GX thread's time on a Cortex-A57). The same results to the bit as the code in vs_run, which still runs the rest: sums in
   the same order, no fused multiply-adds, 0 times anything 0. */
#include <arm_neon.h>
static uint8x16_t vs_swz[256]; static uint32x4_t vs_dmask[16]; static int vs_tables;
static void vs_make_tables(void) {
    for (int i = 0; i < 256; i++) { uint8_t t[16]; for (int c = 0; c < 4; c++) for (int k = 0; k < 4; k++) t[4 * c + k] = (uint8_t)((i >> (6 - 2 * c) & 3) * 4 + k); vs_swz[i] = vld1q_u8(t); }
    for (int i = 0; i < 16; i++) { uint32_t m[4] = { i & 8 ? ~0u : 0, i & 4 ? ~0u : 0, i & 2 ? ~0u : 0, i & 1 ? ~0u : 0 }; vs_dmask[i] = vld1q_u32(m); }
    __atomic_store_n(&vs_tables, 1, __ATOMIC_RELEASE);
}
static inline float32x4_t vs_src(const VS *s, uint32_t idx, uint32_t sel, uint32_t neg, uint32_t rel) {
    static const V4 ones = { 1, 1, 1, 1 };
    const V4 *p;
    if (idx < 0x10) p = &s->in[idx];
    else if (idx < 0x20) p = &s->r[idx - 0x10];
    else {
        const int ci = (int)idx - 0x20 + (rel == 1 ? s->a0x : rel == 2 ? s->a0y : rel == 3 ? s->aL : 0);
        p = ci >= 0 && ci < 96 ? &cf[ci] : &ones;
    }
    const uint32x4_t v = vreinterpretq_u32_u8(vqtbl1q_u8(vld1q_u8((const uint8_t *)p), vs_swz[sel]));
    return vreinterpretq_f32_u32(veorq_u32(v, vdupq_n_u32(neg << 31)));
}
static inline float32x4_t vs_mul(float32x4_t a, float32x4_t b) {   /* pmul */
    return vreinterpretq_f32_u32(vbicq_u32(vreinterpretq_u32_f32(vmulq_f32(a, b)), vorrq_u32(vceqzq_f32(a), vceqzq_f32(b))));
}
static inline void vs_put(VS *s, uint32_t d, uint32_t mask, float32x4_t v) {
    V4 *t = d < 0x10 ? &s->out[d] : &s->r[(d - 0x10) & 15];
    vst1q_f32(&t->x, vbslq_f32(vs_dmask[mask], v, vld1q_f32(&t->x)));
}
/* 1: the instruction was run here */
static inline int vs_neon(VS *s, uint32_t ins, uint32_t op) {
    if (op >= 0x30) {   /* MAD / MADI */
        const uint32_t d = swz[ins & 0x1f], rel = (ins >> 22) & 3; const int madi = op < 0x38;
        const float32x4_t a = vs_src(s, (ins >> 17) & 0x1f, (d >> 5) & 0xff, (d >> 4) & 1, 0);
        const float32x4_t b = vs_src(s, madi ? (ins >> 12) & 0x1f : (ins >> 10) & 0x7f, (d >> 14) & 0xff, (d >> 13) & 1, madi ? 0 : rel);
        const float32x4_t c = vs_src(s, madi ? (ins >> 5) & 0x7f : (ins >> 5) & 0x1f, (d >> 23) & 0xff, (d >> 22) & 1, madi ? rel : 0);
        vs_put(s, (ins >> 24) & 0x1f, d & 0xf, vaddq_f32(vs_mul(a, b), c));
        return 1;
    }
    if (op >= 0x20 || !(0x0d08ff0fu >> op & 1)) return 0;   /* (the others: vs_run) */
    const uint32_t d = swz[ins & 0x7f], rel = (ins >> 19) & 3; const int inv = op >= 0x18;
    const float32x4_t a = vs_src(s, inv ? (ins >> 14) & 0x1f : (ins >> 12) & 0x7f, (d >> 5) & 0xff, (d >> 4) & 1, inv ? 0 : rel);
    if (op == 0x13) { vs_put(s, (ins >> 21) & 0x1f, d & 0xf, a); return 1; }   /* MOV */
    const float32x4_t b = vs_src(s, inv ? (ins >> 7) & 0x7f : (ins >> 7) & 0x1f, (d >> 14) & 0xff, (d >> 13) & 1, inv ? rel : 0);
    const float32x4_t one = vdupq_n_f32(1.0f);
    float32x4_t r;
    switch (op) {
    case 0x00: r = vaddq_f32(a, b); break;
    case 0x01: case 0x02: case 0x03: case 0x18: {   /* DP3, DP4, DPH, DPHI */
        const float32x4_t m = vs_mul(a, b);
        float t = vgetq_lane_f32(m, 0) + vgetq_lane_f32(m, 1); t = t + vgetq_lane_f32(m, 2);
        if (op == 0x02) t = t + vgetq_lane_f32(m, 3); else if (op != 0x01) t = t + vgetq_lane_f32(b, 3);
        r = vdupq_n_f32(t); break; }
    case 0x08: r = vs_mul(a, b); break;
    case 0x09: case 0x1a: r = vreinterpretq_f32_u32(vandq_u32(vcgeq_f32(a, b), vreinterpretq_u32_f32(one))); break;
    case 0x0b: r = vrndmq_f32(a); break;
    case 0x0c: r = vbslq_f32(vcgtq_f32(a, b), a, b); break;
    case 0x0d: r = vbslq_f32(vcltq_f32(a, b), a, b); break;
    case 0x0e: r = vdupq_n_f32(1.0f / vgetq_lane_f32(a, 0)); break;
    case 0x0f: r = vdupq_n_f32(1.0f / sqrtf(vgetq_lane_f32(a, 0))); break;
    case 0x0a: case 0x1b: r = vreinterpretq_f32_u32(vandq_u32(vcltq_f32(a, b), vreinterpretq_u32_f32(one))); break;
    default: return 0;
    }
    vs_put(s, (ins >> 21) & 0x1f, d & 0xf, r);
    return 1;
}
#endif

/* run [pc, end) ; returns 1 when END reached */
static int vs_run(VS *s, uint32_t pc, uint32_t end, int depth) {
    if (depth > 8) return 1;
    while (pc < end && pc < 4096) {
        uint32_t ins = prog[pc], op = ins >> 26;
        if (op < 0x20 || (op >= 0x2e)) {
            /* arithmetic */
#ifdef __aarch64__
            if (vs_neon(s, ins, op)) { pc++; continue; }
#endif
            if (op >= 0x30) {   /* MAD / MADI */
                uint32_t d = swz[ins & 0x1f], dest = (ins >> 24) & 0x1f, rel = (ins >> 22) & 3;
                int madi = op < 0x38;
                uint32_t s1 = (ins >> 17) & 0x1f, s2, s3;
                if (madi) { s2 = (ins >> 12) & 0x1f; s3 = (ins >> 5) & 0x7f; } else { s2 = (ins >> 10) & 0x7f; s3 = (ins >> 5) & 0x1f; }
                V4 a = src_reg(s, s1, (d >> 5) & 0xff, (d >> 4) & 1, 0);
                V4 b = src_reg(s, s2, (d >> 14) & 0xff, (d >> 13) & 1, madi ? 0 : (int)rel);
                V4 c = src_reg(s, s3, (d >> 23) & 0xff, (d >> 22) & 1, madi ? (int)rel : 0);
                V4 r = { pmul(a.x, b.x) + c.x, pmul(a.y, b.y) + c.y, pmul(a.z, b.z) + c.z, pmul(a.w, b.w) + c.w };
                dst_write(s, dest, d & 0xf, r); pc++; continue;
            }
            uint32_t d = swz[ins & 0x7f], dest = (ins >> 21) & 0x1f, rel = (ins >> 19) & 3;
            int inv = op >= 0x18 && op <= 0x1b;
            uint32_t s1 = inv ? (ins >> 14) & 0x1f : (ins >> 12) & 0x7f, s2 = inv ? (ins >> 7) & 0x7f : (ins >> 7) & 0x1f;
            V4 a = src_reg(s, s1, (d >> 5) & 0xff, (d >> 4) & 1, inv ? 0 : (int)rel);
            V4 b = src_reg(s, s2, (d >> 14) & 0xff, (d >> 13) & 1, inv ? (int)rel : 0);
            V4 r = a; float t;
            switch (op) {
            case 0x00: r = (V4){ a.x + b.x, a.y + b.y, a.z + b.z, a.w + b.w }; break;
            case 0x01: t = pmul(a.x, b.x) + pmul(a.y, b.y) + pmul(a.z, b.z); r = (V4){ t, t, t, t }; break;
            case 0x02: t = pmul(a.x, b.x) + pmul(a.y, b.y) + pmul(a.z, b.z) + pmul(a.w, b.w); r = (V4){ t, t, t, t }; break;
            case 0x03: case 0x18: t = pmul(a.x, b.x) + pmul(a.y, b.y) + pmul(a.z, b.z) + b.w; r = (V4){ t, t, t, t }; break;
            case 0x04: case 0x19: r = (V4){ 1, pmul(a.y, b.y), a.z, b.w }; break;
            case 0x05: t = exp2f(a.x); r = (V4){ t, t, t, t }; break;
            case 0x06: t = log2f(a.x); r = (V4){ t, t, t, t }; break;
            case 0x07: { /* LITP */
                float x = fmaxf(a.x, 0), y = fmaxf(a.y, 0), w = fminf(fmaxf(a.w, -127.9961f), 127.9961f);
                r = (V4){ x, y, a.z, w }; s->cx = a.x >= 0; s->cy = a.y >= 0; break; }
            case 0x08: r = (V4){ pmul(a.x, b.x), pmul(a.y, b.y), pmul(a.z, b.z), pmul(a.w, b.w) }; break;
            case 0x09: case 0x1a: r = (V4){ a.x >= b.x, a.y >= b.y, a.z >= b.z, a.w >= b.w }; break;
            case 0x0a: case 0x1b: r = (V4){ a.x < b.x, a.y < b.y, a.z < b.z, a.w < b.w }; break;
            case 0x0b: r = (V4){ floorf(a.x), floorf(a.y), floorf(a.z), floorf(a.w) }; break;
            case 0x0c: r = (V4){ a.x > b.x ? a.x : b.x, a.y > b.y ? a.y : b.y, a.z > b.z ? a.z : b.z, a.w > b.w ? a.w : b.w }; break;
            case 0x0d: r = (V4){ a.x < b.x ? a.x : b.x, a.y < b.y ? a.y : b.y, a.z < b.z ? a.z : b.z, a.w < b.w ? a.w : b.w }; break;
            case 0x0e: t = 1.0f / a.x; r = (V4){ t, t, t, t }; break;
            case 0x0f: t = 1.0f / sqrtf(a.x); r = (V4){ t, t, t, t }; break;
            case 0x12: if (d & 8) s->a0x = (int)a.x; if (d & 4) s->a0y = (int)a.y; pc++; continue;
            case 0x13: break;
            case 0x2e: case 0x2f: s->cx = cmp_op(a.x, b.x, (ins >> 24) & 7); s->cy = cmp_op(a.y, b.y, (ins >> 21) & 7); pc++; continue;
            default: pc++; continue;
            }
            dst_write(s, dest, d & 0xf, r); pc++; continue;
        }
        uint32_t dst = (ins >> 10) & 0xfff, num = ins & 0xff;
        switch (op) {
        case 0x21: pc++; break;                                    /* NOP */
        case 0x22: return 1;                                       /* END */
        case 0x20: return 2;                                       /* BREAK (handled by LOOP) */
        case 0x23: if (cond_ok(s, ins)) return 2; pc++; break;     /* BREAKC */
        case 0x24: case 0x25: case 0x26: {                         /* CALL / CALLC / CALLU */
            int take = op == 0x24 ? 1 : op == 0x25 ? cond_ok(s, ins) : (int)((R(0x2B0) >> ((ins >> 22) & 15)) & 1);
            if (take && vs_run(s, dst, dst + num, depth + 1) == 1) return 1;
            pc++; break;
        }
        case 0x27: case 0x28: {                                    /* IFU / IFC */
            int c = op == 0x27 ? (int)((R(0x2B0) >> ((ins >> 22) & 15)) & 1) : cond_ok(s, ins);
            int r = c ? vs_run(s, pc + 1, dst, depth + 1) : vs_run(s, dst, dst + num, depth + 1);
            if (r) return r;
            pc = dst + num; break;
        }
        case 0x29: {                                               /* LOOP i: aL = init; count+1 iterations of [pc+1, dst] */
            uint32_t iu = R(0x2B1 + ((ins >> 22) & 3));
            int count = (int)(iu & 0xff), step = (int8_t)(iu >> 16);
            s->aL = (int)((iu >> 8) & 0xff);
            for (int i = 0; i <= count; i++) {
                int r = vs_run(s, pc + 1, dst + 1, depth + 1);
                if (r == 1) return 1;
                if (r == 2) break;
                s->aL += step;
            }
            pc = dst + 1; break;
        }
        case 0x2c: if (cond_ok(s, ins)) pc = dst; else pc++; break;                        /* JMPC */
        case 0x2d: {                                                                       /* JMPU */
            int b = (int)((R(0x2B0) >> ((ins >> 22) & 15)) & 1);
            if (b != (int)(num & 1)) pc = dst; else pc++;
            break;
        }
        default: pc++; break;                                     /* EMIT / SETEMIT (geometry shader) */
        }
    }
    return 0;
}

/* ---------------- vertex fetch ---------------- */

/* the vertex's attributes before the input permutation; returns their count */
/* a vertex or index buffer: offset from the attribute base (0x200), added in physical address space */
static uint32_t vtx_va(uint32_t off) { return pa_to_va(((R(0x200) & 0x1fffffff) << 3) + off); }

int pica_num_attrs(void) { return imm_active ? (int)(R(0x242) & 0xf) + 1 : (int)(R(0x202) >> 28) + 1; }
int pica_fetch_attrs(uint32_t index, V4 *attr) {
    if (imm_active) {
        int na = (int)(R(0x242) & 0xf) + 1; if (na > 12) na = 12;
        memcpy(attr, imm_v[index], (size_t)na * sizeof(V4));
        return na;
    }
    uint32_t fmt_lo = R(0x201), fmt_hi = R(0x202);
    int nattr = (int)(fmt_hi >> 28) + 1;
    for (int a = 0; a < nattr; a++) attr[a] = (V4){ 0, 0, 0, 1 };
    for (int a = 0; a < nattr && a < 12; a++) if ((fmt_hi >> (16 + a)) & 1) attr[a] = fixed_attr[a];
    for (int l = 0; l < 12; l++) {
        uint32_t off = R(0x203 + 3 * l), cl = R(0x204 + 3 * l), ch = R(0x205 + 3 * l);
        int ncomp = (int)(ch >> 28), stride = (int)((ch >> 16) & 0xff);
        if (!ncomp) continue;
        const uint32_t base = vtx_va(off) + index * (uint32_t)stride;
        uint32_t o = 0;   /* the offset in the vertex: each attribute starts aligned to its element size, padding to 4
                             (Azahar's vertex loader; from recomp-force, where a byte normal before short UVs read them a
                             byte early) */
        for (int k = 0; k < ncomp; k++) {
            uint32_t c = k < 8 ? (cl >> (4 * k)) & 15 : (ch >> (4 * (k - 8))) & 15;
            if (c >= 12) { o = ((o + 3) & ~3u) + (c - 11) * 4; continue; }
            uint32_t f = c < 8 ? (fmt_lo >> (4 * c)) & 15 : (fmt_hi >> (4 * (c - 8))) & 15;
            int type = f & 3, n = (int)(f >> 2) + 1, sz = type == 0 || type == 1 ? 1 : type == 2 ? 2 : 4;
            o = (o + (uint32_t)sz - 1) & ~((uint32_t)sz - 1);
            uint32_t p = base + o;
            o += (uint32_t)(n * sz);
            float v[4] = { 0, 0, 0, 1 };
            for (int i = 0; i < n; i++, p += (uint32_t)sz) {
                switch (type) {
                case 0: v[i] = (float)(int8_t)rd8(p); break;
                case 1: v[i] = (float)rd8(p); break;
                case 2: v[i] = (float)(int16_t)rd16(p); break;
                case 3: v[i] = f32u(rd32(p)); break;
                }
            }
            if (c < (uint32_t)nattr) attr[c] = (V4){ v[0], v[1], v[2], v[3] };
        }
    }
    return nattr;
}

int pica_fetch_ops(FetchOp *op, V4 *def) {
    if (imm_active) return -1;
    int nattr = pica_num_attrs();
    uint32_t fmt_lo = R(0x201), fmt_hi = R(0x202);
    for (int a = 0; a < nattr; a++) def[a] = (V4){ 0, 0, 0, 1 };
    for (int a = 0; a < nattr && a < 12; a++) if ((fmt_hi >> (16 + a)) & 1) def[a] = fixed_attr[a];
    int nop = 0;
    for (int l = 0; l < 12; l++) {
        uint32_t off = R(0x203 + 3 * l), cl = R(0x204 + 3 * l), ch = R(0x205 + 3 * l);
        int ncomp = (int)(ch >> 28), stride = (int)((ch >> 16) & 0xff);
        if (!ncomp) continue;
        const uint32_t base = vtx_va(off);
        uint32_t o = 0;   /* as pica_fetch_attrs: each attribute aligned to its element size, padding to 4 */
        for (int k = 0; k < ncomp; k++) {
            uint32_t c = k < 8 ? (cl >> (4 * k)) & 15 : (ch >> (4 * (k - 8))) & 15;
            if (c >= 12) { o = ((o + 3) & ~3u) + (c - 11) * 4; continue; }
            uint32_t f = c < 8 ? (fmt_lo >> (4 * c)) & 15 : (fmt_hi >> (4 * (c - 8))) & 15;
            int type = f & 3, n = (int)(f >> 2) + 1, sz = type == 0 || type == 1 ? 1 : type == 2 ? 2 : 4;
            o = (o + (uint32_t)sz - 1) & ~((uint32_t)sz - 1);
            if (c < (uint32_t)nattr && nop < 48) op[nop++] = (FetchOp){ base + o, (uint32_t)stride, (uint8_t)type, (uint8_t)n, (uint8_t)c, (uint8_t)l };
            o += (uint32_t)(n * sz);
        }
    }
    return nop;
}

/* pica_fetch_attrs for many vertices: the loader registers are decoded once per draw instead of once per vertex
   (the per-vertex decode was ~25% of the GX thread's busy time). out gets nattr vec4 per vertex. */
void pica_fetch_attrs_n(const uint32_t *index, uint32_t count, V4 *out) {
    int nattr = pica_num_attrs();
    FetchOp op[48]; V4 def[16];
    int nop = pica_fetch_ops(op, def);
    if (nop < 0) { for (uint32_t i = 0; i < count; i++) pica_fetch_attrs(index[i], out + (size_t)i * nattr); return; }
    for (uint32_t i = 0; i < count; i++) {
        V4 *a = out + (size_t)i * nattr;
        memcpy(a, def, (size_t)nattr * sizeof(V4));
        for (int o = 0; o < nop; o++) {
            const uint8_t *p = g_mem + op[o].addr + index[i] * op[o].stride;
            float v[4] = { 0, 0, 0, 1 };
            switch (op[o].type) {
            case 0: for (int k = 0; k < op[o].n; k++) v[k] = (float)(int8_t)p[k]; break;
            case 1: for (int k = 0; k < op[o].n; k++) v[k] = (float)p[k]; break;
            case 2: for (int k = 0; k < op[o].n; k++) { int16_t s; memcpy(&s, p + 2 * k, 2); v[k] = (float)s; } break;
            case 3: memcpy(v, p, (size_t)op[o].n * 4); break;
            }
            memcpy(&a[op[o].dst], v, sizeof v);
        }
    }
}

static void load_vertex(uint32_t index, VS *s) {
    V4 attr[16];
    int nattr = pica_fetch_attrs(index, attr);
    /* attribute a -> input register given by the permutation */
    uint64_t perm = (uint64_t)R(0x2BB) | (uint64_t)R(0x2BC) << 32;
    for (int a = 0; a < nattr; a++) s->in[(perm >> (4 * a)) & 15] = attr[a];
}

#ifdef __aarch64__
/* The same, up to sixteen vertices at a time: each instruction is taken apart once for a program and once run over all of
   them, uniforms are fetched once for the batch, and dot products are added up four vertices at a time. The results are
   those of vs_run to the bit (PWR_VS_CHECK=1 shades every vertex both ways and counts the differences). Branches on
   uniforms are the same for every vertex; where the vertices of a batch do not agree on a condition, or an instruction
   is one of the few not written here, vs_run takes the batch over from its start. The Switch shades everything here (its
   OpenGL runs no PICA vertex shaders); elsewhere PWR_VS_BATCH=1 turns it on. */
#define VB 16
typedef struct {
    uint8_t op, mask, rel, cond;         /* op: the PICA's, MAD and MADI as 0x30, compares as 0x2e */
    uint8_t s[3], dst;                   /* registers: 0-15 inputs, 16-31 temporaries, 32- uniforms; dst: 0-15 outputs, 16-31 temporaries */
    uint8_t sel[3], neg, relsrc;         /* swizzles; a bit for each negated source; the source the address register is for */
    uint8_t nsrc;
} VOp;
static VOp vop[4096]; static uint32_t vop_version = UINT32_MAX; static uint8_t vop_have[4096];
typedef struct {
    float32x4_t reg[32][VB];             /* inputs, temporaries */
    float32x4_t out[16][VB];
    int a0x[VB], a0y[VB], aL; uint32_t cx, cy;   /* cx, cy: a bit a vertex */
    uint32_t n, n4, all;                 /* vertices; the same rounded up to four; a bit for each */
} VBatch;

static int vop_decode(uint32_t pc) {     /* 0: not one for vb_run */
    const uint32_t ins = prog[pc], op = ins >> 26;
    VOp v; memset(&v, 0, sizeof v);
    uint32_t d;
    if (op >= 0x30) {
        const int madi = op < 0x38;
        d = swz[ins & 0x1f]; v.op = 0x30; v.dst = (ins >> 24) & 0x1f; v.nsrc = 3; v.rel = (ins >> 22) & 3; v.relsrc = madi ? 2 : 1;
        v.s[0] = (ins >> 17) & 0x1f; v.s[1] = madi ? (ins >> 12) & 0x1f : (ins >> 10) & 0x7f; v.s[2] = madi ? (ins >> 5) & 0x7f : (ins >> 5) & 0x1f;
    } else {
        const int inv = op >= 0x18 && op <= 0x1b;
        d = swz[ins & 0x7f]; v.op = (uint8_t)(op == 0x2f ? 0x2e : op); v.dst = (ins >> 21) & 0x1f; v.rel = (ins >> 19) & 3; v.relsrc = inv ? 1 : 0;
        v.s[0] = inv ? (ins >> 14) & 0x1f : (ins >> 12) & 0x7f; v.s[1] = inv ? (ins >> 7) & 0x7f : (ins >> 7) & 0x1f;
        v.cond = (uint8_t)(((ins >> 24) & 7) << 3 | ((ins >> 21) & 7));
        switch (op) {
        case 0x0b: case 0x0e: case 0x0f: case 0x12: case 0x13: v.nsrc = 1; break;
        case 0x00: case 0x01: case 0x02: case 0x03: case 0x18: case 0x08: case 0x09: case 0x0a: case 0x0c: case 0x0d: case 0x1a: case 0x1b: case 0x2e: case 0x2f: v.nsrc = 2; break;
        default: __atomic_store_n(&vop_have[pc], 2, __ATOMIC_RELEASE); return 0;
        }
    }
    v.sel[0] = (d >> 5) & 0xff; v.sel[1] = (d >> 14) & 0xff; v.sel[2] = (d >> 23) & 0xff;
    v.neg = (uint8_t)((d >> 4 & 1) | (d >> 13 & 1) << 1 | (d >> 22 & 1) << 2);
    v.mask = d & 0xf;
    if (v.s[v.relsrc] < 0x20) v.rel = 0;
    vop[pc] = v; __atomic_store_n(&vop_have[pc], 1, __ATOMIC_RELEASE);
    return 1;
}
/* a source for the batch: the registers themselves where nothing changes them, else t */
static inline __attribute__((always_inline)) const float32x4_t *vb_src(const VBatch *b, const VOp *v, int k, float32x4_t *t) {
    const uint32_t idx = v->s[k], sel = v->sel[k], n = b->n4; const uint32x4_t neg = vdupq_n_u32((uint32_t)(v->neg >> k & 1) << 31);
    if (idx < 0x20) {
        const float32x4_t *p = b->reg[idx];
        if (sel == 0x1b && !(v->neg >> k & 1)) return p;
        const uint8x16_t z = vs_swz[sel];
        for (uint32_t i = 0; i < n; i++) t[i] = vreinterpretq_f32_u32(veorq_u32(vreinterpretq_u32_u8(vqtbl1q_u8(vreinterpretq_u8_f32(p[i]), z)), neg));
        return t;
    }
    static const V4 ones = { 1, 1, 1, 1 };
    const uint8x16_t z = vs_swz[sel];
    if (k != v->relsrc || !v->rel || v->rel == 3) {
        const int ci = (int)idx - 0x20 + (k == v->relsrc && v->rel == 3 ? b->aL : 0);
        const V4 *p = ci >= 0 && ci < 96 ? &cf[ci] : &ones;
        const float32x4_t c = vreinterpretq_f32_u32(veorq_u32(vreinterpretq_u32_u8(vqtbl1q_u8(vld1q_u8((const uint8_t *)p), z)), neg));
        for (uint32_t i = 0; i < n; i++) t[i] = c;
        return t;
    }
    const int *a = v->rel == 1 ? b->a0x : b->a0y;
    for (uint32_t i = 0; i < n; i++) {
        const int ci = (int)idx - 0x20 + a[i];
        const V4 *p = ci >= 0 && ci < 96 ? &cf[ci] : &ones;
        t[i] = vreinterpretq_f32_u32(veorq_u32(vreinterpretq_u32_u8(vqtbl1q_u8(vld1q_u8((const uint8_t *)p), z)), neg));
    }
    return t;
}
static inline uint32x4_t vb_cmp(float32x4_t a, float32x4_t b, uint32_t op) {   /* cmp_op */
    switch (op) {
    case 0: return vceqq_f32(a, b);
    case 1: return vmvnq_u32(vceqq_f32(a, b));
    case 2: return vcltq_f32(a, b);
    case 3: return vcleq_f32(a, b);
    case 4: return vcgtq_f32(a, b);
    case 5: return vcgeq_f32(a, b);
    }
    return vdupq_n_u32(0);
}
static int vb_cond(const VBatch *b, uint32_t ins, int *same) {   /* cond_ok for the batch */
    const uint32_t x = (ins >> 25 & 1) ? b->cx : ~b->cx, y = (ins >> 24 & 1) ? b->cy : ~b->cy, op = (ins >> 22) & 3;
    const uint32_t r = (op == 0 ? x | y : op == 1 ? x & y : op == 2 ? x : y) & b->all;
    if (r != 0 && r != b->all) *same = 0;
    return r != 0;
}
#define VB_DIFFERS 9   /* the vertices do not agree, or an instruction for vs_run */
static int vb_run(VBatch *b, uint32_t pc, uint32_t end, int depth) {
    if (depth > 8) return 1;
    const uint32_t n = b->n4;
    while (pc < end && pc < 4096) {
        const uint32_t ins = prog[pc], op = ins >> 26;
        if (op < 0x20 || op >= 0x2e) {
            const uint8_t have = __atomic_load_n(&vop_have[pc], __ATOMIC_ACQUIRE);
            if (have != 1 && (have == 2 || !vop_decode(pc))) return VB_DIFFERS;
            const VOp *v = &vop[pc];
            float32x4_t ta[VB], tb[VB], tc[VB], r[VB];
            const float32x4_t *a = vb_src(b, v, 0, ta), *c = v->nsrc > 1 ? vb_src(b, v, 1, tb) : a;
            switch (v->op) {
            case 0x30: { const float32x4_t *e = vb_src(b, v, 2, tc); for (uint32_t i = 0; i < n; i++) r[i] = vaddq_f32(vs_mul(a[i], c[i]), e[i]); break; }
            case 0x00: for (uint32_t i = 0; i < n; i++) r[i] = vaddq_f32(a[i], c[i]); break;
            case 0x01: case 0x02: case 0x03: case 0x18:
                for (uint32_t i = 0; i < n; i += 4) {   /* four vertices' products side by side, added in vs_run's order */
                    const float32x4_t m0 = vs_mul(a[i], c[i]), m1 = vs_mul(a[i + 1], c[i + 1]), m2 = vs_mul(a[i + 2], c[i + 2]), m3 = vs_mul(a[i + 3], c[i + 3]);
                    const float32x4_t l0 = vzip1q_f32(m0, m1), l1 = vzip1q_f32(m2, m3), h0 = vzip2q_f32(m0, m1), h1 = vzip2q_f32(m2, m3);
                    const float32x4_t X = vreinterpretq_f32_f64(vzip1q_f64(vreinterpretq_f64_f32(l0), vreinterpretq_f64_f32(l1)));
                    const float32x4_t Y = vreinterpretq_f32_f64(vzip2q_f64(vreinterpretq_f64_f32(l0), vreinterpretq_f64_f32(l1)));
                    const float32x4_t Z = vreinterpretq_f32_f64(vzip1q_f64(vreinterpretq_f64_f32(h0), vreinterpretq_f64_f32(h1)));
                    float32x4_t t = vaddq_f32(vaddq_f32(X, Y), Z);
                    if (v->op == 0x02) t = vaddq_f32(t, vreinterpretq_f32_f64(vzip2q_f64(vreinterpretq_f64_f32(h0), vreinterpretq_f64_f32(h1))));
                    else if (v->op != 0x01) {   /* DPH: b's w as it is */
                        const float32x4_t w0 = vzip2q_f32(c[i], c[i + 1]), w1 = vzip2q_f32(c[i + 2], c[i + 3]);
                        t = vaddq_f32(t, vreinterpretq_f32_f64(vzip2q_f64(vreinterpretq_f64_f32(w0), vreinterpretq_f64_f32(w1))));
                    }
                    r[i] = vdupq_laneq_f32(t, 0); r[i + 1] = vdupq_laneq_f32(t, 1); r[i + 2] = vdupq_laneq_f32(t, 2); r[i + 3] = vdupq_laneq_f32(t, 3);
                }
                break;
            case 0x08: for (uint32_t i = 0; i < n; i++) r[i] = vs_mul(a[i], c[i]); break;
            case 0x09: case 0x1a: { const uint32x4_t one = vreinterpretq_u32_f32(vdupq_n_f32(1.0f)); for (uint32_t i = 0; i < n; i++) r[i] = vreinterpretq_f32_u32(vandq_u32(vcgeq_f32(a[i], c[i]), one)); break; }
            case 0x0a: case 0x1b: { const uint32x4_t one = vreinterpretq_u32_f32(vdupq_n_f32(1.0f)); for (uint32_t i = 0; i < n; i++) r[i] = vreinterpretq_f32_u32(vandq_u32(vcltq_f32(a[i], c[i]), one)); break; }
            case 0x0b: for (uint32_t i = 0; i < n; i++) r[i] = vrndmq_f32(a[i]); break;
            case 0x0c: for (uint32_t i = 0; i < n; i++) r[i] = vbslq_f32(vcgtq_f32(a[i], c[i]), a[i], c[i]); break;
            case 0x0d: for (uint32_t i = 0; i < n; i++) r[i] = vbslq_f32(vcltq_f32(a[i], c[i]), a[i], c[i]); break;
            case 0x0e: for (uint32_t i = 0; i < n; i++) r[i] = vdupq_n_f32(1.0f / vgetq_lane_f32(a[i], 0)); break;
            case 0x0f: for (uint32_t i = 0; i < n; i++) r[i] = vdupq_n_f32(1.0f / sqrtf(vgetq_lane_f32(a[i], 0))); break;
            case 0x12:
                for (uint32_t i = 0; i < n; i++) { if (v->mask & 8) b->a0x[i] = (int)vgetq_lane_f32(a[i], 0); if (v->mask & 4) b->a0y[i] = (int)vgetq_lane_f32(a[i], 1); }
                pc++; continue;
            case 0x13: {   /* MOV (its source may be its destination's own array: copied first) */
                if (a != ta) { memcpy(r, a, n * sizeof *r); break; }
                memcpy(r, ta, n * sizeof *r); break; }
            default: {     /* compares */
                uint32_t x = 0, y = 0;
                for (uint32_t i = 0; i < n; i++) { x |= (vgetq_lane_u32(vb_cmp(a[i], c[i], v->cond >> 3), 0) & 1) << i; y |= (vgetq_lane_u32(vb_cmp(a[i], c[i], v->cond & 7), 1) & 1) << i; }
                b->cx = x; b->cy = y; pc++; continue; }
            }
            float32x4_t *d = v->dst < 0x10 ? b->out[v->dst] : b->reg[v->dst];
            if (v->mask == 0xf) memcpy(d, r, n * sizeof *r);
            else { const uint32x4_t m = vs_dmask[v->mask]; for (uint32_t i = 0; i < n; i++) d[i] = vbslq_f32(m, r[i], d[i]); }
            pc++; continue;
        }
        const uint32_t dst = (ins >> 10) & 0xfff, num = ins & 0xff;
        int same = 1;
        switch (op) {   /* as vs_run */
        case 0x21: pc++; break;
        case 0x22: return 1;
        case 0x20: return 2;
        case 0x23: { const int c = vb_cond(b, ins, &same); if (!same) return VB_DIFFERS; if (c) return 2; pc++; break; }
        case 0x24: case 0x25: case 0x26: {
            const int take = op == 0x24 ? 1 : op == 0x25 ? vb_cond(b, ins, &same) : (int)((R(0x2B0) >> ((ins >> 22) & 15)) & 1);
            if (!same) return VB_DIFFERS;
            if (take) { const int r = vb_run(b, dst, dst + num, depth + 1); if (r == 1 || r == VB_DIFFERS) return r; }
            pc++; break;
        }
        case 0x27: case 0x28: {
            const int c = op == 0x27 ? (int)((R(0x2B0) >> ((ins >> 22) & 15)) & 1) : vb_cond(b, ins, &same);
            if (!same) return VB_DIFFERS;
            const int r = c ? vb_run(b, pc + 1, dst, depth + 1) : vb_run(b, dst, dst + num, depth + 1);
            if (r) return r;
            pc = dst + num; break;
        }
        case 0x29: {
            const uint32_t iu = R(0x2B1 + ((ins >> 22) & 3));
            const int count = (int)(iu & 0xff), step = (int8_t)(iu >> 16);
            b->aL = (int)((iu >> 8) & 0xff);
            for (int i = 0; i <= count; i++) {
                const int r = vb_run(b, pc + 1, dst + 1, depth + 1);
                if (r == 1 || r == VB_DIFFERS) return r;
                if (r == 2) break;
                b->aL += step;
            }
            pc = dst + 1; break;
        }
        case 0x2c: { const int c = vb_cond(b, ins, &same); if (!same) return VB_DIFFERS; if (c) pc = dst; else pc++; break; }
        case 0x2d: if ((int)((R(0x2B0) >> ((ins >> 22) & 15)) & 1) != (int)(num & 1)) pc = dst; else pc++; break;
        default: pc++; break;
        }
    }
    return 0;
}

/* a draw's set-up for the batches: the attributes' fetches and the output map, once */
#ifdef __SWITCH__
#include "pica_vsjit.h"
#else
typedef void (*VjFn)(void *, const void *, const uint32_t *, const void *, const void *, const void *);
#endif
static struct { int on, nop, nattr; FetchOp op[48]; V4 def[16]; uint8_t in[16]; int16_t sem[24]; VjFn jit; } vbd;   /* sem: output register * 4 + component; -1: 0, -2: 1 */
static int vb_enabled(void) {
    static int on = -1;
    if (on < 0) {
#ifdef __SWITCH__
        on = getenv("PWR_VS_NO_BATCH") == NULL;
#else
        on = getenv("PWR_VS_BATCH") != NULL;
#endif
    }
    return on;
}
static void vb_draw(void) {   /* (before the draw's vertices are shaded: the GX thread) */
    vbd.on = 0;
    if (!vb_enabled() || getenv_sample()) return;
    if (!__atomic_load_n(&vs_tables, __ATOMIC_ACQUIRE)) vs_make_tables();
    if (vop_version != pica_vs_version) { memset(vop_have, 0, sizeof vop_have); vop_version = pica_vs_version; }
    vbd.nattr = imm_active ? (int)(R(0x242) & 0xf) + 1 : pica_num_attrs();
    if (vbd.nattr > 16) return;
    if (imm_active && vbd.nattr > 12) vbd.nattr = 12;
    vbd.nop = imm_active ? -1 : pica_fetch_ops(vbd.op, vbd.def);
    const uint64_t perm = (uint64_t)R(0x2BB) | (uint64_t)R(0x2BC) << 32;
    for (int a = 0; a < vbd.nattr; a++) vbd.in[a] = (perm >> (4 * a)) & 15;
    for (int i = 0; i < 24; i++) vbd.sem[i] = -1;
    vbd.sem[3] = vbd.sem[11] = -2;
    const int nout = (int)(R(0x04F) & 7);
    for (int i = 0, o = 0; i < 16 && o < nout; i++) {
        if (!((R(0x2BD) >> i) & 1)) continue;
        const uint32_t m = R(0x050 + o);
        for (int c = 0; c < 4; c++) { const uint32_t se = (m >> (8 * c)) & 0x1f; if (se < 24) vbd.sem[se] = (int16_t)(4 * i + c); }
        o++;
    }
    /* (the programs' instructions are taken apart by whichever worker meets them first: each writes the same) */
    vbd.jit = NULL;
#ifdef __SWITCH__
    {   /* the program as code (pica_vsjit.h), looked up again when the game has uploaded words or moved the entry */
        static int jit_on = -1; if (jit_on < 0) jit_on = getenv("PWR_VS_NO_JIT") == NULL;
        static uint32_t ver = UINT32_MAX, entry = UINT32_MAX; static VjFn fn;
        if (jit_on && (ver != pica_vs_version || entry != (R(0x2BA) & 0xffff))) { ver = pica_vs_version; entry = R(0x2BA) & 0xffff; fn = vj_get(pica_vs_prog, entry); }
        if (jit_on) vbd.jit = fn;
    }
#endif
    vbd.on = 1;
}
/* the draw's vertices with the program's code: one at a time, its registers in st (inputs, temporaries, outputs) */
static void shade_jit(const uint32_t *index, const uint32_t *slot, uint32_t n, Vtx *to) {
    static __thread struct { V4 in[16], r[16], out[16], ta, tb, tr; int cx, cy, pad[2]; } st __attribute__((aligned(16)));   /* (ta-cy: pica_vsjit.h's calls) */
    static const V4 ones = { 1, 1, 1, 1 };
    const VjFn fn = vbd.jit;
    for (uint32_t i = 0; i < n; i++) {
        memset(&st, 0, sizeof st);
        if (vbd.nop < 0) for (int a = 0; a < vbd.nattr; a++) st.in[vbd.in[a]] = imm_v[index[i]][a];
        else {
            V4 at[16];
            memcpy(at, vbd.def, (size_t)vbd.nattr * sizeof(V4));
            for (int o = 0; o < vbd.nop; o++) {
                const FetchOp *f = &vbd.op[o];
                const uint8_t *p = g_mem + f->addr + index[i] * f->stride;
                float v[4] = { 0, 0, 0, 1 };
                switch (f->type) {
                case 0: for (int k = 0; k < f->n; k++) v[k] = (float)(int8_t)p[k]; break;
                case 1: for (int k = 0; k < f->n; k++) v[k] = (float)p[k]; break;
                case 2: for (int k = 0; k < f->n; k++) { int16_t s; memcpy(&s, p + 2 * k, 2); v[k] = (float)s; } break;
                default: memcpy(v, p, (size_t)f->n * 4); break;
                }
                memcpy(&at[f->dst], v, sizeof v);
            }
            for (int a = 0; a < vbd.nattr; a++) st.in[vbd.in[a]] = at[a];
        }
        fn(&st, cf, pica_regs, vs_swz, vs_dmask, &ones);
        float sem[24];
        for (int k = 0; k < 24; k++) { const int s = vbd.sem[k]; if (s >= 0) memcpy(&sem[k], (const uint8_t *)&st.out[s >> 2] + 4 * (s & 3), 4); else sem[k] = s == -1 ? 0.f : 1.f; }
        Vtx v;
        v.pos = (V4){ sem[0], sem[1], sem[2], sem[3] };
        v.col = (V4){ fminf(fabsf(sem[8]), 1), fminf(fabsf(sem[9]), 1), fminf(fabsf(sem[10]), 1), fminf(fabsf(sem[11]), 1) };
        v.uv[0][0] = sem[12]; v.uv[0][1] = sem[13]; v.uv[1][0] = sem[14]; v.uv[1][1] = sem[15];
        v.uv[2][0] = sem[22]; v.uv[2][1] = sem[23]; v.tw = sem[16];
        v.quat = (V4){ sem[4], sem[5], sem[6], sem[7] };
        v.view[0] = sem[18]; v.view[1] = sem[19]; v.view[2] = sem[20];
        to[slot[i]] = v;
    }
}
static Vtx shade_vertex(uint32_t index);
static void shade_batch(const uint32_t *index, const uint32_t *slot, uint32_t n, Vtx *to) {
    static __thread VBatch b;
    b.n = n; b.n4 = (n + 3) & ~3u; b.all = (1u << n) - 1;
    memset(b.reg, 0, sizeof b.reg); memset(b.out, 0, sizeof b.out);
    memset(b.a0x, 0, sizeof b.a0x); memset(b.a0y, 0, sizeof b.a0y); b.aL = 0; b.cx = b.cy = 0;
    if (vbd.nop < 0) {   /* immediate mode */
        for (uint32_t i = 0; i < n; i++) for (int a = 0; a < vbd.nattr; a++) b.reg[vbd.in[a]][i] = vld1q_f32(&imm_v[index[i]][a].x);
    } else {
        V4 at[16][VB];
        for (int a = 0; a < vbd.nattr; a++) for (uint32_t i = 0; i < n; i++) at[a][i] = vbd.def[a];
        for (int o = 0; o < vbd.nop; o++) {
            const FetchOp *f = &vbd.op[o]; V4 *d = at[f->dst];
            for (uint32_t i = 0; i < n; i++) {
                const uint8_t *p = g_mem + f->addr + index[i] * f->stride;
                float v[4] = { 0, 0, 0, 1 };
                switch (f->type) {
                case 0: for (int k = 0; k < f->n; k++) v[k] = (float)(int8_t)p[k]; break;
                case 1: for (int k = 0; k < f->n; k++) v[k] = (float)p[k]; break;
                case 2: for (int k = 0; k < f->n; k++) { int16_t s; memcpy(&s, p + 2 * k, 2); v[k] = (float)s; } break;
                default: memcpy(v, p, (size_t)f->n * 4); break;
                }
                memcpy(&d[i], v, sizeof v);
            }
        }
        for (int a = 0; a < vbd.nattr; a++) for (uint32_t i = 0; i < n; i++) b.reg[vbd.in[a]][i] = vld1q_f32(&at[a][i].x);
    }
    if (vb_run(&b, R(0x2BA) & 0xffff, 4096, 0) == VB_DIFFERS) {
        for (uint32_t i = 0; i < n; i++) to[slot[i]] = shade_vertex(index[i]);
        return;
    }
    for (uint32_t i = 0; i < n; i++) {
        float sem[24];
        for (int k = 0; k < 24; k++) { const int s = vbd.sem[k]; if (s >= 0) memcpy(&sem[k], (const uint8_t *)&b.out[s >> 2][i] + 4 * (s & 3), 4); else sem[k] = s == -1 ? 0.f : 1.f; }
        Vtx v;
        v.pos = (V4){ sem[0], sem[1], sem[2], sem[3] };
        v.col = (V4){ fminf(fabsf(sem[8]), 1), fminf(fabsf(sem[9]), 1), fminf(fabsf(sem[10]), 1), fminf(fabsf(sem[11]), 1) };
        v.uv[0][0] = sem[12]; v.uv[0][1] = sem[13]; v.uv[1][0] = sem[14]; v.uv[1][1] = sem[15];
        v.uv[2][0] = sem[22]; v.uv[2][1] = sem[23]; v.tw = sem[16];
        v.quat = (V4){ sem[4], sem[5], sem[6], sem[7] };
        v.view[0] = sem[18]; v.view[1] = sem[19]; v.view[2] = sem[20];
        to[slot[i]] = v;
    }
}
/* PWR_VS_CHECK=1 (a test): the batch's vertices against vs_run's, to the bit */
static void vb_check(const uint32_t *index, const uint32_t *slot, uint32_t n, const Vtx *got) {
    static atomic_uint checked, wrong, told;
    for (uint32_t i = 0; i < n; i++) {
        const Vtx want = shade_vertex(index[i]);
        const unsigned c = atomic_fetch_add(&checked, 1) + 1;
        if (memcmp(&want, &got[slot[i]], sizeof want)) {
            atomic_fetch_add(&wrong, 1);
            if (atomic_fetch_add(&told, 1) < 8) {
                const uint32_t *a = (const uint32_t *)&want, *b = (const uint32_t *)&got[slot[i]]; int k = 0; while (a[k] == b[k]) k++;
                fprintf(stderr, "vscheck: program %03x vertex %u: word %d is %08x, not %08x\n", R(0x2BA) & 0xffff, index[i], k, b[k], a[k]);
            }
        }
        if (c % 1000000 == 0) fprintf(stderr, "vscheck: %u vertices both ways, %u differ\n", c, atomic_load(&wrong));
    }
}
#endif

static Vtx shade_vertex(uint32_t index) {
    VS s; memset(&s, 0, sizeof s);
#ifdef __aarch64__
    if (!__atomic_load_n(&vs_tables, __ATOMIC_ACQUIRE)) vs_make_tables();
#endif
    load_vertex(index, &s);
    vs_run(&s, R(0x2BA) & 0xffff, 4096, 0);
    /* output map: register 0x50+i holds the semantics of output register i's x,y,z,w */
    float sem[24]; for (int i = 0; i < 24; i++) sem[i] = 0;
    sem[3] = 1; sem[11] = 1;
    int nout = (int)(R(0x04F) & 7);
    for (int i = 0, o = 0; i < 16 && o < nout; i++) {
        if (!((R(0x2BD) >> i) & 1)) continue;
        uint32_t m = R(0x050 + o);
        for (int c = 0; c < 4; c++) { uint32_t se = (m >> (8 * c)) & 0x1f; if (se < 24) sem[se] = comp(s.out[i], c); }
        o++;
    }
    Vtx v;
    v.pos = (V4){ sem[0], sem[1], sem[2], sem[3] };
    static int nd; if (nd < 2 && v.pos.x != v.pos.x && getenv("PWR_SW_SAMPLE")) {
        nd++;
        fprintf(stderr, "sw: NaN vertex idx=%u entry=%x nattr=%u perm=%08x:%08x fmt=%08x:%08x base=%08x\n", index, R(0x2BA) & 0xffff, (R(0x202) >> 28) + 1, R(0x2BB), R(0x2BC), R(0x201), R(0x202), R(0x200));
        for (int i = 0; i < 8; i++) fprintf(stderr, "    v%d=(%g %g %g %g) r%d=(%g %g %g %g)\n", i, s.in[i].x, s.in[i].y, s.in[i].z, s.in[i].w, i, s.r[i].x, s.r[i].y, s.r[i].z, s.r[i].w);
        for (int i = 0; i < 8; i++) fprintf(stderr, "    c%d=(%g %g %g %g)\n", i, cf[i].x, cf[i].y, cf[i].z, cf[i].w);
        for (int l = 0; l < 3; l++) fprintf(stderr, "    loader%d off=%08x comps=%08x hi=%08x\n", l, R(0x203 + 3 * l), R(0x204 + 3 * l), R(0x205 + 3 * l));
        fprintf(stderr, "    uniform mode reg 0x2C0=%08x\n", R(0x2C0));
    }
    v.col = (V4){ fminf(fabsf(sem[8]), 1), fminf(fabsf(sem[9]), 1), fminf(fabsf(sem[10]), 1), fminf(fabsf(sem[11]), 1) };
    v.uv[0][0] = sem[12]; v.uv[0][1] = sem[13]; v.uv[1][0] = sem[14]; v.uv[1][1] = sem[15];
    v.uv[2][0] = sem[22]; v.uv[2][1] = sem[23]; v.tw = sem[16];
    v.quat = (V4){ sem[4], sem[5], sem[6], sem[7] };
    v.view[0] = sem[18]; v.view[1] = sem[19]; v.view[2] = sem[20];
    return v;
}

/* ---------------- textures ---------------- */
static const uint8_t mx[8] = { 0, 1, 4, 5, 16, 17, 20, 21 }, my[8] = { 0, 2, 8, 10, 32, 34, 40, 42 };
const int pica_tex_bpp[14] = { 32, 24, 16, 16, 16, 16, 16, 8, 8, 8, 4, 4, 4, 8 };
static const int etc_mod[8][2] = { { 2, 8 }, { 5, 17 }, { 9, 29 }, { 13, 42 }, { 18, 60 }, { 24, 80 }, { 33, 106 }, { 47, 183 } };

static uint32_t etc_texel(uint32_t blk, int x, int y, int alpha) {
    uint64_t v = (uint64_t)rd32(blk + (alpha ? 8 : 0)) | (uint64_t)rd32(blk + (alpha ? 12 : 4)) << 32;
    uint32_t hi = (uint32_t)(v >> 32), lo = (uint32_t)v;
    int flip = hi & 1, diff = (hi >> 1) & 1, sub = flip ? (y >= 2) : (x >= 2);
    int r, g, b;
    if (diff) {
        int r1 = hi >> 27 & 31, g1 = hi >> 19 & 31, b1 = hi >> 11 & 31;
        if (sub) { r1 += ((int)(hi >> 24 & 7) ^ 4) - 4; g1 += ((int)(hi >> 16 & 7) ^ 4) - 4; b1 += ((int)(hi >> 8 & 7) ^ 4) - 4; }
        r = (r1 << 3) | (r1 >> 2 & 7); g = (g1 << 3) | (g1 >> 2 & 7); b = (b1 << 3) | (b1 >> 2 & 7);
    } else {
        r = (int)(sub ? hi >> 24 & 15 : hi >> 28 & 15) * 17; g = (int)(sub ? hi >> 16 & 15 : hi >> 20 & 15) * 17; b = (int)(sub ? hi >> 8 & 15 : hi >> 12 & 15) * 17;
    }
    int tbl = (int)(sub ? hi >> 2 & 7 : hi >> 5 & 7), k = x * 4 + y;
    int idx = (int)((lo >> k) & 1) | (int)(((lo >> (k + 16)) & 1) << 1);
    int d = idx == 0 ? etc_mod[tbl][0] : idx == 1 ? etc_mod[tbl][1] : idx == 2 ? -etc_mod[tbl][0] : -etc_mod[tbl][1];
    r += d; g += d; b += d;
    r = r < 0 ? 0 : r > 255 ? 255 : r; g = g < 0 ? 0 : g > 255 ? 255 : g; b = b < 0 ? 0 : b > 255 ? 255 : b;
    int a = 255;
    if (alpha) { uint64_t am = (uint64_t)rd32(blk) | (uint64_t)rd32(blk + 4) << 32; a = (int)((am >> (k * 4)) & 15) * 17; }
    return (uint32_t)r | (uint32_t)g << 8 | (uint32_t)b << 16 | (uint32_t)a << 24;
}

/* texel at memory coordinates (x, y), RGBA8 packed r | g<<8 | b<<16 | a<<24 */
uint32_t pica_texel(uint32_t addr, int fmt, int w, int x, int y) {
    if (fmt == 12 || fmt == 13) {
        int bs = fmt == 13 ? 16 : 8;
        uint32_t tile = (uint32_t)((y / 8) * (w / 8) + x / 8), sub = (uint32_t)(((y & 7) / 4) * 2 + (x & 7) / 4);
        return etc_texel(addr + (tile * 4 + sub) * (uint32_t)bs, x & 3, y & 3, fmt == 13);
    }
    uint32_t i = mx[x & 7] + my[y & 7] + (uint32_t)(x & ~7) * 8 + (uint32_t)(y & ~7) * (uint32_t)w;
    int bpp = pica_tex_bpp[fmt];
    uint32_t p = addr + i * (uint32_t)bpp / 8, v; int r, g, b, a = 255;
    switch (fmt) {
    case 0: return (uint32_t)rd8(p + 3) | rd8(p + 2) << 8 | rd8(p + 1) << 16 | rd8(p) << 24;
    case 1: return (uint32_t)rd8(p + 2) | rd8(p + 1) << 8 | rd8(p) << 16 | 0xff000000u;
    case 2: v = rd16(p); r = (v >> 11) * 255 / 31; g = (v >> 6 & 31) * 255 / 31; b = (v >> 1 & 31) * 255 / 31; a = (v & 1) * 255; break;
    case 3: v = rd16(p); r = (v >> 11) * 255 / 31; g = (v >> 5 & 63) * 255 / 63; b = (v & 31) * 255 / 31; break;
    case 4: v = rd16(p); r = (v >> 12) * 17; g = (v >> 8 & 15) * 17; b = (v >> 4 & 15) * 17; a = (v & 15) * 17; break;
    case 5: v = rd16(p); r = g = b = (int)(v >> 8); a = (int)(v & 0xff); break;
    case 6: v = rd16(p); r = (int)(v >> 8); g = (int)(v & 0xff); b = 0; break;
    case 7: r = g = b = (int)rd8(p); break;
    case 8: r = g = b = 0; a = (int)rd8(p); break;
    case 9: v = rd8(p); r = g = b = (int)(v >> 4) * 17; a = (int)(v & 15) * 17; break;
    case 10: v = rd8(p); r = g = b = (int)((i & 1) ? v >> 4 : v & 15) * 17; break;
    case 11: v = rd8(p); r = g = b = 0; a = (int)((i & 1) ? v >> 4 : v & 15) * 17; break;
    default: return 0xffff00ffu;
    }
    return (uint32_t)r | (uint32_t)g << 8 | (uint32_t)b << 16 | (uint32_t)a << 24;
}

/* One ETC1 block (8 bytes, or 16 with ETC1A4's alpha first), all 16 texels as etc_texel gives them, c[x * 4 + y]: what
   depends on the block alone (its words, base colors, tables) once instead of per texel */
static void etc_block(const uint8_t *blk, int alpha, uint32_t c[16]) {
    uint32_t w0, w1; memcpy(&w0, blk + (alpha ? 8 : 0), 4); memcpy(&w1, blk + (alpha ? 12 : 4), 4);
    uint32_t hi = w1, lo = w0;
    int flip = hi & 1, diff = (hi >> 1) & 1, base[2][3], tbl[2];
    for (int sub = 0; sub < 2; sub++) {
        int r, g, b;
        if (diff) {
            int r1 = hi >> 27 & 31, g1 = hi >> 19 & 31, b1 = hi >> 11 & 31;
            if (sub) { r1 += ((int)(hi >> 24 & 7) ^ 4) - 4; g1 += ((int)(hi >> 16 & 7) ^ 4) - 4; b1 += ((int)(hi >> 8 & 7) ^ 4) - 4; }
            r = (r1 << 3) | (r1 >> 2 & 7); g = (g1 << 3) | (g1 >> 2 & 7); b = (b1 << 3) | (b1 >> 2 & 7);
        } else {
            r = (int)(sub ? hi >> 24 & 15 : hi >> 28 & 15) * 17; g = (int)(sub ? hi >> 16 & 15 : hi >> 20 & 15) * 17; b = (int)(sub ? hi >> 8 & 15 : hi >> 12 & 15) * 17;
        }
        base[sub][0] = r; base[sub][1] = g; base[sub][2] = b; tbl[sub] = (int)(sub ? hi >> 2 & 7 : hi >> 5 & 7);
    }
    uint32_t pal[2][4];   /* each half's four colors (modifier and clamp done), alpha 255 */
    for (int sub = 0; sub < 2; sub++) for (int idx = 0; idx < 4; idx++) {
        const int *m = etc_mod[tbl[sub]];
        int d = idx == 0 ? m[0] : idx == 1 ? m[1] : idx == 2 ? -m[0] : -m[1];
        int r = base[sub][0] + d, g = base[sub][1] + d, b = base[sub][2] + d;
        r = r < 0 ? 0 : r > 255 ? 255 : r; g = g < 0 ? 0 : g > 255 ? 255 : g; b = b < 0 ? 0 : b > 255 ? 255 : b;
        pal[sub][idx] = (uint32_t)r | (uint32_t)g << 8 | (uint32_t)b << 16 | 0xff000000u;
    }
    uint64_t am = 0;
    if (alpha) { uint32_t a0, a1; memcpy(&a0, blk, 4); memcpy(&a1, blk + 4, 4); am = (uint64_t)a0 | (uint64_t)a1 << 32; }
    for (int k = 0; k < 16; k++) {   /* k = x * 4 + y */
        int x = k >> 2, y = k & 3, sub = flip ? (y >= 2) : (x >= 2);
        uint32_t v = pal[sub][((lo >> k) & 1) | (((lo >> (k + 16)) & 1) << 1)];
        if (alpha) v = (v & 0xffffffu) | (uint32_t)((am >> (k * 4)) & 15) * 17u << 24;
        c[k] = v;
    }
}

/* Tile rows ty0, ty0 + step, ... of a texture level, as pica_texel gives them, into out (w * h texels; row j is memory
   row h - 1 - j, as pica_vk.c uploads it): by 8x8 tiles in memory order, ETC1 by 4x4 blocks (w and h multiples of 8) */
static uint8_t tx_of[64], ty_of[64], c5[32], c6[64];   /* Morton index in a tile -> (x, y); pica_texel's 5- and 6-bit expansions */
static void decode_tile_rows(const uint8_t *src, int fmt, uint32_t w, uint32_t h, uint32_t *out, uint32_t ty0, uint32_t step) {
    const uint32_t tw = w / 8, th = h / 8;
    if (fmt == 12 || fmt == 13) {
        const int bs = fmt == 13 ? 16 : 8; uint32_t c[16];
        for (uint32_t ty = ty0; ty < th; ty += step) for (uint32_t tx = 0; tx < tw; tx++) {
            const uint8_t *tile = src + ((size_t)ty * tw + tx) * 4 * (size_t)bs;
            for (int sub = 0; sub < 4; sub++) {
                etc_block(tile + sub * bs, fmt == 13, c);
                uint32_t bx = tx * 8 + (uint32_t)(sub & 1) * 4, by = ty * 8 + (uint32_t)(sub >> 1) * 4;
                for (uint32_t y = 0; y < 4; y++) {
                    uint32_t *row = out + (size_t)(h - 1 - (by + y)) * w + bx;
                    row[0] = c[0 + y]; row[1] = c[4 + y]; row[2] = c[8 + y]; row[3] = c[12 + y];
                }
            }
        }
        return;
    }
    const uint32_t bpp = (uint32_t)pica_tex_bpp[fmt];
    for (uint32_t ty = ty0; ty < th; ty += step) for (uint32_t tx = 0; tx < tw; tx++) {
        const uint32_t t0 = (ty * tw + tx) * 64;   /* the tile's first texel index */
        uint32_t *base = out + (size_t)(h - 1 - ty * 8) * w + tx * 8;   /* (x, y) of the tile -> base[x - y * w] */
        for (uint32_t i = 0; i < 64; i++) {
            const uint32_t idx = t0 + i; const uint8_t *p = src + (size_t)idx * bpp / 8;
            uint32_t v, r, a, o;
            switch (fmt) {
            case 0: o = (uint32_t)p[3] | p[2] << 8 | p[1] << 16 | (uint32_t)p[0] << 24; break;
            case 1: o = (uint32_t)p[2] | p[1] << 8 | p[0] << 16 | 0xff000000u; break;
            case 2: v = (uint32_t)p[0] | p[1] << 8; o = c5[v >> 11] | c5[v >> 6 & 31] << 8 | c5[v >> 1 & 31] << 16 | (v & 1) * 255u << 24; break;
            case 3: v = (uint32_t)p[0] | p[1] << 8; o = c5[v >> 11] | c6[v >> 5 & 63] << 8 | c5[v & 31] << 16 | 0xff000000u; break;
            case 4: v = (uint32_t)p[0] | p[1] << 8; o = (v >> 12) * 17 | (v >> 8 & 15) * 17 << 8 | (v >> 4 & 15) * 17 << 16 | (v & 15) * 17 << 24; break;
            case 5: v = (uint32_t)p[0] | p[1] << 8; r = v >> 8; o = r | r << 8 | r << 16 | (v & 0xff) << 24; break;
            case 6: v = (uint32_t)p[0] | p[1] << 8; o = (v >> 8) | (v & 0xff) << 8 | 0xff000000u; break;
            case 7: r = p[0]; o = r | r << 8 | r << 16 | 0xff000000u; break;
            case 8: o = (uint32_t)p[0] << 24; break;
            case 9: v = p[0]; r = (v >> 4) * 17; a = (v & 15) * 17; o = r | r << 8 | r << 16 | a << 24; break;
            case 10: v = p[0]; r = ((idx & 1) ? v >> 4 : v & 15) * 17; o = r | r << 8 | r << 16 | 0xff000000u; break;
            default: v = p[0]; a = ((idx & 1) ? v >> 4 : v & 15) * 17; o = a << 24; break;   /* 11: A4 */
            }
            base[(ptrdiff_t)tx_of[i] - (ptrdiff_t)ty_of[i] * (ptrdiff_t)w] = o;
        }
    }
}
static void pool_run(void (*job)(int id, int n));
static struct { const uint8_t *src; int fmt; uint32_t w, h; uint32_t *out; } dec;   /* the GX thread's decode, for the pool */
static void decode_job(int id, int n) { decode_tile_rows(dec.src, dec.fmt, dec.w, dec.h, dec.out, (uint32_t)id, (uint32_t)n); }
/* A whole texture level as pica_texel gives it, into out (w * h texels; row j is memory row h - 1 - j). Per texel
   through pica_texel, a 1024x1024 ETC1 texture with its mipmaps took 39 ms of the GX thread on a Steam Deck the first
   time it was drawn (2026-11-03); by blocks ~5 ms, and levels from 128x128 up are shared with the worker pool (its
   threads are idle while the GPU renders). GX thread only. */
void pica_decode_level(uint32_t addr, int fmt, uint32_t w, uint32_t h, uint32_t *out) {
    if (w < 8 || h < 8 || (w & 7) || (h & 7) || fmt < 0 || fmt > 13) {   /* not whole tiles: texel by texel */
        for (uint32_t j = 0; j < h; j++) for (uint32_t x = 0; x < w; x++) out[(size_t)j * w + x] = pica_texel(addr, fmt, (int)w, (int)x, (int)(h - 1 - j));
        return;
    }
    static int ready;
    if (!ready) {
        for (int y = 0; y < 8; y++) for (int x = 0; x < 8; x++) { tx_of[mx[x] + my[y]] = (uint8_t)x; ty_of[mx[x] + my[y]] = (uint8_t)y; }
        for (int i = 0; i < 32; i++) c5[i] = (uint8_t)(i * 255 / 31);
        for (int i = 0; i < 64; i++) c6[i] = (uint8_t)(i * 255 / 63);
        ready = 1;
    }
    if (w * h < 128 * 128) { decode_tile_rows(g_mem + addr, fmt, w, h, out, 0, 1); return; }
    dec.src = g_mem + addr; dec.fmt = fmt; dec.w = w; dec.h = h; dec.out = out;
    pool_run(decode_job);
}

typedef struct { float r, g, b, a; } C4;
static C4 unpack(uint32_t v) { return (C4){ (v & 255) / 255.f, (v >> 8 & 255) / 255.f, (v >> 16 & 255) / 255.f, (v >> 24) / 255.f }; }

static int wrap(int c, int size, int mode) {
    switch (mode) {
    case 0: return c < 0 ? 0 : c >= size ? size - 1 : c;                         /* clamp to edge */
    case 1: return (c < 0 || c >= size) ? -1 : c;                                  /* clamp to border */
    case 3: { int m = ((c % (2 * size)) + 2 * size) % (2 * size); return m < size ? m : 2 * size - 1 - m; }   /* mirror */
    default: return ((c % size) + size) % size;                                    /* repeat */
    }
}

static C4 sample(int unit, float u, float v) {
    static const int dimr[3] = { 0x082, 0x092, 0x09A }, parr[3] = { 0x083, 0x093, 0x09B }, addrr[3] = { 0x085, 0x095, 0x09D }, fmtr[3] = { 0x08E, 0x096, 0x09E }, bordr[3] = { 0x081, 0x091, 0x099 };
    uint32_t dim = R(dimr[unit]), par = R(parr[unit]);
    int h = (int)(dim & 0x7ff), w = (int)((dim >> 16) & 0x7ff), fmt = (int)(R(fmtr[unit]) & 15);
    uint32_t addr = pa_to_va(R(addrr[unit]) << 3);
    if (!w || !h || !addr || fmt > 13) return (C4){ 1, 1, 1, 1 };
    int ws = (int)((par >> 12) & 7), wt = (int)((par >> 8) & 7), lin = (par >> 1) & 1;
    float fs = u * (float)w, ft = v * (float)h;
    if (lin) { fs -= 0.5f; ft -= 0.5f; }
    int s0 = (int)floorf(fs), t0 = (int)floorf(ft);
    C4 out = { 0, 0, 0, 0 };
    int taps = lin ? 2 : 1;
    float fx = fs - (float)s0, fy = ft - (float)t0;
    for (int j = 0; j < taps; j++) for (int i = 0; i < taps; i++) {
        int x = wrap(s0 + i, w, ws), y = wrap(t0 + j, h, wt);
        C4 c = (x < 0 || y < 0) ? unpack(R(bordr[unit])) : unpack(pica_texel(addr, fmt, w, x, h - 1 - y));
        float wgt = lin ? (i ? fx : 1 - fx) * (j ? fy : 1 - fy) : 1;
        out.r += c.r * wgt; out.g += c.g * wgt; out.b += c.b * wgt; out.a += c.a * wgt;
    }
    return out;
}

/* ---------------- fragment pipeline ---------------- */
static const int tev_base[6] = { 0x0C0, 0x0C8, 0x0D0, 0x0D8, 0x0F0, 0x0F8 };

static inline float clampf(float v) { return v < 0 ? 0 : v > 1 ? 1 : v; }

/* ---------------- fragment lighting ---------------- */
typedef struct { float x, y, z; } V3;
static inline V3 v3(float x, float y, float z) { return (V3){ x, y, z }; }
static inline V3 vadd(V3 a, V3 b) { return v3(a.x + b.x, a.y + b.y, a.z + b.z); }
static inline V3 vsub(V3 a, V3 b) { return v3(a.x - b.x, a.y - b.y, a.z - b.z); }
static inline V3 vscale(V3 a, float s) { return v3(a.x * s, a.y * s, a.z * s); }
static inline float vdot(V3 a, V3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
static inline V3 vcross(V3 a, V3 b) { return v3(a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x); }
static inline V3 vnorm(V3 a) { float l = sqrtf(vdot(a, a)); return l > 0 ? vscale(a, 1 / l) : a; }
float pica_f16(uint32_t v) {   /* PICA float16: 1.5.10, bias 15 */
    v &= 0xffff; uint32_t sign = v >> 15, exp = (v >> 10) & 31, mant = v & 0x3ff, bits;
    if (!exp && !mant) bits = sign << 31;
    else if (exp == 31) bits = sign << 31 | 0xffu << 23 | mant << 13;
    else bits = sign << 31 | (exp + 112) << 23 | mant << 13;
    float f; memcpy(&f, &bits, 4); return f;
}
float pica_f20(uint32_t v) {   /* 1.7.12, bias 63 */
    v &= 0xfffff; uint32_t sign = v >> 19, exp = (v >> 12) & 0x7f, mant = v & 0xfff, bits;
    if (!exp && !mant) bits = sign << 31;
    else if (exp == 0x7f) bits = sign << 31 | 0xffu << 23 | mant << 11;
    else bits = sign << 31 | (exp + 64) << 23 | mant << 11;
    float f; memcpy(&f, &bits, 4); return f;
}
static V3 light_color(uint32_t v) { return v3((float)((v >> 20) & 0xff) / 255.f, (float)((v >> 10) & 0xff) / 255.f, (float)(v & 0xff) / 255.f); }
static float lut_lookup(int lut, int index, float delta) {
    uint32_t e = light_lut[lut][index & 255];
    /* the difference to the next entry: 11 bits of magnitude (12-22) and a sign of its own (23), as Azahar's LutEntry.
       Read as a 12-bit two's complement number (until 2026-11-23), a falling LUT's small steps became steps of almost
       the whole range, a sawtooth within every entry (found on Federation Force's striped mechs, recomp-force; Samus
       Returns' D0, Fresnel and distance attenuation LUTs fall too). */
    int diff = (int)((e >> 12) & 0x7ff); if ((e >> 23) & 1) diff = -diff;
    return (float)(e & 0xfff) / 4095.f + (float)diff / 2047.f * delta;
}
/* LUT samplers that each lighting configuration (config0 bits 4-7) provides; bit n = sampler n */
static int sampler_ok(int cfg, int smp) {
    static const uint8_t ok[16] = { 0x41, 0x48, 0x43, 0x0b, 0x73, 0x79, 0x4b, 0x4b, 0x7b };
    return (ok[cfg & 15] >> smp) & 1;
}
static const float lut_scales[8] = { 1, 2, 4, 8, 0, 0, 0.25f, 0.5f };

/* fills the fragment primary (diffuse) and secondary (specular) colors */
static void fragment_light(const float quat_in[4], const float view_in[3], const C4 tex[3], C4 *prim, C4 *sec) {
    uint32_t c0 = R(0x1C3), c1 = R(0x1C4), absr = R(0x1D0), inr = R(0x1D1), scr = R(0x1D2);
    int cfg = (int)((c0 >> 4) & 15), bump = (int)((c0 >> 28) & 3), bsel = (int)((c0 >> 22) & 3);
    V3 surf_n = v3(0, 0, 1), surf_t = v3(1, 0, 0);
    if (bump && bsel < 3) {
        V3 m = v3(tex[bsel].r * 2 - 1, tex[bsel].g * 2 - 1, tex[bsel].b * 2 - 1);
        if (bump == 1) { surf_n = m; if (!((c0 >> 30) & 1)) surf_n.z = sqrtf(fmaxf(1 - m.x * m.x - m.y * m.y, 0)); }
        else surf_t = m;
    }
    float ql = sqrtf(quat_in[0] * quat_in[0] + quat_in[1] * quat_in[1] + quat_in[2] * quat_in[2] + quat_in[3] * quat_in[3]);
    if (ql <= 0) ql = 1;
    V3 q = v3(quat_in[0] / ql, quat_in[1] / ql, quat_in[2] / ql); float qw = quat_in[3] / ql;
    V3 normal = vadd(surf_n, vscale(vcross(q, vadd(vcross(q, surf_n), vscale(surf_n, qw))), 2));
    V3 tangent = vadd(surf_t, vscale(vcross(q, vadd(vcross(q, surf_t), vscale(surf_t, qw))), 2));
    V3 view = v3(view_in[0], view_in[1], view_in[2]), nview = vnorm(view);
    V3 dsum = v3(0, 0, 0), ssum = v3(0, 0, 0);
    float dalpha = 1, salpha = 1;
    int nlights = (int)(R(0x1C2) & 7) + 1;
    for (int li = 0; li < nlights; li++) {
        int id = (int)((R(0x1D9) >> (4 * li)) & 7), b = 0x140 + 0x10 * id;
        uint32_t lcfg = R(b + 9);
        int directional = lcfg & 1, two_sided = (lcfg >> 1) & 1;
        V3 pos = v3(pica_f16(R(b + 4)), pica_f16(R(b + 4) >> 16), pica_f16(R(b + 5)));
        V3 lv = vnorm(directional ? pos : vadd(pos, view));
        V3 half = vadd(nview, lv);
        /* sampler n (D0 0, D1 1, FR 3, RB 4, RG 5, RR 6) is used when its config1 disable bit is clear and the
         * lighting configuration provides it; its input/abs/scale fields sit in nibble n of 0x1D0-0x1D2 */
        static const int dis_bit[7] = { 16, 17, 18, 19, 22, 21, 20 };
        int have[7];
        for (int smp = 0; smp < 7; smp++) have[smp] = smp != 2 && !((c1 >> dis_bit[smp]) & 1) && sampler_ok(cfg, smp);
        #define LUT_INPUT(nib, out_val, lut_id) do { \
            int input = (int)((inr >> (4 * (nib))) & 7), use_abs = !((absr >> (1 + 4 * (nib))) & 1); float r_; \
            switch (input) { \
            case 0: r_ = vdot(normal, vnorm(half)); break; \
            case 1: r_ = vdot(nview, vnorm(half)); break; \
            case 2: r_ = vdot(normal, nview); break; \
            case 3: r_ = vdot(lv, normal); break; \
            case 4: { int sx = (int)(R(b + 6) & 0x1fff), sy = (int)((R(b + 6) >> 16) & 0x1fff), sz = (int)(R(b + 7) & 0x1fff); \
                if (sx & 0x1000) sx -= 0x2000; if (sy & 0x1000) sy -= 0x2000; if (sz & 0x1000) sz -= 0x2000; \
                r_ = vdot(lv, v3((float)sx / 2047.f, (float)sy / 2047.f, (float)sz / 2047.f)); break; } \
            case 5: { V3 hp = vsub(half, vscale(normal, vdot(normal, half))); r_ = vdot(vnorm(hp), tangent); break; } \
            default: r_ = 0; \
            } \
            int idx_; float dl_; \
            if (use_abs) { r_ = two_sided ? fabsf(r_) : fmaxf(r_, 0); float fl = floorf(r_ * 256); fl = fl < 0 ? 0 : fl > 255 ? 255 : fl; idx_ = (int)fl; dl_ = r_ * 256 - fl; } \
            else { float fl = floorf(r_ * 128); fl = fl < -128 ? -128 : fl > 127 ? 127 : fl; idx_ = (int)fl & 0xff; dl_ = r_ * 128 - fl; } \
            out_val = lut_lookup(lut_id, idx_, dl_) * lut_scales[(scr >> (4 * (nib))) & 7]; \
        } while (0)
        float dist_att = 1, spot_att = 1;
        if (!((c1 >> (24 + id)) & 1)) {
            float d = sqrtf(vdot(vadd(view, pos), vadd(view, pos)));
            float sm = clampf(pica_f20(R(b + 0xB)) * d + pica_f20(R(b + 0xA)));
            float fl = floorf(sm * 256); if (fl > 255) fl = 255;
            dist_att = lut_lookup(16 + id, (int)fl, sm * 256 - fl);
        }
        if (!((c1 >> (8 + id)) & 1)) LUT_INPUT(2, spot_att, 8 + id);
        float d0 = 1, d1 = 1, fr = 1; V3 refl;
        if (have[0]) LUT_INPUT(0, d0, 0);
        if (have[6]) LUT_INPUT(6, refl.x, 6); else refl.x = 1;
        if (have[5]) LUT_INPUT(5, refl.y, 5); else refl.y = refl.x;
        if (have[4]) LUT_INPUT(4, refl.z, 4); else refl.z = refl.x;
        if (have[1]) LUT_INPUT(1, d1, 1);
        if (have[3]) { LUT_INPUT(3, fr, 3); if ((c0 >> 2) & 1) dalpha = fr; if ((c0 >> 3) & 1) salpha = fr; }
        #undef LUT_INPUT
        V3 spec0 = vscale(light_color(R(b + 0)), d0);
        V3 spec1 = light_color(R(b + 1)); spec1 = v3(spec1.x * refl.x * d1, spec1.y * refl.y * d1, spec1.z * refl.z * d1);
        float ndl = vdot(lv, normal); ndl = two_sided ? fabsf(ndl) : fmaxf(ndl, 0);
        float clamp_h = ((c0 >> 27) & 1) ? (ndl == 0 ? 0.f : 1.f) : 1.f;
        if ((lcfg >> 2) & 1 || (lcfg >> 3) & 1) {
            float g = vdot(half, half); g = g == 0 ? 0 : fminf(ndl / g, 1);
            if ((lcfg >> 2) & 1) spec0 = vscale(spec0, g);
            if ((lcfg >> 3) & 1) spec1 = vscale(spec1, g);
        }
        float att = dist_att * spot_att;
        dsum = vadd(dsum, vscale(vadd(vscale(light_color(R(b + 2)), ndl), light_color(R(b + 3))), att));
        ssum = vadd(ssum, vscale(vadd(spec0, spec1), clamp_h * att));
    }
    dsum = vadd(dsum, light_color(R(0x1C0)));
    *prim = (C4){ clampf(dsum.x), clampf(dsum.y), clampf(dsum.z), clampf(dalpha) };
    *sec = (C4){ clampf(ssum.x), clampf(ssum.y), clampf(ssum.z), clampf(salpha) };
}
static C4 tev_src(int src, C4 prim, C4 tex[3], C4 prev, C4 buf, C4 konst, const C4 *lp, const C4 *ls) {
    switch (src) {
    case 0: return prim;
    case 1: return *lp;                                              /* fragment primary (lighting diffuse) */
    case 2: return *ls;                                              /* fragment secondary (lighting specular) */
    case 3: return tex[0]; case 4: return tex[1]; case 5: return tex[2];
    case 0xD: return buf; case 0xE: return konst; case 0xF: return prev;
    default: return (C4){ 0, 0, 0, 0 };
    }
}
static float opa(int op, C4 c) {
    switch (op) { case 0: return c.a; case 1: return 1 - c.a; case 2: return c.r; case 3: return 1 - c.r; case 4: return c.g; case 5: return 1 - c.g; case 6: return c.b; default: return 1 - c.b; }
}
static C4 oprgb(int op, C4 c) {
    switch (op) {
    case 0: return c; case 1: return (C4){ 1 - c.r, 1 - c.g, 1 - c.b, c.a };
    case 2: return (C4){ c.a, c.a, c.a, c.a }; case 3: return (C4){ 1 - c.a, 1 - c.a, 1 - c.a, c.a };
    case 4: return (C4){ c.r, c.r, c.r, c.a }; case 5: return (C4){ 1 - c.r, 1 - c.r, 1 - c.r, c.a };
    case 8: return (C4){ c.g, c.g, c.g, c.a }; case 9: return (C4){ 1 - c.g, 1 - c.g, 1 - c.g, c.a };
    case 12: return (C4){ c.b, c.b, c.b, c.a }; case 13: return (C4){ 1 - c.b, 1 - c.b, 1 - c.b, c.a };
    default: return c;
    }
}
static float comb(int op, float a, float b, float c) {
    switch (op) {
    case 0: return a; case 1: return a * b; case 2: return a + b; case 3: return a + b - 0.5f;
    case 4: return a * c + b * (1 - c); case 5: return a - b; case 8: return a * b + c; case 9: return (a + b) * c;
    default: return a;
    }
}

static C4 run_tev(C4 prim, C4 tex[3], const C4 *lp, const C4 *ls) {
    /* the combiner buffer lags a stage (as Citra models the hardware): stage 0 reads 0, stage 1 the buffer color 0x0FD,
       stage n the buffer from before stage n-1's update. Stage 0's Previous (source 15) is that stage's third source
       instead, and the previous output before stage 0 is 0 (Azahar's generator, glsl_fs_shader_gen.cpp force_source3,
       from the hardware's behavior; here it had been the primary color). Same in shaders/pica.frag. */
    C4 prev = { 0, 0, 0, 0 }, buf = { 0, 0, 0, 0 }, next_buf = unpack(R(0x0FD));
    uint32_t bufcfg = R(0x0E0);
    for (int i = 0; i < 6; i++) {
        int b = tev_base[i];
        uint32_t srcs = R(b), ops = R(b + 1), cmb = R(b + 2), scl = R(b + 4);
        C4 konst = unpack(R(b + 3));
        C4 in[3]; float ia[3];
        for (int k = 0; k < 3; k++) {
            int sc = (int)(srcs >> (4 * k)) & 15, sa = (int)(srcs >> (16 + 4 * k)) & 15;
            if (i == 0 && sc == 15) sc = (int)(srcs >> 8) & 15;
            if (i == 0 && sa == 15) sa = (int)(srcs >> 24) & 15;
            in[k] = oprgb((int)(ops >> (4 * k)) & 15, tev_src(sc, prim, tex, prev, buf, konst, lp, ls));
            ia[k] = opa((int)(ops >> (12 + 4 * k)) & 7, tev_src(sa, prim, tex, prev, buf, konst, lp, ls));
        }
        int crgb = (int)(cmb & 15), ca = (int)((cmb >> 16) & 15);
        C4 o;
        if (crgb == 6 || crgb == 7) {
            float d = 4 * ((in[0].r - .5f) * (in[1].r - .5f) + (in[0].g - .5f) * (in[1].g - .5f) + (in[0].b - .5f) * (in[1].b - .5f));
            o.r = o.g = o.b = d;
        } else {
            o.r = comb(crgb, in[0].r, in[1].r, in[2].r); o.g = comb(crgb, in[0].g, in[1].g, in[2].g); o.b = comb(crgb, in[0].b, in[1].b, in[2].b);
        }
        o.a = crgb == 7 ? o.r : comb(ca, ia[0], ia[1], ia[2]);
        float sr = (float)(1 << (scl & 3)), sa = (float)(1 << ((scl >> 16) & 3));
        o.r = clampf(o.r * sr); o.g = clampf(o.g * sr); o.b = clampf(o.b * sr); o.a = clampf(o.a * sa);
        buf = next_buf;
        if (i < 4) {
            if ((bufcfg >> (8 + i)) & 1) { next_buf.r = o.r; next_buf.g = o.g; next_buf.b = o.b; }
            if ((bufcfg >> (12 + i)) & 1) next_buf.a = o.a;
        }
        prev = o;
    }
    return prev;
}

static int cmp_func(int f, float a, float b) {
    switch (f) { case 0: return 0; case 1: return 1; case 2: return a == b; case 3: return a != b; case 4: return a < b; case 5: return a <= b; case 6: return a > b; default: return a >= b; }
}
static float blend_factor(int f, C4 s, C4 d, C4 k, int ch) {
    float sc = ch == 0 ? s.r : ch == 1 ? s.g : ch == 2 ? s.b : s.a, dc = ch == 0 ? d.r : ch == 1 ? d.g : ch == 2 ? d.b : d.a, kc = ch == 0 ? k.r : ch == 1 ? k.g : ch == 2 ? k.b : k.a;
    switch (f) {
    case 0: return 0; case 1: return 1; case 2: return sc; case 3: return 1 - sc; case 4: return dc; case 5: return 1 - dc;
    case 6: return s.a; case 7: return 1 - s.a; case 8: return d.a; case 9: return 1 - d.a;
    case 10: return kc; case 11: return 1 - kc; case 12: return k.a; case 13: return 1 - k.a;
    case 14: return ch == 3 ? 1 : fminf(s.a, 1 - d.a);
    default: return 1;
    }
}
static float blend_eq(int eq, float s, float d, float sf, float df) {
    switch (eq) { case 1: return s * sf - d * df; case 2: return d * df - s * sf; case 3: return fminf(s, d); case 4: return fmaxf(s, d); default: return s * sf + d * df; }
}

/* framebuffer access (8x8 Morton tiles, y = 0 at the bottom) */
static uint32_t fb_w, fb_h, cbuf, dbuf; static int cfmt, dfmt;
static uint32_t fb_off(uint32_t x, uint32_t y, uint32_t bpp) {
    y = fb_h - 1 - y;
    return (mx[x & 7] + my[y & 7] + (x & ~7u) * 8 + (y & ~7u) * fb_w) * bpp;
}
static C4 read_color(uint32_t x, uint32_t y) {
    static const int bpp[5] = { 4, 3, 2, 2, 2 };
    uint32_t p = cbuf + fb_off(x, y, (uint32_t)bpp[cfmt]), v;
    switch (cfmt) {
    case 0: return (C4){ rd8(p + 3) / 255.f, rd8(p + 2) / 255.f, rd8(p + 1) / 255.f, rd8(p) / 255.f };
    case 2: v = rd16(p); return (C4){ (v >> 11) / 31.f, (v >> 6 & 31) / 31.f, (v >> 1 & 31) / 31.f, (float)(v & 1) };
    case 3: v = rd16(p); return (C4){ (v >> 11) / 31.f, (v >> 5 & 63) / 63.f, (v & 31) / 31.f, 1 };
    case 4: v = rd16(p); return (C4){ (v >> 12) / 15.f, (v >> 8 & 15) / 15.f, (v >> 4 & 15) / 15.f, (v & 15) / 15.f };
    default: return (C4){ 0, 0, 0, 1 };
    }
}
static void write_color(uint32_t x, uint32_t y, C4 c, uint32_t mask) {
    static const int bpp[5] = { 4, 3, 2, 2, 2 };
    if (mask != 15) { C4 o = read_color(x, y); if (!(mask & 1)) c.r = o.r; if (!(mask & 2)) c.g = o.g; if (!(mask & 4)) c.b = o.b; if (!(mask & 8)) c.a = o.a; }
    uint32_t p = cbuf + fb_off(x, y, (uint32_t)bpp[cfmt]);
    uint32_t r = (uint32_t)(c.r * 255 + .5f), g = (uint32_t)(c.g * 255 + .5f), b = (uint32_t)(c.b * 255 + .5f), a = (uint32_t)(c.a * 255 + .5f);
    switch (cfmt) {
    case 0: wr8(p, a); wr8(p + 1, b); wr8(p + 2, g); wr8(p + 3, r); break;
    case 2: wr16(p, (r >> 3) << 11 | (g >> 3) << 6 | (b >> 3) << 1 | (a >= 128)); break;
    case 3: wr16(p, (r >> 3) << 11 | (g >> 2) << 5 | (b >> 3)); break;
    case 4: wr16(p, (r >> 4) << 12 | (g >> 4) << 8 | (b >> 4) << 4 | (a >> 4)); break;
    }
}
static float read_depth(uint32_t x, uint32_t y) {
    if (dfmt == 0) return rd16(dbuf + fb_off(x, y, 2)) / 65535.f;
    uint32_t p = dbuf + fb_off(x, y, dfmt == 3 ? 4 : 3);
    return (float)(rd8(p) | rd8(p + 1) << 8 | rd8(p + 2) << 16) / 16777215.f;
}
static void write_depth(uint32_t x, uint32_t y, float z) {
    if (dfmt == 0) { wr16(dbuf + fb_off(x, y, 2), (uint32_t)(z * 65535 + .5f)); return; }
    uint32_t p = dbuf + fb_off(x, y, dfmt == 3 ? 4 : 3), v = (uint32_t)(z * 16777215 + .5f);
    wr8(p, v); wr8(p + 1, v >> 8); wr8(p + 2, v >> 16);
}
/* D24S8: the stencil byte is the top byte of each 32-bit depth word */
static uint8_t read_stencil(uint32_t x, uint32_t y) { return rd8(dbuf + fb_off(x, y, 4) + 3); }
static void stencil_op(uint32_t x, uint32_t y, int op, uint8_t old, uint8_t ref, uint8_t wmask) {
    int v = old;
    switch (op) {   /* same numbering as Vulkan's VkStencilOp */
    case 1: v = 0; break; case 2: v = ref; break; case 3: v = old < 255 ? old + 1 : 255; break; case 4: v = old > 0 ? old - 1 : 0; break;
    case 5: v = ~old & 255; break; case 6: v = (old + 1) & 255; break; case 7: v = (old - 1) & 255; break;
    }
    if (wmask) wr8(dbuf + fb_off(x, y, 4) + 3, (uint8_t)((v & wmask) | (old & ~wmask)));
}
/* fog (0x0E0 mode 5): factor from the fog LUT at depth * 128 (bit 16: 1 - depth), color = factor * color + (1 - factor) * 0x0E1 */
static float fog_factor(float depth) {
    float idx = (R(0x0E0) >> 16 & 1) ? (1 - depth) * 128 : depth * 128, i = floorf(idx);
    if (i < 0) i = 0; if (i > 127) i = 127;
    uint32_t e = fog_lut[(int)i]; int diff = (int)(e & 0x1fff); if (diff & 0x1000) diff -= 0x2000;
    return clampf((float)(e >> 13 & 0x7ff) / 2047.f + (float)diff / 2047.f * (idx - i));
}

/* ---------------- triangles ---------------- */
#define NA 18
typedef struct { float x, y, z, iw; float a[NA]; } SV;   /* screen vertex; a = col rgba, uv0, uv1, uv2, tw, quat, view (all /w) */

static int cull_mode;
unsigned long long g_sw_clip_plane[7];
unsigned long long g_sw_tri_in, g_sw_tri_drawn, g_sw_px_cov, g_sw_px_zfail, g_sw_px_afail, g_sw_px_written;
static void raster(const SV *v0, const SV *v1, const SV *v2, int band, int nbands) {
    float area = (v1->x - v0->x) * (v2->y - v0->y) - (v2->x - v0->x) * (v1->y - v0->y);
    if (area == 0) return;
    if (cull_mode == 1 && area > 0) return;      /* same sense as the Vulkan renderer (checked on the Mii heads) */
    if (cull_mode == 2 && area < 0) return;
    int minx = (int)floorf(fminf(v0->x, fminf(v1->x, v2->x))), maxx = (int)ceilf(fmaxf(v0->x, fmaxf(v1->x, v2->x)));
    int miny = (int)floorf(fminf(v0->y, fminf(v1->y, v2->y))), maxy = (int)ceilf(fmaxf(v0->y, fmaxf(v1->y, v2->y)));
    int sx0 = 0, sy0 = 0, sx1 = (int)fb_w - 1, sy1 = (int)fb_h - 1;
    if (R(0x065) & 3) {
        int ax = (int)(R(0x066) & 0x3ff), ay = (int)(R(0x066) >> 16 & 0x3ff), bx = (int)(R(0x067) & 0x3ff), by = (int)(R(0x067) >> 16 & 0x3ff);
        if (ax > sx0) sx0 = ax; if (ay > sy0) sy0 = ay; if (bx < sx1) sx1 = bx; if (by < sy1) sy1 = by;
    }
    if (minx < sx0) minx = sx0; if (miny < sy0) miny = sy0; if (maxx > sx1) maxx = sx1; if (maxy > sy1) maxy = sy1;
    uint32_t tex_en = R(0x080), om = R(0x107), at = R(0x104), bl = R(0x101);
    int lclear, depth_test = om & 1, depth_func = (int)(om >> 4 & 7), depth_write = (om >> 12) & 1, cmask = (int)pica_logic_cmask(om >> 8 & 15, &lclear);
    int depth_on = R(0x114) & 3 || R(0x115) & 3, color_on = (R(0x113) & 15) != 0;
    int blend = (R(0x100) >> 8) & 1;
    /* stencil (0x105/0x106) only with a D24S8 buffer; the test then runs after the alpha test, like the hardware's order */
    int st_on = depth_on && (R(0x105) & 1) && dfmt == 3, fog_on = (R(0x0E0) & 7) == 5, wbuf = !(R(0x06D) & 1);   /* 0x06D bit 0: 1 = Z-buffer, 0 = W-buffer */
    uint32_t sf = R(0x105), so = R(0x106); uint8_t st_ref = (uint8_t)(sf >> 16), st_im = (uint8_t)(sf >> 24), st_wm = (R(0x115) & 3) ? (uint8_t)(sf >> 8) : 0;
    C4 fogc = { (R(0x0E1) & 255) / 255.f, (R(0x0E1) >> 8 & 255) / 255.f, (R(0x0E1) >> 16 & 255) / 255.f, 0 };
    int lit = (R(0x08F) & 1) && !(R(0x1C6) & 1);   /* 0x08F bit0 = enable, 0x1C6 bit0 = disable (seen in the game's lists) */
    C4 kblend = unpack(R(0x103));
    float inv_area = 1.0f / area;
    unsigned long long n_cov = 0, n_zfail = 0, n_afail = 0, n_written = 0;
    for (int y = miny; y <= maxy; y++) {
        if (((y >> 3) % nbands) != band) { y |= 7; continue; }   /* this worker owns every nbands-th 8-row band */
        for (int x = minx; x <= maxx; x++) {
        float px = (float)x + .5f, py = (float)y + .5f;
        float w0 = ((v1->x - px) * (v2->y - py) - (v2->x - px) * (v1->y - py)) * inv_area;
        float w1 = ((v2->x - px) * (v0->y - py) - (v0->x - px) * (v2->y - py)) * inv_area;
        float w2 = 1 - w0 - w1;
        if (w0 < 0 || w1 < 0 || w2 < 0) continue;
        n_cov++;
        float z = w0 * v0->z + w1 * v1->z + w2 * v2->z;
        float iw = w0 * v0->iw + w1 * v1->iw + w2 * v2->iw, rw = 1.0f / iw;
        if (wbuf) z *= rw;                 /* W-buffer: depth = (z/w * scale + offset) * w */
        z = clampf(z);                     /* also the fog's depth */
        if (!st_on && depth_on && depth_test && !cmp_func(depth_func, z, read_depth((uint32_t)x, (uint32_t)y))) { n_zfail++; continue; }
        float a[NA];
        for (int k = 0; k < (lit ? NA : 11); k++) a[k] = (w0 * v0->a[k] + w1 * v1->a[k] + w2 * v2->a[k]) * rw;
        C4 prim = { clampf(a[0]), clampf(a[1]), clampf(a[2]), clampf(a[3]) };
        C4 tex[3] = { { 0, 0, 0, 1 }, { 0, 0, 0, 1 }, { 0, 0, 0, 1 } };
        if (tex_en & 1) tex[0] = sample(0, a[4], a[5]);
        if (tex_en & 2) tex[1] = sample(1, a[6], a[7]);
        if (tex_en & 4) tex[2] = (tex_en >> 13) & 1 ? sample(2, a[6], a[7]) : sample(2, a[8], a[9]);
        C4 lp = { 0, 0, 0, 0 }, ls = { 0, 0, 0, 0 };
        if (lit) fragment_light(a + 11, a + 15, tex, &lp, &ls);
        C4 c = run_tev(prim, tex, &lp, &ls);
        /* the alpha test on the 8-bit alpha (as Azahar: rounded, then compared as integers; floats missed EQUAL) */
        if (at & 1) { if (!cmp_func((int)(at >> 4 & 7), (float)(int)(c.a * 255.f + .5f), (float)((at >> 8) & 0xff))) { n_afail++; continue; } }
        if (fog_on) { float f = fog_factor(z); c.r = f * c.r + (1 - f) * fogc.r; c.g = f * c.g + (1 - f) * fogc.g; c.b = f * c.b + (1 - f) * fogc.b; }
        if (st_on) {
            uint8_t old = read_stencil((uint32_t)x, (uint32_t)y);
            if (!cmp_func((int)(sf >> 4 & 7), (float)(st_ref & st_im), (float)(old & st_im))) { stencil_op((uint32_t)x, (uint32_t)y, (int)(so & 7), old, st_ref, st_wm); continue; }
            if (depth_test && !cmp_func(depth_func, z, read_depth((uint32_t)x, (uint32_t)y))) { stencil_op((uint32_t)x, (uint32_t)y, (int)(so >> 4 & 7), old, st_ref, st_wm); n_zfail++; continue; }
            stencil_op((uint32_t)x, (uint32_t)y, (int)(so >> 8 & 7), old, st_ref, st_wm);
        }
        if (color_on) {
            if (blend) {
                C4 d = read_color((uint32_t)x, (uint32_t)y);
                int eqr = (int)(bl & 7), eqa = (int)(bl >> 8 & 7), sr = (int)(bl >> 16 & 15), dr = (int)(bl >> 20 & 15), sa = (int)(bl >> 24 & 15), da = (int)(bl >> 28 & 15);
                C4 o;
                o.r = clampf(blend_eq(eqr, c.r, d.r, blend_factor(sr, c, d, kblend, 0), blend_factor(dr, c, d, kblend, 0)));
                o.g = clampf(blend_eq(eqr, c.g, d.g, blend_factor(sr, c, d, kblend, 1), blend_factor(dr, c, d, kblend, 1)));
                o.b = clampf(blend_eq(eqr, c.b, d.b, blend_factor(sr, c, d, kblend, 2), blend_factor(dr, c, d, kblend, 2)));
                o.a = clampf(blend_eq(eqa, c.a, d.a, blend_factor(sa, c, d, kblend, 3), blend_factor(da, c, d, kblend, 3)));
                c = o;
            }
            if (lclear) c = (C4){ 0, 0, 0, 0 };   /* the logic op Clear (pica_logic_cmask) */
            write_color((uint32_t)x, (uint32_t)y, c, (uint32_t)cmask); n_written++;
        }
        if (depth_on && depth_write) write_depth((uint32_t)x, (uint32_t)y, z);
        }
    }
    __atomic_fetch_add(&g_sw_px_cov, n_cov, __ATOMIC_RELAXED); __atomic_fetch_add(&g_sw_px_zfail, n_zfail, __ATOMIC_RELAXED);
    __atomic_fetch_add(&g_sw_px_afail, n_afail, __ATOMIC_RELAXED); __atomic_fetch_add(&g_sw_px_written, n_written, __ATOMIC_RELAXED);
}

/* clip a polygon against the PICA clip volume, then fan-triangulate */
static float plane_d(const Vtx *v, int p) {
    switch (p) {
    case 0: return v->pos.w - v->pos.x; case 1: return v->pos.w + v->pos.x; case 2: return v->pos.w - v->pos.y; case 3: return v->pos.w + v->pos.y;
    case 4: return -v->pos.z; case 5: return v->pos.z + v->pos.w; default: return v->pos.w - 1e-5f;
    }
}
static Vtx lerpv(const Vtx *a, const Vtx *b, float t) {
    Vtx o; const float *pa = (const float *)a, *pb = (const float *)b; float *po = (float *)&o;
    for (size_t i = 0; i < sizeof(Vtx) / sizeof(float); i++) po[i] = pa[i] + (pb[i] - pa[i]) * t;
    return o;
}
static SV to_screen(const Vtx *v) {
    float vw = f24(R(0x041)), vh = f24(R(0x043)), ds = f24(R(0x04D)), dofs = f24(R(0x04E));
    int vx = (int)(R(0x068) & 0x3ff), vy = (int)(R(0x068) >> 16 & 0x3ff);
    if (vx & 0x200) vx -= 0x400; if (vy & 0x200) vy -= 0x400;
    SV s; float iw = 1.0f / v->pos.w;
    s.x = (v->pos.x * iw + 1) * vw + (float)vx;
    s.y = (v->pos.y * iw + 1) * vh + (float)vy;
    s.z = v->pos.z * iw * ds + dofs;
    s.iw = iw;
    float at[NA] = { v->col.x, v->col.y, v->col.z, v->col.w, v->uv[0][0], v->uv[0][1], v->uv[1][0], v->uv[1][1], v->uv[2][0], v->uv[2][1], v->tw,
                     v->quat.x, v->quat.y, v->quat.z, v->quat.w, v->view[0], v->view[1], v->view[2] };
    for (int k = 0; k < NA; k++) s.a[k] = at[k] * iw;
    return s;
}
/* screen-space triangles of the current draw, rasterized afterwards by the worker pool */
static SV *tris; static size_t ntris, cap_tris;
static void emit_tri(const SV *a, const SV *b, const SV *c) {
    if (ntris == cap_tris) { cap_tris = cap_tris ? cap_tris * 2 : 4096; tris = realloc(tris, cap_tris * 3 * sizeof *tris); }
    tris[3 * ntris] = *a; tris[3 * ntris + 1] = *b; tris[3 * ntris + 2] = *c; ntris++;
}

static void triangle(const Vtx *a, const Vtx *b, const Vtx *c) {
    static int ns; if (ns < 6 && getenv("PWR_SW_SAMPLE")) { ns++; fprintf(stderr, "sw: pos (%g %g %g %g) (%g %g %g %g)\n", a->pos.x, a->pos.y, a->pos.z, a->pos.w, b->pos.x, b->pos.y, b->pos.z, b->pos.w); }
    Vtx poly[2][12]; int n = 3, cur = 0;
    poly[0][0] = *a; poly[0][1] = *b; poly[0][2] = *c;
    for (int p = 0; p < 7 && n; p++) {
        int m = 0; Vtx *in = poly[cur], *out = poly[cur ^ 1];
        for (int i = 0; i < n && m < 11; i++) {
            const Vtx *s = &in[i], *e = &in[(i + 1) % n];
            float ds = plane_d(s, p), de = plane_d(e, p);
            if (ds >= 0) out[m++] = *s;
            if ((ds >= 0) != (de >= 0)) out[m++] = lerpv(s, e, ds / (ds - de));
        }
        n = m; cur ^= 1;
        if (!n) {
            g_sw_clip_plane[p]++;
            static int nr; if (nr < 8 && getenv("PWR_SW_SAMPLE")) { nr++; fprintf(stderr, "sw: rejected p%d (%g %g %g %g) (%g %g %g %g)\n", p, a->pos.x, a->pos.y, a->pos.z, a->pos.w, b->pos.x, b->pos.y, b->pos.z, b->pos.w); }
            break;
        }
    }
    g_sw_tri_in++;
    if (n < 3) return;
    g_sw_tri_drawn++;
    SV sv[12]; for (int i = 0; i < n; i++) sv[i] = to_screen(&poly[cur][i]);
    for (int i = 1; i + 1 < n; i++) emit_tri(&sv[0], &sv[i], &sv[i + 1]);
}

/* ---------------- worker pool ----------------
 * pica_sw_draw splits a draw's vertex shading and rasterization over workers. Rasterization is split by 8-row
 * bands, so every pixel is written by one worker in triangle order (depth test and blending stay ordered).
 * PWR_GPU_THREADS sets the worker count (default 4, counting the GX thread; no more than the processor has). */
typedef void (*JobFn)(int id, int n);
int k_cpu_threads(void);
static int pool_n;
static JobFn pool_job;
static unsigned pool_gen, pool_left;
static pthread_mutex_t PM = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t pool_start = PTHREAD_COND_INITIALIZER, pool_done = PTHREAD_COND_INITIALIZER;

static void *pool_worker(void *arg) {
    int id = (int)(intptr_t)arg; unsigned seen = 0;
    k_game_thread();   /* (the GX thread waits for its jobs: pool_run) */
    for (;;) {
        pthread_mutex_lock(&PM);
        while (pool_gen == seen) pthread_cond_wait(&pool_start, &PM);
        seen = pool_gen; JobFn job = pool_job;
        pthread_mutex_unlock(&PM);
        job(id, pool_n);
        pthread_mutex_lock(&PM);
        if (--pool_left == 0) pthread_cond_signal(&pool_done);
        pthread_mutex_unlock(&PM);
    }
    return NULL;
}
static void pool_run(JobFn job) {
    if (!pool_n) {
        const char *e = getenv("PWR_GPU_THREADS"); pool_n = e ? atoi(e) : k_cpu_threads() < 4 ? k_cpu_threads() : 4;
        if (pool_n < 1) pool_n = 1; if (pool_n > 32) pool_n = 32;
        for (int i = 1; i < pool_n; i++) { pthread_t t; pthread_create(&t, NULL, pool_worker, (void *)(intptr_t)i); pthread_detach(t); }
    }
    if (pool_n == 1) { job(0, 1); return; }
    pthread_mutex_lock(&PM);
    pool_job = job; pool_left = (unsigned)pool_n - 1; pool_gen++;
    pthread_cond_broadcast(&pool_start);
    pthread_mutex_unlock(&PM);
    job(0, pool_n);
    pthread_mutex_lock(&PM);
    while (pool_left) pthread_cond_wait(&pool_done, &PM);
    pthread_mutex_unlock(&PM);
}

/* ---------------- draw ---------------- */
/* vertex cache: slot = index (indexed draws) or position in the draw (arrays); each slot is shaded once per draw */
static Vtx vcache[65536];
static uint32_t vlist_index[65536], vlist_slot[65536], nvlist;   /* what to shade this draw */
static uint32_t vstamp[65536], draw_stamp;

static void job_shade(int id, int n) {
#ifdef __aarch64__
    if (vbd.on) {   /* a run of the vertices each, in batches */
        static int check = -1; if (check < 0) check = getenv("PWR_VS_CHECK") != NULL;
        const uint32_t per = (nvlist / (uint32_t)n + VB - 1) / VB * VB, lo = (uint32_t)id * per, hi = id == n - 1 || lo + per > nvlist ? nvlist : lo + per;
        for (uint32_t i = lo; i < hi; i += VB) {
            const uint32_t k = hi - i < VB ? hi - i : VB;
            if (vbd.jit) shade_jit(vlist_index + i, vlist_slot + i, k, vcache); else shade_batch(vlist_index + i, vlist_slot + i, k, vcache);
            if (check) vb_check(vlist_index + i, vlist_slot + i, k, vcache);
        }
        return;
    }
#endif
    for (uint32_t i = (uint32_t)id; i < nvlist; i += (uint32_t)n) vcache[vlist_slot[i]] = shade_vertex(vlist_index[i]);
}

/* The game's 2D on the top screen in a view wider (or taller) than the 3DS's: its HUD (the coins at the upper left, the
   time at the upper right), the title's logo, its message windows. Laid out for the top screen's 400 x 240, which the view
   stretches to its aspect (at 32:9, 2.1 times as wide), so each of its draws keeps its shape (the world's squeeze,
   albw_ui_scale) and goes where its place on the 3DS says: one in the left third of the screen to the view's left edge, one
   in the right third to its right edge, one in the middle stays in the middle (the same up and down in a view taller than
   16:9). Draws across the whole width (fades, backdrops) fill the view as before, and so do draws in perspective (w not 1:
   the sky, effects), those with depth test (the world) and those sampling a render target in VRAM (the post-processing).
   2D draws are few and small: shaded on the CPU, for their corners. With "HUD within 16:9" the edges are the middle 16:9's. */
/* The aspect a world draw's perspective projection was made for: its rows as Super Mario 3D Land's shaders keep them,
   turned for the top screen ((0, cot, 0, 0), (-cot / aspect, 0, 0, 0), then (0, 0, -1, 0) two rows on), found where they
   were last (c86 in the course's shaders); 0 when the draw has none. albw/camera_fov.cpp widens the world's camera to the
   view: such a draw is squeezed only by what its projection lacks. */
/* A shake of the camera shifts its projection a little (the rows' z: (0, cot, s, 0); Super Mario 3D Land's ground pound
   landing, 12 frames): such a projection was not found, so the world went unscaled for its shake, as wide as the widened
   camera (the camera seemed to jump far back: 2026-12-06, the user's clip). */
static float world_lens_x, world_lens_y;   /* the projection last found: its shift (down the screen, across) */
static float world_p11;   /* the projection pica_world_aspect last found: its scale up the screen (P11) */
float pica_world_p11(void) { return world_p11; }
float pica_world_aspect(void) {
    static int last = 86;
    for (int pass = 0; pass < 2; pass++)
        for (int k = pass ? 0 : last; k + 3 < 96; k++) {
            const V4 *a = &pica_vs_cf[k], *b = &pica_vs_cf[k + 1], *d = &pica_vs_cf[k + 3];
            if (a->x == 0.f && a->y > 0.f && fabsf(a->z) < .25f && a->w == 0.f && b->x < 0.f && b->y == 0.f && fabsf(b->z) < .25f && b->w == 0.f &&
                d->x == 0.f && d->y == 0.f && d->z == -1.f && d->w == 0.f) { last = k; world_lens_x = a->z; world_lens_y = b->z; world_p11 = a->y; return a->y / -b->x; }
            if (!pass) break;
        }
    return 0.f;
}
/* The shake is a fraction of the game's own frame: scaled back by G with the rest (msx, msy: their last values), it was G
   times as strong down the screen and G^2 across; the offsets (times w, w = -z) keep it at the game's own. */
/* A world draw's scale (times albw_world_scale's squeeze) back to the game's framing, by the aspect its projection was made
   for (au, pica_world_aspect: the view's, as albw/camera_fov.cpp set the camera up for it): wider than the 3DS's with the
   field of view G times wider (G = au over 5:3), G up the screen and G^2 across, its shake kept (*lens = G); with the
   aspect alone ("Draw only the 3DS's view"), G across; taller (4:3 mode, Fill 16:10), the field of view V up the screen
   (the narrowest full-height view over au) and the width the narrowest view's: drawn as it is, the squeeze undone. */
void pica_world_gain(float au, float *gx, float *gy, float *lens) {
    extern int albw_wide_culling(void);
    *gx = *gy = 1.f; *lens = 0.f;
    const float native = 400.f / 240.f;
    if (au > native + .01f && au < 8.f) {
        const float g = au / native;
        *gy = g;   /* (A Link Between Worlds' camera is widened across alone, its aspect: albw/screen.cpp; Super Mario 3D Land's
                      field of view was G wider too, G up the screen and G^2 across) */
        (void)albw_wide_culling;
    } else if (au > 1.f && au < native - .01f) {
        extern float albw_view_floor(void);
        const float floor_aspect = albw_view_floor();
        *gx = floor_aspect / au;
        *gy = floor_aspect / native;
    }
}
void pica_world_lens(float g, float msx, float msy, float *mox, float *moy) {
    if (!(g > 1.f)) return;
    *mox += msx * (1.f - 1.f / g) * world_lens_x;
    *moy += msy * (1.f - 1.f / (g * g)) * world_lens_y;
}
int pica_top_ui(void) {
    extern int pica_overlay_replaying(void);
    if (!albw_single() || f24(R(0x041)) != 120.f || f24(R(0x043)) != 200.f || (R(0x107) & 1) || pica_overlay_replaying()) return 0;
    const uint32_t tex = R(0x085) << 3;
    return !((R(0x080) & 1) && tex >= 0x18000000u && tex < 0x18600000u);   /* not a copy of a render target (VRAM) */
}
/* The interface's groups: a course's title card ("WORLD 1-1") is drawn a glyph sheet at a time, its letters in three or
   four draws, and each went to an edge by its own place ("W ORLD   1-1" at 16:9, 2026-12-05). Draws on one line (their
   heights overlapping by half the smaller, the gap across within 2.5% of the screen) make a group, kept from one frame
   to the next (the frame ends at the touch screen's transfer: pica.c g_pica_ui_frame), and a draw goes left, right or
   stays by the middle of the group it lay in last frame (up and down still by its own); one new this frame, by its own.
   The HUD's corners stay apart (the coins and the time, the world map's course name, medals and lives), and so do the
   title's logo and its copyright line beside it; a line of text in the middle stays together. */
unsigned g_pica_ui_frame;
/* The top screen's dim drawn in the frame being drawn (pica_top_ui_scale): the game's frame's [0], frame interpolation's
   picture's [1] (made between the game's draws); pica.c clears each as its frame is sent out. Paused over the Items or
   Gear screen, the pause's window, drawn after it in the screen's middle, was placed as the description panel is, at
   its side and smaller (2026-12-10, the user's zelda8.png; in play, zelda9.png, it is large in the middle): after the
   dim, the middle is play's. */
static int top_dim_seen[2];
/* The HUD's pieces at the left (the hearts, the energy gauge), remembered by their texture, their height across the screen
   and which of those they are in their picture: where each stands at rest (its middle, clip x). Two things happen to them
   as a dialog opens: the game slides its HUD down off the screen (10 frames), and the dialog's window comes up where the
   3DS has them, the lower left. Told by their group alone (below) they became the window's while they touched it, and
   jumped from their place at the view's top to the 3DS's and back for those frames (2026-12-12, the user's state at the
   cucco girl's). Remembered, they stay the HUD's, and their slide goes up past the view's top where they are placed there. */
#define HUD_KEPT 48
static struct { uint32_t key; int nth, still, known; unsigned seen; float y, x, rest, hx, hy; } hud_kept[HUD_KEPT];   /* (hx, hy: half its box) */
static int hud_nth_n[2]; static struct { uint32_t key; float y; int n; } hud_nth[2][HUD_KEPT];
/* ...the energy gauge's slide is its frame's, the first of its pieces drawn and never the bar's height (0.72 to 0.80 of the
   screen, its inside 0.63 to 0.70): the bar in it, and the green that shows what an item took, change their height with the
   energy, and so their middles. Taken for a slide, that drew them off their place, the green below the frame, until the
   energy had stood still for 20 frames (2026-12-23, #47). Each picture's: whether its frame was drawn, and its slide. */
#define HUD_GAUGE_FRAME .6f
/* ...and the red glow that blinks round the gauge once it is empty (16 x 64 A4, 1.01 to 1.06 of the screen tall; the longer
   gauge has one of its own): it goes with the gauge and places nothing. Too tall for the HUD's (not_hud), it was drawn alone
   at the 3DS's place, the lower left. */
#define HUD_GAUGE_GLOW 0x278ef957u
#define HUD_GAUGE_GLOW_LONG 0x7147ee95u
static struct { int drawn; float slide; } hud_gauge[2];
/* The sign with the floor's name as Link comes to another floor of a dungeon ("5F", 2.5 seconds, growing and shrinking about
   its middle): its rim (64 x 32 A4), drawn first, in each picture; the rest of it is within the rim's box. Its plate's top
   and left edge at its full size, the game's clip units. It is at the 3DS's upper left, where the game has nothing of its HUD:
   still for 3 frames it was taken for the hearts, and they went down to the middle of the view, under it, until it was gone
   (2026-12-23). */
#define HUD_SIGN 0xb1eff8e6u
#define HUD_SIGN_TOP .883f
#define HUD_SIGN_LEFT .965f
static struct { int drawn; float x0, x1, y0, y1; } hud_sign[2];
void pica_top_dim_reset(int picture) { top_dim_seen[picture ? 1 : 0] = 0; hud_nth_n[picture ? 1 : 0] = 0; hud_gauge[picture ? 1 : 0].drawn = hud_sign[picture ? 1 : 0].drawn = 0; }
/* the entry of the piece drawn now (its texture's key, its middle), -1 none; counts it in its picture: once a draw */
static int hud_kept_nth;
static int hud_kept_find(uint32_t key, float y, int picture) {
    int n = 0, i;
    for (i = 0; i < hud_nth_n[picture]; i++) if (hud_nth[picture][i].key == key && fabsf(hud_nth[picture][i].y - y) < .012f) break;
    if (i < hud_nth_n[picture]) n = ++hud_nth[picture][i].n;
    else if (i < HUD_KEPT) { hud_nth[picture][i].key = key; hud_nth[picture][i].y = y; hud_nth[picture][i].n = 0; hud_nth_n[picture]++; }
    hud_kept_nth = n;
    for (i = 0; i < HUD_KEPT; i++) if (hud_kept[i].key == key && hud_kept[i].nth == n && fabsf(hud_kept[i].y - y) < .012f) return i;
    return -1;
}
/* whether a piece new at the left may be the HUD's while the HUD is there: one of its textures, or within what the hearts or
   the gauge (the column at the left edge) cover at rest (a heart lost, a quarter's). Else it is something else's: a dialog's
   window comes up there, its pieces told from the HUD's by their group from their second frame on only. */
static int hud_kept_like(uint32_t key, float x0, float x1, float y0, float y1) {
    const int column = (y0 + y1) * .5f >= .8f;
    float b[4] = { 1e9f, -1e9f, 1e9f, -1e9f };
    for (int i = 0; i < HUD_KEPT; i++) {
        if (!hud_kept[i].known || g_pica_ui_frame - hud_kept[i].seen > 30) continue;
        if (hud_kept[i].key == key) return 1;
        if ((hud_kept[i].y >= .8f) != column) continue;
        b[0] = fminf(b[0], hud_kept[i].rest - hud_kept[i].hx); b[1] = fmaxf(b[1], hud_kept[i].rest + hud_kept[i].hx);
        b[2] = fminf(b[2], hud_kept[i].y - hud_kept[i].hy); b[3] = fmaxf(b[3], hud_kept[i].y + hud_kept[i].hy);
    }
    return b[0] > b[1] || (x0 >= b[0] - .03f && x1 <= b[1] + .03f && y0 >= b[2] - .03f && y1 <= b[3] + .03f);
}
/* ...a piece the layout placed at the left, in the game's own frames: at rest once it has stood still on the screen for 20
   (but for the beating heart's few thousandths) */
static void hud_kept_note(int at, uint32_t key, float y, float x, float hx, float hy) {
    if (at < 0) {
        at = 0;
        for (int i = 0; i < HUD_KEPT; i++) { if (!hud_kept[i].key) { at = i; break; } if (hud_kept[i].seen < hud_kept[at].seen) at = i; }
        memset(&hud_kept[at], 0, sizeof hud_kept[at]);
        hud_kept[at].key = key; hud_kept[at].nth = hud_kept_nth; hud_kept[at].y = y; hud_kept[at].x = x;
    }
    hud_kept[at].still = x > -1.f && fabsf(hud_kept[at].x - x) < .008f && g_pica_ui_frame - hud_kept[at].seen <= 2 ? hud_kept[at].still + 1 : 0;
    if (hud_kept[at].still >= 20) { hud_kept[at].rest = x; hud_kept[at].hx = hx; hud_kept[at].hy = hy; hud_kept[at].known = 1; }
    hud_kept[at].x = x; hud_kept[at].seen = g_pica_ui_frame;
}
static float hud_tr[4]; static unsigned hud_tr_frame = ~0u;   /* the HUD's upper-right group this frame (x0, x1, y0, y1 placed) */
/* (The left side's measures here are in the game's own clip units, its size and place of the player's put on them where they
   are used: kept as placed, a beat's reach over the last seconds (hud_envelope) was still the old size's after "Hearts and
   energy size" changed, and they came back to the view's top seconds later: 2026-12-12, the user.) */
/* The port's HUD layout (albw/screen.cpp albw_hud_layout), from the frame before: the top of the lower left's pieces as
   the game places them (the energy gauge's, or the hearts' without it), their bottom, and their left and right edges
   (clip y: hb_l the larger); the game's counters' box the same way */
static float ll_top = -1e9f, ll_top_now = -1e9f, ll_bot = 1e9f, ll_bot_now = 1e9f;
static float hb_l = -1e9f, hb_l_now = -1e9f, hb_r = 1e9f, hb_r_now = 1e9f, hb_vb = 1e9f, hb_vb_now = 1e9f;
static float cn_t = -1e9f, cn_t_now = -1e9f, cn_b = 1e9f, cn_b_now = 1e9f, cn_l = -1e9f, cn_l_now = -1e9f, cn_r = 1e9f, cn_r_now = 1e9f;
/* ...and the hearts' top as placed, the frame before's (their rows', not the beating heart's: it grows and shrinks over the
   rows' top, and they would go up and down with it). (Held as the highest of the last 3 seconds, it kept the file select's
   hearts' place after a file was loaded, and the hearts sat in the middle of the view for seconds: 2026-12-10, the user's
   clip at 13 s.) */
static float hh_top = -1e9f, hh_top_now = -1e9f;
/* ...the hearts' height, and how far in from the edge the gauge reaches (0: no gauge), as last drawn: the floor's sign goes
   below the hearts, beside the gauge */
static float hh_bot_now = 1e9f, hh_high, ga_r_now = 1e9f, ga_in;
static unsigned ll_frame = ~0u;
/* ...the energy gauge drawn: a column at the left edge with a piece 0.45 of the screen tall or more (its frame), seen in
   the HUD's frames until 30 of them came without it. Before the player has the gauge the game puts the first hearts and
   a dungeon's small keys in that column (the key above the first heart): taken for the gauge, they were placed by the
   key's top, the two hearts a row below the beating one (2026-12-11, the user's state in the cave under the Sanctuary:
   "the key is sitting over the hearts"). */
static int gauge_shown, gauge_seen_now, left_drawn_now, gauge_miss;
/* ...and the keys (their icons, 32 x 32 ETC1A4: a small key each, and the big key beside them): at the top they go below
   the hearts (the game has them above, the hearts at the screen's bottom), their top and bottom as the game places them.
   (The big key was not known until 2026-12-19: it stood over the hearts, and they went a row down for it) */
#define HUD_SMALL_KEY 0x76a51947u
#define HUD_BIG_KEY 0x98cc5be1u
/* ...and the star that flashes over a key's icon as it appears (64 x 64, half a second, 0.54 to 0.66 of the screen tall): it
   goes with the key and places nothing. As tall as a gauge at the left edge, it was taken for one: the two first hearts went
   down below it, the beating one stayed (2026-12-19, the user's state at the chest under the Sanctuary) */
#define HUD_SPARKLE 0x84395ea0u
static int hud_key(uint32_t k) { return k == HUD_SMALL_KEY || k == HUD_BIG_KEY || k == HUD_SPARKLE; }
static float kk_top = -1e9f, kk_top_now = -1e9f, kk_bot = 1e9f, kk_bot_now = 1e9f;
/* ...and the tops and the bottom as the remembered pieces (hud_kept) last had them, for the first frame they come back in */
static float ll_top_held = -1e9f, hh_top_held = -1e9f, ll_bot_held = 1e9f; static int held_now, held_prev;
/* ...each piece's box as the most it covered while it stayed in its place (its texture, its middle within 0.01; the last
   two windows of 2 s): the beating heart (the last full one) grows and shrinks about its middle in three layers, and the
   one of them left out by its texture (32 x 16, LA4) let the other two move the hearts' top and bottom with each beat:
   the beating heart went up and down, and the rupees stacked below the hearts bounced (2026-12-11, the user's state:
   4 pixels in 480 at a beat's 0.8 s). A beat's reach is steady; a piece that moves (the HUD sliding up behind a menu)
   starts again from its new place at once. */
#define HUD_ENV_N 32
#define HUD_ENV_WINDOW 120
static struct { uint32_t key; unsigned seen, since; float cx, cy, p[4], c[4]; } hud_env[HUD_ENV_N];   /* p, c: top bottom left right */
static void hud_envelope(uint32_t key, float *top, float *bot, float *left, float *right) {
    const unsigned now = g_pica_ui_frame;
    const float cx = (*top + *bot) * .5f, cy = (*left + *right) * .5f, box[4] = { *top, *bot, *left, *right };
    int at = -1, spare = -1, oldest = 0;
    for (int i = 0; i < HUD_ENV_N; i++) {
        const int live = hud_env[i].since && now - hud_env[i].seen <= 2;
        if (live && hud_env[i].key == key && fabsf(hud_env[i].cx - cx) < .01f && fabsf(hud_env[i].cy - cy) < .01f) { at = i; break; }
        if (!live) { if (spare < 0) spare = i; }
        else if (hud_env[i].seen < hud_env[oldest].seen) oldest = i;
    }
    if (at < 0) {   /* (new here, or moved) */
        at = spare >= 0 ? spare : oldest;
        hud_env[at].key = key; hud_env[at].since = now ? now : 1;
        memcpy(hud_env[at].p, box, sizeof box); memcpy(hud_env[at].c, box, sizeof box);
    } else if (now - hud_env[at].since >= HUD_ENV_WINDOW) {
        memcpy(hud_env[at].p, hud_env[at].c, sizeof box); memcpy(hud_env[at].c, box, sizeof box);
        hud_env[at].since = now;
    } else {
        float *c = hud_env[at].c;
        if (box[0] > c[0]) c[0] = box[0]; if (box[1] < c[1]) c[1] = box[1];
        if (box[2] > c[2]) c[2] = box[2]; if (box[3] < c[3]) c[3] = box[3];
    }
    hud_env[at].seen = now; hud_env[at].cx = cx; hud_env[at].cy = cy;
    const float *p = hud_env[at].p, *c = hud_env[at].c;
    *top = p[0] > c[0] ? p[0] : c[0]; *bot = p[1] < c[1] ? p[1] : c[1];
    *left = p[2] > c[2] ? p[2] : c[2]; *right = p[3] < c[3] ? p[3] : c[3];
}

static void hud_layout_frame(float k) {   /* (k: the left side's size now, for its height) */
    if (ll_frame == g_pica_ui_frame) return;
    ll_frame = g_pica_ui_frame;
    ll_top = ll_top_now; ll_top_now = -1e9f;
    ll_bot = ll_bot_now; ll_bot_now = 1e9f;
    hh_top = hh_top_now; hh_top_now = -1e9f;
    if (hh_top > -1e8f && hh_bot_now < 1e8f) { hh_high = hh_top - hh_bot_now; ga_in = ga_r_now < 1e8f ? 1.f - ga_r_now : 0.f; }
    hh_bot_now = ga_r_now = 1e9f;
    held_prev = held_now; held_now = 0;
    if (held_prev) { ll_top_held = ll_top; hh_top_held = hh_top; ll_bot_held = ll_bot; }
    hb_l = hb_l_now; hb_l_now = -1e9f; hb_r = hb_r_now; hb_r_now = 1e9f; hb_vb = hb_vb_now; hb_vb_now = 1e9f;
    cn_t = cn_t_now; cn_t_now = -1e9f; cn_b = cn_b_now; cn_b_now = 1e9f;
    cn_l = cn_l_now; cn_l_now = -1e9f; cn_r = cn_r_now; cn_r_now = 1e9f;
    kk_top = kk_top_now; kk_top_now = -1e9f; kk_bot = kk_bot_now; kk_bot_now = 1e9f;
    if (left_drawn_now) {
        if (gauge_seen_now) { gauge_shown = 1; gauge_miss = 0; }
        else if (gauge_miss < 30 && ++gauge_miss >= 30) gauge_shown = 0;
    }
    left_drawn_now = gauge_seen_now = 0;
    /* their heights, for what stacks after them in their places (albw/screen.cpp albw_hud_stack) */
    extern void albw_hud_note(int piece, float h);
    extern int albw_hud_place(int piece);
    const float top = ll_top > hh_top ? ll_top : hh_top;
    if (top > -1e8f && hb_vb < 1e8f) {   /* (to the bottom of its rows: the beating heart's texture reaches 0.03 below them) */
        float h = top - hb_vb;
        if (kk_top > -1e8f && kk_bot < 1e8f) {   /* (the keys: below them at the top, above them at the bottom) */
            if (albw_hud_place(0) < 3) h += kk_top - kk_bot;
            else if (kk_top > top) h = kk_top - hb_vb;
        }
        albw_hud_note(0, h * k);
    }
    {   /* PWR_ALBW_HUDSTACK=1 (a test): the pieces' boxes as the game places them, once a second */
        static int on = -1; if (on < 0) on = getenv("PWR_ALBW_HUDSTACK") != NULL;
        static unsigned n;
        if (on && n++ % 60 == 0)
            fprintf(stderr, "hudstack: hearts gauge top %.3f hearts top %.3f bottom %.3f (not beating %.3f) left %.3f right %.3f; counts %.3f..%.3f, %.3f..%.3f\n",
                    ll_top, hh_top, ll_bot, hb_vb, hb_l, hb_r, cn_b, cn_t, cn_r, cn_l);
    }
    if (cn_t > -1e8f && cn_b < 1e8f) albw_hud_note(3, cn_t - cn_b);
}
/* pica.c: the top screen's HUD timer as this frame placed it (clip units: x up the screen, y from the right), 0 when the
   frame drew none (no HUD shown). Its height is held while it stays within a tenth of the one before (a pulse leaves the
   touch screen's pieces their size). */
int pica_top_hud_timer(float box[4]) {
    static float held_h;
    if (hud_tr_frame != g_pica_ui_frame || !(hud_tr[1] > hud_tr[0])) return 0;
    {   /* the timer rests in the HUD's upper right corner (x 0.98 and y -0.99 of its edges); anything else up there is not
           it: the binoculars' "Goal" sign, with the timer gone, had the touch screen's HUD placed by it, across the
           middle of their view (2026-12-06, the user's clip at 2:28) */
        extern void albw_ui_edges(float *ex, float *ey);
        float ex = 1.f, ey = 1.f; albw_ui_edges(&ex, &ey);
        if (hud_tr[1] < .9f * ex || hud_tr[2] > -.9f * ey) return 0;
    }
    const float h = hud_tr[1] - hud_tr[0];
    if (!(held_h > 0.f) || fabsf(h - held_h) <= held_h * .1f) held_h = h;
    box[1] = hud_tr[1]; box[0] = hud_tr[1] - held_h; box[2] = hud_tr[2]; box[3] = hud_tr[3];
    return 1;
}
typedef struct { float x0, x1, y0, y1; int stay; } UiBox;   /* (stay: a choice's plate in it, ui_choice_plate) */
#define UI_BOXES 256
static UiBox ui_now[UI_BOXES], ui_groups[UI_BOXES];
static int ui_nnow, ui_ngroups;
/* The stacks: draws lying over one another (a quarter of the smaller one's box or more in common), kept as the groups
   are, and a draw goes up, down or stays by the middle of the stack it lay in last frame. The title's logo is six
   pictures over one another ("SUPER", its letters, their outline, the tail); in a view taller than 16:9 (16:10, 4:3
   mode: the interface squeezed up the view, its top and bottom thirds moved to the view's edges) each went by its own,
   "SUPER" up and the bottom strip of "3D LAND" down, the logo torn ("3B LAND", 2026-12-08, the user's Steam Deck clip).
   Up to 16:9 and wider nothing moves up or down, so only the taller views change. */
static UiBox ui_stacks[UI_BOXES];
static int ui_nstacks;
/* The world map's stocked item, in its bubble at the upper right: a model the game puts in its world just before the
   camera, where the bubble is on the 3DS's screen, drawn by the world's camera (widened for the view: albw/camera_fov.cpp)
   and so where the bubble was in the 3DS's part of the view, while the bubble, the HUD's, went to the view's edge: the
   flower or leaf beside its bubble (2026-12-06, the user's clip at 4:26 and 7:28). A world draw on a world map lying
   wholly in the HUD's group at the upper right (last frame's groups: the bubble's), in the 3DS's framing (its clip space
   times g down the screen and g^2 across, g the widening; 1 with the 3DS's own camera), goes where that group goes: its
   offsets (dx, dy, clip units) as the interface's. (pica_vk.c / pica_gl.c; such draws shaded on the CPU: ui_world_probe) */
static int ui_world_group(float x0, float x1, float y0, float y1, float *dx, float *dy) {
    for (int i = 0; i < ui_ngroups; i++) {
        const UiBox *g = &ui_groups[i];
        const float cx = (g->x0 + g->x1) * .5f, cy = (g->y0 + g->y1) * .5f, m = .02f;
        if (cx <= 1.f / 3 || cy >= -1.f / 3) continue;   /* (the upper right's: the bubble's corner) */
        if (x0 < g->x0 - m || x1 > g->x1 + m || y0 < g->y0 - m || y1 > g->y1 + m) continue;
        float sx, sy, ex = 1.f, ey = 1.f;
        albw_ui_scale(&sx, &sy); albw_ui_edges(&ex, &ey);
        *dy = cy < -1.f / 3 ? sy - ey : cy > 1.f / 3 ? ey - sy : 0.f;
        *dx = cx < -1.f / 3 ? sx - ex : cx > 1.f / 3 ? ex - sx : 0.f;
        return 1;
    }
    return 0;
}
int pica_ui_world_place(const Vtx *shaded, const uint32_t *slots, uint32_t count, float g, float *dx, float *dy) {
    extern int albw_map_shown(void);
    if (!shaded || !count || !(g >= 1.f) || !ui_ngroups || !albw_map_shown()) return 0;
    float x0 = 1e9f, x1 = -1e9f, y0 = 1e9f, y1 = -1e9f;
    for (uint32_t i = 0; i < count; i++) {
        const Vtx *v = &shaded[slots[i]];
        if (!(v->pos.w > 1e-6f)) return 0;
        const float x = v->pos.x / v->pos.w * g, y = v->pos.y / v->pos.w * g * g;
        if (x < x0) x0 = x; if (x > x1) x1 = x;
        if (y < y0) y0 = y; if (y > y1) y1 = y;
    }
    return ui_world_group(x0, x1, y0, y1, dx, dy);
}
static unsigned ui_frame_seen;
/* a box lying within one of last frame's wide draws (a panel across most of the screen: the Items and Gear screens'
   description's frame), 0.05 to spare. (Not its stack: the hearts' row lies a third over that frame's corner, and the
   stack took them in.) */
static UiBox ui_wide[32];
static int ui_nwide;
static int ui_in_wide_stack(float x0, float x1, float y0, float y1) {
    const float m = .05f;
    for (int i = 0; i < ui_nwide; i++) {
        const UiBox *s = &ui_wide[i];
        if (x0 >= s->x0 - m && x1 <= s->x1 + m && y0 >= s->y0 - m && y1 <= s->y1 + m) return 1;
    }
    return 0;
}
static void ui_frame_end(void) {   /* this frame's boxes -> groups (connected when within the gap), for the next frame */
    const float gap = .05f;
    int parent[UI_BOXES];
    for (int i = 0; i < ui_nnow; i++) parent[i] = i;
    for (int i = 0; i < ui_nnow; i++) for (int j = i + 1; j < ui_nnow; j++) {
        const UiBox *a = &ui_now[i], *b = &ui_now[j];   /* (x runs down the screen, y across) */
        const float lap = fminf(a->x1, b->x1) - fmaxf(a->x0, b->x0), h = fminf(a->x1 - a->x0, b->x1 - b->x0);
        if (lap < .5f * h || a->y0 > b->y1 + gap || b->y0 > a->y1 + gap) continue;
        int ra = i, rb = j;
        while (parent[ra] != ra) ra = parent[ra];
        while (parent[rb] != rb) rb = parent[rb];
        if (ra != rb) parent[rb] = ra;
    }
    ui_ngroups = 0;
    int slot[UI_BOXES];
    for (int i = 0; i < ui_nnow; i++) {
        int r = i; while (parent[r] != r) r = parent[r];
        if (r == i) { slot[i] = ui_ngroups; ui_groups[ui_ngroups++] = ui_now[i]; }
    }
    for (int i = 0; i < ui_nnow; i++) {
        int r = i; while (parent[r] != r) r = parent[r];
        UiBox *g = &ui_groups[slot[r]]; const UiBox *b = &ui_now[i];
        if (b->x0 < g->x0) g->x0 = b->x0; if (b->x1 > g->x1) g->x1 = b->x1;
        if (b->y0 < g->y0) g->y0 = b->y0; if (b->y1 > g->y1) g->y1 = b->y1;
        g->stay |= b->stay;
    }
    /* the stacks (above): boxes over one another */
    for (int i = 0; i < ui_nnow; i++) parent[i] = i;
    for (int i = 0; i < ui_nnow; i++) for (int j = i + 1; j < ui_nnow; j++) {
        const UiBox *a = &ui_now[i], *b = &ui_now[j];
        const float lx = fminf(a->x1, b->x1) - fmaxf(a->x0, b->x0), ly = fminf(a->y1, b->y1) - fmaxf(a->y0, b->y0);
        if (lx <= 0.f || ly <= 0.f) continue;
        const float small = fminf((a->x1 - a->x0) * (a->y1 - a->y0), (b->x1 - b->x0) * (b->y1 - b->y0));
        if (lx * ly < .25f * small) continue;
        int ra = i, rb = j;
        while (parent[ra] != ra) ra = parent[ra];
        while (parent[rb] != rb) rb = parent[rb];
        if (ra != rb) parent[rb] = ra;
    }
    ui_nstacks = 0;
    for (int i = 0; i < ui_nnow; i++) {
        int r = i; while (parent[r] != r) r = parent[r];
        if (r == i) { slot[i] = ui_nstacks; ui_stacks[ui_nstacks++] = ui_now[i]; }
    }
    for (int i = 0; i < ui_nnow; i++) {
        int r = i; while (parent[r] != r) r = parent[r];
        UiBox *s = &ui_stacks[slot[r]]; const UiBox *b = &ui_now[i];
        if (b->x0 < s->x0) s->x0 = b->x0; if (b->x1 > s->x1) s->x1 = b->x1;
        if (b->y0 < s->y0) s->y0 = b->y0; if (b->y1 > s->y1) s->y1 = b->y1;
    }
    ui_nwide = 0;   /* (the wide draws: ui_in_wide_stack) */
    for (int i = 0; i < ui_nnow && ui_nwide < 32; i++) if (ui_now[i].y1 - ui_now[i].y0 >= 1.f) ui_wide[ui_nwide++] = ui_now[i];
    ui_nnow = 0;
}
/* A panel across the screen, along one axis (lo..hi: its extent in the 3DS's clip units; squeeze: the view's, keeping
   shapes): the edge nearer the screen stays where it is (a curtain's leading edge sweeps the whole view, as it swept the
   3DS's screen), the rest at the panel's own shape when that still reaches as far past the view's other edge as it
   reached past the screen's (at its own shape: a curtain's far edge, its teeth, stays out of sight), stretched as far as
   it must otherwise (a backdrop the size of the screen: across the whole view) */
/* One past both of the screen's edges (a backdrop; a layer the game lays over its whole picture: A Link Between Worlds'
   light over the field, two quads with the world's camera, one 27 screens across): each overhang at the panel's own
   shape, the screen's part across the view. Which edge was nearer decided its place, and a layer centered on the screen
   is nearer neither: the choice flipped on a hair of rounding or of the camera's drift as Link moved a little, and the
   layer jumped from one side to the other and back, a flicker over the ground and the trees (2026-12-10, the user's clip
   at 3:36: two fifths of the screen at 16:9, more in wider views). The same as keeping the nearer edge the moment one
   edge is at the screen's, so a curtain sweeping past it goes on smoothly. PWR_PANEL_EDGE=1: as before (a test). */
static void panel_axis(float lo, float hi, float squeeze, float *scale, float *off, float *anchor) {
    static int edge = -1; if (edge < 0) edge = getenv("PWR_PANEL_EDGE") != NULL;
    if (!edge && lo <= -1.f && hi >= 1.f && hi - lo > 2.f) {
        const float s = (2.f + (hi - lo - 2.f) * squeeze) / (hi - lo);
        *scale = s; *off = 1.f + (hi - 1.f) * squeeze - hi * s;
        *anchor = s < 1.f ? *off / (1.f - s) : (lo + hi) * .5f;   /* (the point it is scaled about) */
        return;
    }
    float a, f, e;   /* the edge kept, the far edge, the screen's edge on the far side */
    if (lo + 1.f >= 1.f - hi) { a = lo; f = hi; e = 1.f; } else { a = hi; f = lo; e = -1.f; }
    float s = (e - a + (f - e) * squeeze) / (f - a);
    if (s < squeeze) s = squeeze;
    if (s > 1.f) s = 1.f;
    *scale = s; *off = a * (1.f - s); *anchor = a;
}
/* the draw is a dialog's choice plate (its 32 x 16 textures: the plate, its shadow), by the texture's content (pica.c) */
static int ui_choice_plate(void) {
    if (!(R(0x080) & 1) || R(0x082) != 0x00200010u) return 0;
    extern uint32_t pica_tex_key(void);
    const uint32_t k = pica_tex_key();
    return k == 0xf8de320eu || k == 0xd941b182u;
}
int pica_top_ui_scale(const Vtx *shaded, const uint32_t *slots, uint32_t count, float *msx, float *msy, float *mox, float *moy, UiExtend *ext) {
    /* its box on the screen (x/w, y/w: Super Mario 3D Land draws its HUD through a perspective camera, w about 290, for
       the stereoscopic 3D's depth); clip x runs down the screen, y across (the top screen is turned). Its vertices at one
       depth (w within 15%): a draw whose w varies (the sky, an effect without depth test) is not the interface. */
    if (ext) ext->on = ext->push = 0;
    float x0 = 1e9f, x1 = -1e9f, y0 = 1e9f, y1 = -1e9f, w0 = 1e30f, w1 = 0.f;
    for (uint32_t i = 0; i < count; i++) {
        const Vtx *v = &shaded[slots[i]];
        if (!(v->pos.w > 1e-6f)) return 0;
        const float x = v->pos.x / v->pos.w, y = v->pos.y / v->pos.w;
        if (x < x0) x0 = x; if (x > x1) x1 = x;
        if (y < y0) y0 = y; if (y > y1) y1 = y;
        if (v->pos.w < w0) w0 = v->pos.w; if (v->pos.w > w1) w1 = v->pos.w;
    }
    if (!count || w1 > w0 * 1.15f) return 0;
    {   /* the top screen's dim (the game's 8x8 black over the whole screen): what this frame draws after it is a window over
           everything (the pause's), placed as in play (top_dim_seen; below, the Items and Gear screens' description) */
        extern int g_fi_replaying;
        if (count <= 6 && (R(0x080) & 1) && R(0x082) == 0x00080008u && (R(0x08E) & 15) == 10 && x0 <= -.99f && x1 >= .99f && y0 <= -.99f && y1 >= .99f) {
            extern uint32_t pica_tex_key(void);
            if (pica_tex_key() == 0xdc38d7a7u) top_dim_seen[g_fi_replaying ? 1 : 0] = 1;
        }
    }
    {   /* left out as albw/screen.cpp says, by its texture and box (the file select's ticker; the HUD with "Show the HUD"
           off): asked only while it may leave something out (the texture's key is a hash of it) */
        extern int albw_top_ui_hiding(void); extern int albw_top_ui_hidden(uint32_t key, float x0, float x1, float y0, float y1);
        extern uint32_t pica_tex_key(void);
        if (albw_top_ui_hiding() && albw_top_ui_hidden((R(0x080) & 1) ? pica_tex_key() : 0, x0, x1, y0, y1)) return 3;
    }
    {   /* The stereoscopic 3D's mode badge (two "3D" plates in the screen's lower left: a dark box, the plate, its mark,
           each one quad) the game shows for two seconds at each course's start, for the 3DS's 3D slider: never shown
           (2026-12-06, the user: "remove the 3D effect thing on the bottom left. We never need that"). Told by their
           textures' sizes and formats first, then their content (pica.c tex_key), and the corner they are in. */
        const uint32_t dim = R(0x082), fmt = R(0x08E) & 15;
        const int plate = dim == 0x00400020u && fmt == 11, mark = dim == 0x00200020u && fmt == 5, box = dim == 0x00080008u && fmt == 10;
        if (count <= 6 && (R(0x080) & 1) && (plate || mark || box) && x1 < 0.f && y0 > .3f) {
            extern uint32_t pica_tex_key(void);
            const uint32_t k = pica_tex_key();
            if ((plate && k == 0x64a44b66u) || (mark && k == 0x257f31fau) || (box && k == 0xdc38d7a7u)) return 3;
        }
        /* The binoculars' black mask (two circles' quads past the screen's edges, a 64x64 A4 circle): never drawn, the
           view through them whole (2026-12-06, the user: "just remove the black silhouette altogether") */
        if (count == 12 && (R(0x080) & 1) && dim == 0x00400040u && fmt == 11 && x0 < -1.1f && x1 > 1.1f && y0 < -1.1f && y1 > 1.1f) {
            extern uint32_t pica_tex_key(void);
            if (pica_tex_key() == 0x93b139ceu) return 3;
        }
    }
    float sx, sy;
    albw_ui_scale(&sx, &sy);
    /* the edges the HUD keeps to (clip units from the middle): the view's, or with "HUD within 16:9" its middle 16:9's */
    float ex = 1.f, ey = 1.f;
    albw_ui_edges(&ex, &ey);
    /* PWR_ALBW_UIDBG=<n>[,<count>]: the boxes of <count> (400) interface draws after the first n */
    static long dbg = -2, seen, dbg_n = 400;
    static double dbg_from, dbg_t0;   /* PWR_ALBW_UIDBG_FROM=<s>: counted from then (seconds after the first 2D draw) */
    if (dbg == -2) { const char *e = getenv("PWR_ALBW_UIDBG"); dbg = e ? atol(e) : -1; if (e && strchr(e, ',')) dbg_n = atol(strchr(e, ',') + 1);
                     e = getenv("PWR_ALBW_UIDBG_FROM"); dbg_from = e ? atof(e) : 0;
                     struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); dbg_t0 = (double)ts.tv_sec + ts.tv_nsec * 1e-9; }
    int told = 0;
    if (dbg >= 0) {
        int on = 1;
        if (dbg_from > 0) { struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); on = (double)ts.tv_sec + ts.tv_nsec * 1e-9 - dbg_t0 >= dbg_from; }
        if (on) told = seen++ >= dbg && seen <= dbg + dbg_n;
    }
    /* Across the whole screen, or down all of it: the screen's panels (2026-12-05: the title's curtain and the course's
       yellow card, the file select's backdrop, the world map's bottom bar, fades and wipes). Laid out for the 3DS's screen
       alone, each reaches the whole view (panel_axis), and a repeating pattern goes on beyond the 3DS's screen at its own
       size (its texture coordinates extended: pica_top_ui_extend) where its texture repeats. A picture shown whole (a
       texture of at least 64 x 64, its coordinates within 0..1: the title's logo) keeps its shape among the rest, but a
       copy of the screen (240 x 400 of its texture, over the whole screen) is the view's. Nothing of a panel is cut at the
       HUD's edges. */
    const int across = y1 - y0 >= 1.96f, down = x1 - x0 >= 1.96f;
    /* A frame across the screen, not down it, drawn in pieces (a dialog's: A Link Between Worlds' talk window, its
       translucent frame round the text box, four quads): stretched across the view as a panel, its rounded ends went to
       the view's edges while the text box inside kept its shape in the middle (2026-12-09, at 21:9). It is placed as
       the text box is (below: its group's middle). */
    const int frame_across = across && !down && count >= 18 && x1 - x0 < 1.5f;
    {   /* The circle closing on Mario as he loses a life (and opening, a course's start): one quad far past the screen
           with a 128x128 A4 circle, centered where Mario is on the 3DS's screen. It belongs to the world's picture: placed
           as the world's draws are (squeezed about the middle to the view's shape, nothing moved to an edge), it stays
           round and on Mario; as a panel, kept at an edge, it was moved and stretched off him, a stripe beside it
           (2026-12-07, the user's clip at 1:27). Told by its texture's size, format and content (pica.c tex_key). */
        const uint32_t dim = R(0x082), fmt = R(0x08E) & 15;
        if ((R(0x080) & 1) && dim == 0x00800080u && fmt == 11) {   /* its circles (the wide one, and the small one it closes to) */
            extern uint32_t pica_tex_key(void);
            const uint32_t k = pica_tex_key();
            if (k == 0xed7fc8edu || k == 0x0d7b4b9fu) {
                *msx = sx; *msy = sy; *mox = *moy = 0.f;
                if (told) fprintf(stderr, "uidbg: the world's circle, x %.3f..%.3f y %.3f..%.3f -> scale %.3f %.3f\n", x0, x1, y0, y1, sx, sy);
                return 2;
            }
        }
        /* the black round the small circle: four quads of an 8x8 texture past every edge of the screen, placed as the
           circle, their outer edges moved out to cover a wider view's sides too */
        if ((R(0x080) & 1) && count == 24 && dim == 0x00080008u && fmt == 10 && x0 < -1.f && x1 > 1.f && y0 < -1.f && y1 > 1.f) {
            extern uint32_t pica_tex_key(void);
            if (pica_tex_key() == 0xdc38d7a7u) {
                *msx = sx; *msy = sy; *mox = *moy = 0.f;
                if (ext) { ext->push = 1; ext->box[0] = x0; ext->box[1] = x1; ext->box[2] = y0; ext->box[3] = y1; }
                if (told) fprintf(stderr, "uidbg: the black round the world's circle, x %.3f..%.3f y %.3f..%.3f\n", x0, x1, y0, y1);
                return 2;
            }
        }
    }
    if ((across || down) && !frame_across) {
        int picture = 0;
        float u0 = 1e9f, u1 = -1e9f, v0 = 1e9f, v1 = -1e9f;
        const uint32_t dim = R(0x082), tw = dim >> 16 & 0x7ff, th = dim & 0x7ff;
        if (R(0x080) & 1) {
            for (uint32_t i = 0; i < count; i++) {
                const Vtx *v = &shaded[slots[i]];
                if (v->uv[0][0] < u0) u0 = v->uv[0][0]; if (v->uv[0][0] > u1) u1 = v->uv[0][0];
                if (v->uv[0][1] < v0) v0 = v->uv[0][1]; if (v->uv[0][1] > v1) v1 = v->uv[0][1];
            }
            if (tw >= 64 && th >= 64 && u0 >= -.01f && u1 <= 1.01f && v0 >= -.01f && v1 <= 1.01f) {
                const int capture = fabsf((u1 - u0) - 240.f / (float)tw) < .01f && fabsf((v1 - v0) - 400.f / (float)th) < .01f;
                picture = !capture;
                if (capture) { *msx = *msy = 1.f; *mox = *moy = 0.f;
                               if (told) fprintf(stderr, "uidbg: a copy of the screen, x %.3f..%.3f y %.3f..%.3f (tex %08x)\n", x0, x1, y0, y1, R(0x085) << 3);
                               return 2; }
            }
        }
        if (!picture) {
            float ay = 0.f, ax = 0.f;
            if (across) panel_axis(y0, y1, sy, msy, moy, &ay);
            else { const float cy = (y0 + y1) * .5f; *msy = sy; *moy = cy * (1.f - sy); ay = cy; }   /* (down only: its middle in proportion) */
            if (down) panel_axis(x0, x1, sx, msx, mox, &ax);
            else { const float cx = (x0 + x1) * .5f; *msx = sx; *mox = cx < -1.f / 3 ? sx - ex : cx > 1.f / 3 ? ex - sx : 0.f; ax = cx; }
            if (ext && (R(0x080) & 7)) {   /* its texture coordinates, an affine function of its place, extended about the anchor */
                ext->ax = ax; ext->ay = ay; ext->kx = *msx / sx; ext->ky = *msy / sy;
                static const uint16_t param[3] = { 0x083, 0x093, 0x09B };
                for (int u = 0; u < 3; u++) for (int c = 0; c < 2; c++) ext->gx[u][c] = ext->gy[u][c] = 0.f;
                /* least squares: uv = a + b x + c y over its vertices */
                double sxx = 0, sxy = 0, syy = 0, sx1 = 0, sy1 = 0, n1 = 0;
                for (uint32_t i = 0; i < count; i++) {
                    const Vtx *v = &shaded[slots[i]]; const double X = v->pos.x / v->pos.w, Y = v->pos.y / v->pos.w;
                    sxx += X * X; sxy += X * Y; syy += Y * Y; sx1 += X; sy1 += Y; n1 += 1;
                }
                const double m[3][3] = { { n1, sx1, sy1 }, { sx1, sxx, sxy }, { sy1, sxy, syy } };
                const double det = m[0][0] * (m[1][1] * m[2][2] - m[1][2] * m[2][1]) - m[0][1] * (m[1][0] * m[2][2] - m[1][2] * m[2][0])
                                 + m[0][2] * (m[1][0] * m[2][1] - m[1][1] * m[2][0]);
                if (fabs(det) > 1e-9) for (int u = 0; u < 3; u++) {
                    if (!(R(0x080) >> u & 1)) continue;
                    const uint32_t pr = R(param[u]), wrap[2] = { pr >> 12 & 7, pr >> 8 & 7 };   /* s, t: 2 repeat, 3 mirrored */
                    for (int c = 0; c < 2; c++) {
                        if (wrap[c] != 2 && wrap[c] != 3) continue;   /* clamped (a gradient, a solid): stretched as it is */
                        double r[3] = { 0, 0, 0 };
                        for (uint32_t i = 0; i < count; i++) {
                            const Vtx *v = &shaded[slots[i]]; const double X = v->pos.x / v->pos.w, Y = v->pos.y / v->pos.w, t = v->uv[u][c];
                            r[0] += t; r[1] += X * t; r[2] += Y * t;
                        }
                        /* Cramer's rule for b (x) and c (y) */
                        const double db = m[0][0] * (r[1] * m[2][2] - m[1][2] * r[2]) - r[0] * (m[1][0] * m[2][2] - m[1][2] * m[2][0])
                                        + m[0][2] * (m[1][0] * r[2] - r[1] * m[2][0]);
                        const double dc = m[0][0] * (m[1][1] * r[2] - r[1] * m[2][1]) - m[0][1] * (m[1][0] * r[2] - r[1] * m[2][0])
                                        + r[0] * (m[1][0] * m[2][1] - m[1][1] * m[2][0]);
                        ext->gx[u][c] = (float)(db / det); ext->gy[u][c] = (float)(dc / det);
                        ext->on = 1;
                    }
                }
            }
            if (told) { extern uint32_t pica_tex_key(void);
                        fprintf(stderr, "uidbg: panel x %.3f..%.3f y %.3f..%.3f -> scale %.3f %.3f off %.3f %.3f, pattern %d (%u vertices, tex %08x %ux%u key %08x fmt %u, param %08x)\n",
                                x0, x1, y0, y1, *msx, *msy, *mox, *moy, ext && ext->on, count, R(0x085) << 3, tw, th, pica_tex_key(), R(0x08E) & 15, R(0x083)); }
            return 2;
        }
    }
    /* In perspective, the interface is drawn through the layouts' camera, whose projection their shaders keep in c0-c3
       (turned: c0 (0, 0, cot, 0), c3 (its distance, -1, 0, 0): w about 290). The effects' particles, drawn at one depth
       without depth test too, have the world's camera there: one taken for the interface was placed as a piece of the HUD
       and joined its groups (2026-12-06, the user's clip: as Mario jumped into a course, the world map's sparkle and rings
       pulled "W1-1" and the lives in to the 3DS's edges and out again, frame by frame). They are drawn as the world. */
    static int any_camera = -1;   /* PWR_ALBW_UI_ANYCAM=1: as before (a test) */
    if (any_camera < 0) any_camera = getenv("PWR_ALBW_UI_ANYCAM") != NULL;
    if (w0 > 1.5f && !any_camera) {
        const V4 *c0 = &pica_vs_cf[0], *c3 = &pica_vs_cf[3];
        if (!(c0->x == 0.f && c0->y == 0.f && c0->z > 0.f && c0->w == 0.f && c3->y == -1.f && c3->z == 0.f && c3->w == 0.f)) {
            if (told) fprintf(stderr, "uidbg: not the interface (no layout camera), x %.3f..%.3f y %.3f..%.3f w %.1f\n", x0, x1, y0, y1, w0);
            return 0;
        }
    }
    float cy = (y0 + y1) * .5f, cx = (x0 + x1) * .5f, ux = cx;   /* (ux: the middle it goes up or down by) */
    {   /* its group's middle (last frame's groups), and its box for this frame's (not the pictures frame interpolation
           makes: the game's own frames) */
        extern int g_fi_replaying;
        if (ui_frame_seen != g_pica_ui_frame) { ui_frame_seen = g_pica_ui_frame; ui_frame_end(); }
        const float own_y = cy;
        float group_w = y1 - y0;
        int stay = 0;
        for (int i = 0; i < ui_ngroups; i++) {
            const UiBox *g = &ui_groups[i];
            if (cx >= g->x0 && cx <= g->x1 && own_y >= g->y0 && own_y <= g->y1) { cy = (g->y0 + g->y1) * .5f; group_w = g->y1 - g->y0; stay = g->stay; break; }
        }
        {   /* ...or, lying over a wider stack in the middle (the stacks below), that stack's: a dialog's name tag sits on
               its window's corner, above the text (not on its line), and went to the view's edge while the window stayed
               in the middle (2026-12-09, at 21:9) */
            float best_w = group_w, mid = cy;
            for (int i = 0; i < ui_nstacks; i++) {
                const UiBox *st = &ui_stacks[i];
                if (cx >= st->x0 && cx <= st->x1 && own_y >= st->y0 && own_y <= st->y1 && st->y1 - st->y0 > best_w + 1e-3f) {
                    best_w = st->y1 - st->y0; mid = (st->y0 + st->y1) * .5f;
                }
            }
            if (best_w > group_w && fabsf(mid) <= 1.f / 3) cy = mid;
        }
        /* A dialog's choices ("What sword?" / "I'm scared!", a plate each, its text and the cursor on it) hang at the
           right of its window, right-aligned with it: they stay with the window in the middle. Each choice was placed
           by its own group, and one in the right third went to the view's edge while the one touching the window stayed:
           they no longer lined up, at 16:9 a little, at 21:9 by a quarter of the view (2026-12-10, the user's state at
           Dampe's). */
        if (stay) cy = 0.f;
        /* up and down by its stack's middle (the smallest one round its middle) */
        static int own_up = -1;   /* PWR_ALBW_UI_OWN_UP=1: up and down by its own middle, as before (a test) */
        if (own_up < 0) own_up = getenv("PWR_ALBW_UI_OWN_UP") != NULL;
        float best = 1e9f;
        for (int i = 0; i < ui_nstacks && !own_up; i++) {
            const UiBox *s = &ui_stacks[i];
            const float area = (s->x1 - s->x0) * (s->y1 - s->y0);
            if (cx >= s->x0 && cx <= s->x1 && own_y >= s->y0 && own_y <= s->y1 && area < best) { best = area; ux = (s->x0 + s->x1) * .5f; }
        }
        if (!g_fi_replaying && ui_nnow < UI_BOXES) ui_now[ui_nnow++] = (UiBox){ x0, x1, y0, y1, ui_choice_plate() };
    }
    {   /* "Show the HUD" off (albw/screen.cpp albw_hud_hidden: in play, no dialog): what goes to the view's sides, left out */
        extern int albw_hud_hidden(void);
        if ((cy < -1.f / 3 || cy > 1.f / 3) && albw_hud_hidden()) return 3;
    }
    /* the port's HUD layout (below): the left side's pieces (the hearts, the energy gauge) one block, wherever the game
       has slid them (behind the Items and Gear screens it slides its HUD up a quarter of the screen: the gauge's middle
       then in the middle third), each placed as the lower left's. On the Items and Gear screens (layout 2) a piece is
       told by its own box, not its group's: the gauge's top touches the description panel's frame there, and the
       hearts, the gauge and the panel made one group in the middle (the hearts and the gauge stayed at the game's
       places, full size); a piece of the panel (its title, at its upper left) lies within the panel's wide stack. */
    extern int albw_hud_layout(void);
    extern int albw_hud_place(int piece);   /* (albw/screen.cpp: P::HudPlace, -1 left out; pieces 0 the hearts, 3 the counters) */
    extern float albw_hud_stack(int piece);
    int layout = albw_hud_layout();
    /* (not the HUD: what is taller than its tallest piece, the energy gauge's frame at 0.83 of the screen; a dialog's
       shimmer, sweeping over its window's curled ends in a quad 1.07 tall (e2c3977d, 128 x 64 A4), went to the hearts'
       place at the view's top, the left one, as the gauge: 2026-12-11, the user's state at the lamp's chest) */
    extern uint32_t pica_tex_key(void);
    const int glow = (pica_tex_key() == HUD_GAUGE_GLOW || pica_tex_key() == HUD_GAUGE_GLOW_LONG) && (y0 + y1) * .5f >= .8f;
    const int not_hud = (x1 - x0 > .95f && !glow) || pica_tex_key() == 0xe2c3977du;
    /* a piece of the HUD remembered (above), whatever it touches now; also with nothing on the touch screen yet, as the game
       fades in (its first frames back from a minigame: the HUD at the 3DS's places for two) */
    int kept = -1, kept_known = 0, dialogs = 0, sign = 0; float slide = 0.f;   /* (slide: how far the game has slid it down from its rest; up, less than 0) */
    extern int g_fi_replaying; extern int albw_hud_fading_in(void);
    if (!not_hud && layout != 2 && (y0 + y1) * .5f > 1.f / 3 && (layout || albw_hud_fading_in())) {
        static int off = -1; if (off < 0) off = getenv("PWR_ALBW_HUD_BY_GROUP") != NULL;   /* (=1: by its group alone, as before; a test) */
        const uint32_t k = pica_tex_key();
        if ((x0 + x1) * .5f > .25f && !off) {   /* (the upper left: none of the game's HUD) */
            const int p = g_fi_replaying ? 1 : 0;
            dialogs = 1;
            if (k == HUD_SIGN) { hud_sign[p].drawn = 1; hud_sign[p].x0 = x0; hud_sign[p].x1 = x1; hud_sign[p].y0 = y0; hud_sign[p].y1 = y1; }
            const float m = .01f;
            sign = hud_sign[p].drawn && x0 >= hud_sign[p].x0 - m && x1 <= hud_sign[p].x1 + m && y0 >= hud_sign[p].y0 - m && y1 <= hud_sign[p].y1 + m;
            if (sign && !layout) layout = 1;
        } else if ((k == 0x7a9729ccu || k == 0xda019ec5u || k == 0x95a18b9au) && !off) dialogs = !hud_kept_like(k, x0, x1, y0, y1);   /* (the game's font, the Japanese game's and its furigana: a dialog's speaker) */
        else if (glow && !off) {   /* (drawn after the gauge's frame) */
            const int p = g_fi_replaying ? 1 : 0;
            if (hud_gauge[p].drawn) { kept_known = 1; slide = hud_gauge[p].slide; if (!layout) layout = 1; }
        } else if (k && !off) {
            kept = hud_kept_find(k, (y0 + y1) * .5f, g_fi_replaying ? 1 : 0);
            kept_known = kept >= 0 && hud_kept[kept].known;
            if (kept_known) { slide = hud_kept[kept].rest - (x0 + x1) * .5f; if (fabsf(slide) < .012f) slide = 0.f; if (!layout) layout = 1; }
            if (!hud_key(k) && (y0 + y1) * .5f >= .8f) {   /* (the column at the left edge) */
                const int p = g_fi_replaying ? 1 : 0;
                if (!hud_gauge[p].drawn && x1 - x0 >= HUD_GAUGE_FRAME) { hud_gauge[p].drawn = 1; hud_gauge[p].slide = slide; }
                else if (hud_gauge[p].drawn && kept_known) slide = hud_gauge[p].slide;
            }
            else if (!hud_key(k) && (kept < 0 || hud_kept[kept].still < 3)) dialogs = !hud_kept_like(k, x0, x1, y0, y1);
            if (!g_fi_replaying && layout == 1 && k != HUD_SPARKLE && (kept_known || cy > 1.f / 3))
                hud_kept_note(kept, k, (y0 + y1) * .5f, (x0 + x1) * .5f, (x1 - x0) * .5f, (y1 - y0) * .5f);
        }
    }
    const int left_block = not_hud ? 0 : layout == 2 ? (y0 + y1) * .5f > 1.f / 3 && !ui_in_wide_stack(x0, x1, y0, y1) : layout && (kept_known || (cy > 1.f / 3 && !dialogs));
    if (kept_known) { x0 += slide; x1 += slide; }   /* (placed as at rest; its slide after) */
    *msy = sy; *msx = sx;
    *moy = left_block || cy > 1.f / 3 ? ey - sy : cy < -1.f / 3 ? sy - ey : 0.f;
    *mox = left_block || ux < -1.f / 3 ? sx - ex : ux > 1.f / 3 ? ex - sx : 0.f;
    {   /* "Hearts and energy size" below 1 (albw/screen.cpp albw_hud_size_now: in play and behind its menus): what goes to
           the view's left side smaller, toward its corner: across toward the view's edge, up or down toward the top or
           bottom edge (or its middle, in the middle third). (The action prompt and the counters at the right keep the
           game's size.) */
        extern float albw_hud_size_now(void);
        const float k = albw_hud_size_now();
        if (k < .999f && left_block) {
            const float ay = ey;
            const float ax = left_block || ux < -1.f / 3 ? -ex : ux > 1.f / 3 ? ex : ux * sx;
            *msy *= k; *moy = *moy * k + ay * (1.f - k);
            *msx *= k; *mox = *mox * k + ax * (1.f - k);
        }
    }
    {   /* The port's HUD layout (albw/screen.cpp albw_hud_layout: in play, and behind the Items and Gear screens, where the
           game draws its HUD as in play and it stays where it is in play; drawn at the 3DS's places there, it moved back
           to the lower left behind them, 2026-12-09, the user's clip): each piece at its place (the HUD tab's grid,
           albw_hud_place: a corner, or the middle of the top or bottom edge), moved as a whole by its box as the game
           placed it the frame before. The left side's block (the hearts, the energy gauge): at the top its top (the
           gauge's, or the hearts' without the gauge) 4 pixels below the view's top; at the bottom its bottom where the
           game has it in play (also where the game has slid it up); at the right or in the middle, as far in from that
           edge as the game has it from the left, or about the middle. The game's counts at its upper right (the rupees
           rolling, and the like) the same way, past what stacks before them in their place. The lower right (the action
           prompt) keeps its place. */
        extern int g_fi_replaying;
        { extern float albw_hud_size_now(void); hud_layout_frame(sx * albw_hud_size_now()); }
        if (layout) {
            const float margin = 4.f / 120.f;
            if (left_block) {
                const int place = albw_hud_place(0);
                if (place < 0) return 3;   /* (left out: Hidden) */
                /* at the top the gauge and the hearts each along the view's top (the hearts beside the gauge's top,
                   not its bottom, where the game has them: 2026-12-10, the user's clip at 22 s); the gauge is the column
                   at the left edge (its pieces' middles 0.8 or more across from the middle) once it is drawn (gauge_shown),
                   the keys below them, the rest the hearts */
                extern uint32_t pica_tex_key(void);
                const uint32_t tkey = pica_tex_key();
                const int column = (y0 + y1) * .5f >= .8f, tall = x1 - x0 >= .45f, sparkle = tkey == HUD_SPARKLE, key = hud_key(tkey);
                const int gauge = !key && column && (tall || gauge_shown);   /* (gauge_shown: its pieces short of 0.45 too) */
                if (!g_fi_replaying && !sparkle && !glow) {
                    float top = x1, bot = x0, left = y1, right = y0;   /* (the game's units) */
                    hud_envelope(tkey, &top, &bot, &left, &right);   /* (a beat's reach: hud_envelope) */
                    left_drawn_now = 1; if (kept_known) held_now = 1;
                    if (!key && column && tall) gauge_seen_now = 1;
                    if (key) {
                        if (top > kk_top_now) kk_top_now = top;
                        if (bot < kk_bot_now) kk_bot_now = bot;
                    } else {
                        const int beating = (R(0x08E) & 15) == 9 && R(0x082) == 0x00200010u;   /* (the beating heart's glow: 32 x 16, LA4) */
                        if (gauge) { if (top > ll_top_now) ll_top_now = top; }
                        else if (!beating && top > hh_top_now) hh_top_now = top;
                        if (gauge) { if (right < ga_r_now) ga_r_now = right; }
                        else if (!beating && bot < hh_bot_now) hh_bot_now = bot;
                        if (bot < ll_bot_now) ll_bot_now = bot;
                        if (left > hb_l_now) hb_l_now = left;
                        if (!beating && bot < hb_vb_now) hb_vb_now = bot;
                        if (right < hb_r_now) hb_r_now = right;
                    }
                }
                /* (a key at the top: its top at the hearts' (and the gauge's) bottom, as placed) */
                const float block = (ll_top > hh_top ? ll_top : hh_top) - hb_vb;
                float at = key ? (kk_top > -1e8f && hb_vb < 1e8f ? kk_top + block : -1e9f) : gauge ? ll_top : hh_top;
                const int back = kept_known && !key && !held_prev && hh_top_held > -1e8f;   /* (not there the frame before) */
                if (back) at = gauge ? ll_top_held : hh_top_held;
                /* the first hearts, at the left edge, taken for the gauge (a file without it loaded after one with it, for
                   gauge_shown's 30 frames): one row, they keep the game's line */
                if (!key && ll_top > -1e8f && hh_top > -1e8f && fabsf(ll_top - hh_top) < .04f) at = ll_top > hh_top ? ll_top : hh_top;
                /* (from here as placed, at the size they have now) */
                const float bot = back ? ll_bot_held : ll_bot;
                if (place < 3) { if (at > -1e8f) *mox = ex - margin - at * *msx; }
                else if (bot < 1e8f) *mox = -ex + (.044f - bot) * *msx;   /* (the hearts' bottom in play: 0.956 of the way down) */
                /* its slide: down as the game has it, at the view's top up instead; none behind the Items and Gear screens (up there) */
                if (kept_known) *mox += slide <= 0.f || place < 3 ? slide * *msx : 0.f;
                if (kept_known && slide > 0.f && place < 3) *mox += slide * *msx;
                if (place % 3 && hb_l > -1e8f && hb_r < 1e8f) {
                    const float both = (hb_l + hb_r) * *msy + 2.f * *moy;   /* (its edges as placed, added up) */
                    *moy -= place % 3 == 2 ? both : both * .5f;
                }
            } else if (layout == 2 && cy >= -1.f / 3 && cy <= 1.f / 3 && !top_dim_seen[g_fi_replaying ? 1 : 0]) {   /* the Items and Gear screens' description */
                extern int albw_equip_panel(float *k, float *oy, float *ox);
                float k = 1.f, oy = 0.f, ox = 0.f;
                if (albw_equip_panel(&k, &oy, &ox)) { *msy = sy * k; *msx = sx * k; *moy = oy; *mox = ox; }
            } else if (sign) {   /* the floor's sign: clear of what the player has at the upper left */
                extern float albw_hud_size_now(void); extern float albw_hud_height(int place);
                const float k = albw_hud_size_now();
                if (albw_hud_place(0) == 0 && ga_in > 0.f) {   /* the hearts and the gauge: below the hearts, beside the gauge */
                    *mox = ex - margin - hh_high * sx * k - margin - HUD_SIGN_TOP * sx;
                    *moy = ey - ga_in * sy * k - margin * .6f - HUD_SIGN_LEFT * sy;
                } else {   /* below it all */
                    const float h = albw_hud_height(0);
                    if (h > 0.f) *mox = ex - margin - h - margin - HUD_SIGN_TOP * sx;
                }
            } else if (ux > 1.f / 3 && cy < -1.f / 3) {   /* the upper right: the game's counts */
                const int place = albw_hud_place(3);
                if (place < 0) return 3;
                if (!g_fi_replaying) {
                    const float top = x1 * *msx + *mox, bot = x0 * *msx + *mox, left = y1 * *msy + *moy, right = y0 * *msy + *moy;
                    if (top > cn_t_now) cn_t_now = top; if (bot < cn_b_now) cn_b_now = bot;
                    if (left > cn_l_now) cn_l_now = left; if (right < cn_r_now) cn_r_now = right;
                }
                if (!(cn_t > -1e8f) || !(cn_l > -1e8f)) return 3;   /* (its first frame: where it goes is known from the next) */
                const float stack = albw_hud_stack(3);
                *mox += place < 3 ? -stack : stack - (cn_t + cn_b);   /* (at the bottom as far up as the game has it down) */
                if (place % 3 != 2) *moy -= place % 3 == 0 ? cn_l + cn_r : (cn_l + cn_r) * .5f;
            }
        }
    }
    {   /* the HUD's upper right (a course's timer): its box as placed, this frame's (pica_top_hud_timer) */
        extern int g_fi_replaying;
        if (!g_fi_replaying && cx > 1.f / 3 && cy < -1.f / 3) {
            if (hud_tr_frame != g_pica_ui_frame) { hud_tr_frame = g_pica_ui_frame; hud_tr[0] = hud_tr[2] = 1e9f; hud_tr[1] = hud_tr[3] = -1e9f; }
            const float px0 = x0 * sx + *mox, px1 = x1 * sx + *mox, py0 = y0 * sy + *moy, py1 = y1 * sy + *moy;
            if (px0 < hud_tr[0]) hud_tr[0] = px0; if (px1 > hud_tr[1]) hud_tr[1] = px1;
            if (py0 < hud_tr[2]) hud_tr[2] = py0; if (py1 > hud_tr[3]) hud_tr[3] = py1;
        }
    }
    if (told) { extern uint32_t g_pica_list_va; extern uint64_t pica_vsgen_key(void); extern uint32_t pica_tex_key(void); extern int g_fi_replaying;
                fprintf(stderr, "uidbg: box x %.3f..%.3f y %.3f..%.3f w %.1f..%.1f scale %.3f %.3f edges %.3f %.3f -> off %.3f %.3f (slid %.3f size %.3f) (%u vertices, tex %08x key %08x dim %08x fmt %u, frame %u, list %08x, shader %016llx, blend %08x, world aspect %.3f, color buffer %08x%s)\n",
                        x0, x1, y0, y1, w0, w1, sx, sy, ex, ey, *mox, *moy, slide, *msx, count, R(0x085) << 3, pica_tex_key(), R(0x082), R(0x08E) & 15, g_pica_ui_frame, g_pica_list_va, (unsigned long long)pica_vsgen_key(), R(0x101), pica_world_aspect(),
                        (R(0x11D) & 0x0fffffffu) << 3, g_fi_replaying ? ", a picture between" : "");
                static uint64_t uni_seen[16]; static int uni_n;   /* PWR_ALBW_UIDBG_UNI=1: each shader's float uniforms, once */
                const uint64_t key = pica_vsgen_key(); int known = 0;
                for (int i = 0; i < uni_n; i++) known |= uni_seen[i] == key;
                if (!known && uni_n < 16 && getenv("PWR_ALBW_UIDBG_UNI")) {
                    uni_seen[uni_n++] = key;
                    fprintf(stderr, "uidbg: shader %016llx uniforms:", (unsigned long long)key);
                    for (int i = 0; i < 96; i++) fprintf(stderr, " c%d(%g %g %g %g)", i, pica_vs_cf[i].x, pica_vs_cf[i].y, pica_vs_cf[i].z, pica_vs_cf[i].w);
                    fprintf(stderr, " bool %04x int0 %08x\n", R(0x2B0) & 0xffff, R(0x2B1));
                } }
    if (frame_across) {   /* a talk window's frame: where it is in the view, for the HUD pieces the port places (#9) */
        extern int g_fi_replaying; extern void albw_dialog_note(float lo, float hi);
        if (!g_fi_replaying) albw_dialog_note(x0 * *msx + *mox, x1 * *msx + *mox);
    }
    return 1;
}
/* pica_vk.c / pica_gl.c: a panel's vertices as they are sent, its pattern's texture coordinates extended (each moved as
   its place would be at the panel's own shape: about the anchor, by its stretch over its shape) */
void pica_top_ui_extend(Vtx *v, uint32_t n, const UiExtend *e) {
    if (e->push) for (uint32_t i = 0; i < n; i++) {   /* the vertices on its box's edges moved 20 clip units out */
        const float w = v[i].pos.w;
        if (!(w > 1e-6f)) continue;
        const float x = v[i].pos.x / w, y = v[i].pos.y / w, m = 1e-3f;
        if (x <= e->box[0] + m) v[i].pos.x = (e->box[0] - 20.f) * w; else if (x >= e->box[1] - m) v[i].pos.x = (e->box[1] + 20.f) * w;
        if (y <= e->box[2] + m) v[i].pos.y = (e->box[2] - 20.f) * w; else if (y >= e->box[3] - m) v[i].pos.y = (e->box[3] + 20.f) * w;
    }
    if (!e->on) return;
    for (uint32_t i = 0; i < n; i++) {
        if (!(v[i].pos.w > 1e-6f)) continue;
        const float dx = (v[i].pos.x / v[i].pos.w - e->ax) * (e->kx - 1.f), dy = (v[i].pos.y / v[i].pos.w - e->ay) * (e->ky - 1.f);
        for (int u = 0; u < 3; u++) for (int c = 0; c < 2; c++) v[i].uv[u][c] += e->gx[u][c] * dx + e->gy[u][c] * dy;
    }
}
static void job_raster(int id, int n) {
    for (size_t i = 0; i < ntris; i++) raster(&tris[3 * i], &tris[3 * i + 1], &tris[3 * i + 2], id, n);
}

/* PWR_DRAWDBG=<hex color-buffer address>[,<hex vertex shader entry or ffffffff>[,<after seconds>[,<count>]]]: print the
   state of the first <count> (default 400) matching draws into that target (0 = any), and their first shaded vertices when they are
   shaded on the CPU (shaded != 0). PWR_DRAWDBG_BOX=1: one `box:` line per draw (needs PWR_VK_CPU_VS=1). PWR_DRAWDBG_TEX=<hex va>[-<hex va>]: only draws sampling a texture at that address (range) on unit 0, 1 or 2 */
static int force_dd;   /* PWR_SKIP_DUMP: print the draws PWR_SKIP selects (once, in one frame) instead of dropping them */
static void draw_debug(uint32_t n, int topo, const uint32_t *idx, int shaded) {
    {   /* PWR_FRAMESIG=1 (a test): one line per top-screen frame, each draw as <target>/<shader entry>/<texture 0>/<count>/
           then hashes of its float uniforms, its texture and combiner registers, all its registers, the lighting and fog
           LUTs, and the vertices it reads: what of the game's commands changes from frame to frame (2026-12-10: in a
           flicker, nothing did, and the renderer's placement did) */
        static int on = -1; if (on < 0) on = getenv("PWR_FRAMESIG") != NULL;
        if (on) {
            extern unsigned g_gsp_top_swaps;
            static unsigned frame = ~0u; static char line[32768]; static size_t len;
            if (frame != g_gsp_top_swaps) {
                if (len) fprintf(stderr, "framesig %u:%s\n", frame, line);
                frame = g_gsp_top_swaps; len = 0; line[0] = 0;
            }
            uint32_t hu = 2166136261u, hr = 2166136261u;
            const uint8_t *u = (const uint8_t *)pica_vs_cf;
            for (size_t i = 0; i < sizeof pica_vs_cf; i++) hu = (hu ^ u[i]) * 16777619u;
            static const uint16_t regs[] = { 0x080, 0x081, 0x082, 0x083, 0x085, 0x08E, 0x092, 0x095, 0x09A, 0x09D, 0x0C0, 0x0C1, 0x0C2, 0x0C3, 0x0C8, 0x0C9, 0x0CA, 0x0CB, 0x100, 0x101 };
            for (size_t i = 0; i < sizeof regs / sizeof regs[0]; i++) { const uint32_t v = R(regs[i]); for (int k = 0; k < 4; k++) hr = (hr ^ ((v >> (8 * k)) & 0xff)) * 16777619u; }
            uint32_t hall = 2166136261u, hlut = 2166136261u;   /* (every register but the vertex buffers' and the command buffer's; the LUTs) */
            for (uint32_t r = 0x040; r < 0x200; r++) { const uint32_t v = R(r); for (int k = 0; k < 4; k++) hall = (hall ^ ((v >> (8 * k)) & 0xff)) * 16777619u; }
            { const uint8_t *l = (const uint8_t *)light_lut; for (size_t i = 0; i < sizeof light_lut; i++) hlut = (hlut ^ l[i]) * 16777619u;
              l = (const uint8_t *)fog_lut; for (size_t i = 0; i < sizeof fog_lut; i++) hlut = (hlut ^ l[i]) * 16777619u; }
            uint32_t hv = 2166136261u;   /* the vertices it reads (buffers 0-2) and where from */
            for (int vb = 0; vb < 3; vb++) {
                const uint32_t stride = (R(0x205 + 3 * vb) >> 16) & 0xff, vbase = vtx_va(R(0x203 + 3 * vb));
                hv = (hv ^ vbase) * 16777619u;
                if (stride && R(0x203 + 3 * vb)) for (uint32_t i = 0; i < nvlist; i++) for (uint32_t k = 0; k < stride; k++) hv = (hv ^ rd8(vbase + vlist_index[i] * stride + k)) * 16777619u;
            }
            if (len + 80 < sizeof line)
                len += (size_t)snprintf(line + len, sizeof line - len, " %x/%x/%x/%u/%08x/%08x/%08x/%08x/%08x", (cbuf >> 12) & 0xfff, R(0x2BA) & 0xffff,
                                        pa_to_va(R(0x085) << 3), n, hu, hr, hall, hlut, hv);
            static long ue = -2, un;   /* PWR_FRAMESIG_UNI=<hex entry>,<count>: that draw's float uniforms and textures, once a frame */
            if (ue == -2) { const char *e = getenv("PWR_FRAMESIG_UNI"); ue = -1; if (e) { ue = strtol(e, NULL, 16); const char *c = strchr(e, ','); un = c ? atol(c + 1) : 0; } }
            static unsigned uframe = ~0u;
            if (ue >= 0 && (long)(R(0x2BA) & 0xffff) == ue && (long)n == un && uframe != g_gsp_top_swaps) {
                uframe = g_gsp_top_swaps;
                fprintf(stderr, "frameuni %u: tex %08x %08x %08x", uframe, pa_to_va(R(0x085) << 3), pa_to_va(R(0x095) << 3), pa_to_va(R(0x09D) << 3));
                for (int i = 0; i < 96; i++) fprintf(stderr, " c%d=%g,%g,%g,%g", i, pica_vs_cf[i].x, pica_vs_cf[i].y, pica_vs_cf[i].z, pica_vs_cf[i].w);
                fputc('\n', stderr);
            }
        }
    }
    static int stat = -1;   /* PWR_DRAWSTAT=1 (a test): every 0.1 s, the draws since by target, vertex shader entry and geometry stage */
    if (stat < 0) stat = getenv("PWR_DRAWSTAT") != NULL;
    if (stat) {
        static uint32_t key[64], cnt[64]; static int nk; static double last;
        struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); double now = (double)ts.tv_sec + ts.tv_nsec * 1e-9;
        extern uint32_t g_pica_list_va;
        uint32_t k = (g_pica_list_va >> 24) << 24 | (R(0x229) & 3) << 20 | (R(0x2BA) & 0xffff);   /* (the command buffer's top byte)*/
        int i = 0; while (i < nk && key[i] != k) i++;
        if (i == nk && nk < 64) { key[nk] = k; cnt[nk++] = 0; }
        if (i < 64) cnt[i]++;
        if (now - last >= 0.1) {
            fprintf(stderr, "drawstat:"); for (int j = 0; j < nk; j++) fprintf(stderr, " %02x/%x/%x:%u", key[j] >> 24, (key[j] >> 20) & 3, key[j] & 0xffff, cnt[j]); fputc('\n', stderr);
            nk = 0; last = now;
        }
    }
    static char *dd = (char *)1; static uint32_t dd_addr, dd_entry = ~0u; static double dd_after, dd_t0; static int left = 400;
    if (dd == (char *)1) {
        dd = getenv("PWR_DRAWDBG");
        if (dd) {
            char *e; dd_addr = (uint32_t)strtoul(dd, &e, 16);
            if (*e == ',') { dd_entry = (uint32_t)strtoul(e + 1, &e, 16); if (*e == ',') dd_after = strtod(e + 1, &e); if (*e == ',') left = atoi(e + 1); }
            struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); dd_t0 = (double)ts.tv_sec + ts.tv_nsec * 1e-9;
        }
    }
    static long dd_tex = -2, dd_tex_hi;
    if (dd_tex == -2) { const char *e = getenv("PWR_DRAWDBG_TEX"); dd_tex = -1;
                        if (e) { dd_tex = strtol(e, NULL, 16); const char *d = strchr(e, '-'); dd_tex_hi = d ? strtol(d + 1, NULL, 16) : dd_tex + 1; } }
    #define IN_TEX(r) ((long)pa_to_va(R(r) << 3) >= dd_tex && (long)pa_to_va(R(r) << 3) < dd_tex_hi)
    int tex_ok = dd_tex < 0 || IN_TEX(0x085) || IN_TEX(0x095) || IN_TEX(0x09D);
    {   /* PWR_DRAWDBG_LIST=<hex lo>-<hex hi>: only draws read from a command buffer there */
        static long ll = -2, lh; if (ll == -2) { const char *e = getenv("PWR_DRAWDBG_LIST"); ll = -1; if (e) { ll = strtol(e, NULL, 16); const char *d = strchr(e, '-'); lh = d ? strtol(d + 1, NULL, 16) : ll + 1; } }
        extern uint32_t g_pica_list_va; if (ll >= 0 && ((long)g_pica_list_va < ll || (long)g_pica_list_va >= lh)) tex_ok = 0;
    }
    #undef IN_TEX
    int dd_hit = force_dd || (dd && left > 0 && (dd_addr == 0 || dd_addr == cbuf) && tex_ok && (dd_entry == ~0u || dd_entry == (R(0x2BA) & 0xffff)));
    if (dd_hit && dd_after > 0) {
        struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
        dd_hit = (double)ts.tv_sec + ts.tv_nsec * 1e-9 - dd_t0 >= dd_after;
    }
    if (dd_hit && shaded && getenv("PWR_DRAWDBG_BOX")) {   /* one line per draw: screen box (x/w, y/w) of the shaded vertices */
        left--;
        float x0 = 1e30f, x1 = -1e30f, y0 = 1e30f, y1 = -1e30f, w0 = 1e30f, w1 = -1e30f, z0 = 1e30f, z1 = -1e30f; int fin = 0;
        for (uint32_t i = 0; i < n; i++) { Vtx *v = &vcache[idx[i]]; if (!(fabsf(v->pos.w) > 1e-6f)) continue;
            float sx = v->pos.x / v->pos.w, sy = v->pos.y / v->pos.w, sz = v->pos.z / v->pos.w; fin++;
            if (sz < z0) z0 = sz; if (sz > z1) z1 = sz;
            if (sx < x0) x0 = sx; if (sx > x1) x1 = sx; if (sy < y0) y0 = sy; if (sy > y1) y1 = sy; if (v->pos.w < w0) w0 = v->pos.w; if (v->pos.w > w1) w1 = v->pos.w; }
        fprintf(stderr, "box: tgt=%08x entry=%x n=%u tex0=%08x box=[%.2f %.2f]-[%.2f %.2f] w=[%.1f %.1f] blend=%x depth=%x z/w=[%.6f %.6f] map %x scale %g offset %g dfmt %x\n", cbuf, R(0x2BA) & 0xffff, n,
                pa_to_va(R(0x085) << 3), x0, y0, x1, y1, w0, w1, R(0x100), R(0x107), z0, z1, R(0x06D), f24(R(0x04D)), f24(R(0x04E)), R(0x116));
        (void)fin;
        if (getenv("PWR_DRAWDBG_UNI")) {   /* PWR_DRAWDBG_UNI=<first>,<last>: float uniforms c<first>..c<last> of this draw */
            int u0 = 0, u1 = 0; sscanf(getenv("PWR_DRAWDBG_UNI"), "%d,%d", &u0, &u1);
            for (int i = u0; i <= u1 && i < 96; i++) fprintf(stderr, "box:   c%d=(%g %g %g %g)\n", i, cf[i].x, cf[i].y, cf[i].z, cf[i].w);
        }
        {   /* model-space bounds of attribute 0 when it is 3 or 4 floats (PWR_DRAWDBG_BOX): raw size of the mesh */
            uint32_t afmt = R(0x201), nsz = (afmt >> 2) & 3; float mn[3] = { 1e30f, 1e30f, 1e30f }, mx[3] = { -1e30f, -1e30f, -1e30f };
            uint32_t stride = (R(0x205) >> 16) & 0xff, off = R(0x203), vbase = vtx_va(off); int okf = (afmt & 3) == 3 && nsz >= 2 && stride;
            if (okf) for (uint32_t i = 0; i < nvlist; i++) { uint32_t vi = vlist_index[i]; for (int k = 0; k < 3; k++) { uint32_t w = rd32(vbase + vi * stride + 4 * (uint32_t)k); float v; memcpy(&v, &w, 4); if (v < mn[k]) mn[k] = v; if (v > mx[k]) mx[k] = v; } }
            fprintf(stderr, "box:   model x[%.2f %.2f] y[%.2f %.2f] z[%.2f %.2f] stride=%u fmt=%x\n", mn[0], mx[0], mn[1], mx[1], mn[2], mx[2], stride, afmt & 0xf);
        }
        return;
    }
    if (dd_hit) {
        left--;
        fprintf(stderr, "drawdbg: n=%u topo=%d nattr=%u entry=%x idx[0..2]=%u,%u,%u\n", n, topo, pica_num_attrs(), R(0x2BA) & 0xffff, idx[0], n > 1 ? idx[1] : 0, n > 2 ? idx[2] : 0);
        fprintf(stderr, "    tex1 dim=%x addr=%08x fmt=%x param=%x lod=%x  tex2 dim=%x addr=%08x fmt=%x param=%x lod=%x  t0 param=%x lod=%x\n",
                R(0x092), pa_to_va(R(0x095) << 3), R(0x096), R(0x093), R(0x094), R(0x09A), pa_to_va(R(0x09D) << 3), R(0x09E), R(0x09B), R(0x09C),
                R(0x083), R(0x084));
        fprintf(stderr, "    regs cull=%x vp=%x,%x scissor=%x tex=%x t0 dim=%x addr=%x fmt=%x blend=%x/%x alpha=%x stencil=%x depth=%x lighting=%x tev0=%x,%x,%x,%x dscale=%x dofs=%x wbuf=%x logic=%x bcol=%x sop=%x\n",
                R(0x040), R(0x041), R(0x043), R(0x065), R(0x080), R(0x082), R(0x085), R(0x08E), R(0x100), R(0x101), R(0x104), R(0x105),
                R(0x107), R(0x08F), R(0x0C0), R(0x0C1), R(0x0C2), R(0x0C3), R(0x04D), R(0x04E), R(0x06D), R(0x102), R(0x103), R(0x106));
        {   static const uint16_t tev[6] = { 0xC0, 0xC8, 0xD0, 0xD8, 0xF0, 0xF8 };
            fprintf(stderr, "    tev");
            for (int t = 0; t < 6; t++) fprintf(stderr, " [%x %x %x %x %x]", R(tev[t]), R(tev[t] + 1), R(tev[t] + 2), R(tev[t] + 3), R(tev[t] + 4));
            fprintf(stderr, " buf=%x lightcfg=%x,%x,%x,%x lutsel=%x,%x,%x nlights=%x\n", R(0x0E0), R(0x1C3), R(0x1C4), R(0x1C6), R(0x1D0), R(0x1D1), R(0x1D2), R(0x1D3), R(0x1C2));
        }
        fprintf(stderr, "    attr base=%x fmt=%x,%x", R(0x200), R(0x201), R(0x202));
        for (int b = 0; b < 4; b++) fprintf(stderr, " buf%d=[%x %x %x]", b, R(0x203 + 3 * b), R(0x204 + 3 * b), R(0x205 + 3 * b));
        fprintf(stderr, " ib=%x first=%x vsin=%x perm=%x,%x scissor=%x,%x vpxy=%x imm_attrs=%x fb=%x,%x,%x,%x\n", R(0x227), R(0x22A), R(0x2B9), R(0x2BB), R(0x2BC), R(0x066), R(0x067), R(0x068), R(0x242), R(0x11C), R(0x11D), R(0x11E), R(0x117));
        if (getenv("PWR_DRAWDBG_UNIL")) {   /* PWR_DRAWDBG_UNIL=<first>,<last>: those float uniforms on one line, for diffing runs */
            int u0 = 0, u1 = 0; sscanf(getenv("PWR_DRAWDBG_UNIL"), "%d,%d", &u0, &u1);
            fprintf(stderr, "    uni:"); for (int i = u0; i <= u1 && i < 96; i++) fprintf(stderr, " c%d=(%g %g %g %g)", i, cf[i].x, cf[i].y, cf[i].z, cf[i].w); fputc('\n', stderr);
        }
        if (getenv("PWR_DRAWDBG_RAW")) {   /* raw vertex data of buffer 0: guest address, FNV-1a hash of every vertex, first PWR_DRAWDBG_RAW vertices as words */
            uint32_t stride = (R(0x205) >> 16) & 0xff, vbase = vtx_va(R(0x203)), cnt = (uint32_t)atoi(getenv("PWR_DRAWDBG_RAW")), h = 2166136261u;
            if (stride) for (uint32_t i = 0; i < nvlist; i++) for (uint32_t b = 0; b < stride; b++) h = (h ^ rd8(vbase + vlist_index[i] * stride + b)) * 16777619u;
            fprintf(stderr, "    raw: vbase=%08x stride=%u nv=%u hash=%08x\n", vbase, stride, nvlist, h);
            for (uint32_t i = 0; stride && i < cnt && i < nvlist; i++) { fprintf(stderr, "    raw[%u]:", vlist_index[i]);
                for (uint32_t b = 0; b + 4 <= stride; b += 4) fprintf(stderr, " %08x", rd32(vbase + vlist_index[i] * stride + b)); fputc('\n', stderr); }
        }
        if (getenv("PWR_DRAWDBG_VS")) {   /* vertex shader words from the entry point and the first float uniforms */
            uint32_t e = R(0x2BA) & 0xffff;
            fprintf(stderr, "    vs@%x:", e); for (uint32_t i = 0; i < 12; i++) fprintf(stderr, " %08x", pica_vs_prog[(e + i) & 4095]);
            fprintf(stderr, "\n    swz10-17:"); for (int i = 0x10; i < 0x18; i++) fprintf(stderr, " %08x", pica_vs_prog[4096 + i]);
            fprintf(stderr, "\n    cf8-9: (%g %g %g %g) (%g %g %g %g)", cf[8].x, cf[8].y, cf[8].z, cf[8].w, cf[9].x, cf[9].y, cf[9].z, cf[9].w);
            fprintf(stderr, "\n    cf0-7:"); for (int i = 0; i < 8; i++) fprintf(stderr, " (%g %g %g %g)", cf[i].x, cf[i].y, cf[i].z, cf[i].w);
            fprintf(stderr, " outmap=%x,%x,%x outmask=%x\n", R(0x050), R(0x051), R(0x052), R(0x2BD));
        }
        for (uint32_t i = 0; shaded && i < 3 && i < n; i++) { Vtx *v = &vcache[idx[i]];
            fprintf(stderr, "    pos %g %g %g %g col %g %g %g %g uv %g %g\n", v->pos.x, v->pos.y, v->pos.z, v->pos.w, v->col.x, v->col.y, v->col.z, v->col.w, v->uv[0][0], v->uv[0][1]); }
    }
}

/* frame_interp.c: the draw about to be made is a piece of the circle closing on Mario as he loses a life (its two circles'
   128x128 A4 textures, or the black round it: 24 vertices of the 8x8 texture), by their textures' sizes and formats
   first, then their content (pica.c tex_key) */
int pica_iris_draw(void) {
    if (!(R(0x080) & 1)) return 0;
    const uint32_t dim = R(0x082), fmt = R(0x08E) & 15;
    const int circle = dim == 0x00800080u && fmt == 11, black = dim == 0x00080008u && fmt == 10 && R(0x228) == 24;
    if (!circle && !black) return 0;
    extern uint32_t pica_tex_key(void);
    const uint32_t k = pica_tex_key();
    return circle ? k == 0xed7fc8edu || k == 0x0d7b4b9fu : k == 0xdc38d7a7u;
}
unsigned long long g_gs_draws;   /* draws with the geometry shader stage enabled (not implemented) */
/* A world draw on a world map with its first vertex in a HUD group at a side (pica_ui_world_place): shaded on the CPU, so
   the renderer has all its corners. One vertex of each world draw there is shaded for it. */
static int screen_quad_probe_last;   /* (pica_screen_quad: the draw being sent is one) */
/* A flat quad over the whole top screen drawn with depth test (A Link Between Worlds clears its loading screen's picture
   so at times, with no memory fill: a black quad at one depth over all of the 3DS's screen): taken for the world, it was
   squeezed to the 3DS's part of a wider view, and what the game had drawn beside it stayed. The loading fairy, kept at the
   view's lower right corner, piled up there frame after frame, bright and doubled, for two seconds after loading (the
   user's clip at 21:9, 2026-12-09; at 5:3 a sliver of it at the right edge). Such a draw (at most 8 vertices, every one at
   one w, together covering the 3DS's screen) is shaded on the CPU and laid across the whole view (pica_screen_quad). */
static float screen_quad_k = 1.f;   /* (its scale across the view: 1 for one over the whole screen) */
/* ...and a flat quad made to cover the camera's whole picture, centered on it and the same fraction of the screen both
   ways (x and y in clip units), with or without depth test: the Hint Glasses' tint (4 vertices at one w, no depth test,
   2026-12-10, the user's clip at 1:41). The camera's zoom (albw/screen.cpp ZoomOut, its frustum widened) shrank it to that
   fraction of the view, a dark box in the middle of the picture; stretched by the fraction's inverse it covers the view
   again. (Not the interface's: the layouts' camera, c0 (0, 0, cot, 0), w about 1508.) */
static int mist_like(void) {   /* a blended draw without depth test or stencil, textured */
    return !(R(0x107) & 1) && (R(0x100) >> 8 & 1) && (R(0x101) >> 16 & 0xFF) == 0x16 && !(R(0x105) & 1) && (R(0x080) & 1);
}
static int screen_quad_probe(void) {
    {   /* PWR_SQPROBE=1 (a test): each top-screen world draw's extent in clip units, its vertices and w, once per
           shader, texture and vertex count (what a layer over the picture is that screen_quad_probe does not take);
           PWR_SQPROBE=<s>: from that many seconds after the first top-screen draw */
        static int on = -1; static double from, t0; if (on < 0) { const char *e = getenv("PWR_SQPROBE"); on = e != NULL; if (e) from = atof(e);
                                                                 struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); t0 = (double)ts.tv_sec + ts.tv_nsec * 1e-9; }
        if (on && from > 0.) { struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); if ((double)ts.tv_sec + ts.tv_nsec * 1e-9 - t0 < from) on = 2; else on = 1; }   /* (PWR_SQPROBE=<s>: from then on) */
        static uint64_t seen[256]; static int ns;
        if (on == 1 && albw_single() && nvlist && nvlist <= 4096 && f24(R(0x041)) == 120.f && f24(R(0x043)) == 200.f && !pica_overlay_replaying() && ns < 256) {
            const uint64_t key = (uint64_t)(R(0x2BA) & 0xffff) << 48 ^ (uint64_t)R(0x085) << 16 ^ nvlist;
            int dup = 0; for (int i = 0; i < ns; i++) dup |= seen[i] == key;
            if (!dup) {
                seen[ns++] = key;
                job_shade(0, 1);
                float x0 = 1e9f, x1 = -1e9f, y0 = 1e9f, y1 = -1e9f, w0 = 1e30f, w1 = 0.f; int bad = 0;
                for (uint32_t i = 0; i < nvlist; i++) {
                    const Vtx *v = &vcache[vlist_slot[i]];
                    if (!(v->pos.w > 1e-6f)) { bad++; continue; }
                    const float x = v->pos.x / v->pos.w, y = v->pos.y / v->pos.w;
                    if (x < x0) x0 = x; if (x > x1) x1 = x; if (y < y0) y0 = y; if (y > y1) y1 = y;
                    if (v->pos.w < w0) w0 = v->pos.w; if (v->pos.w > w1) w1 = v->pos.w;
                }
                extern uint32_t pica_tex_key(void);
                fprintf(stderr, "sqprobe: vs %x tex %08x key %08x %ux%u fmt %u, %u vertices (%d behind), x %.3f..%.3f y %.3f..%.3f w %.2f..%.2f, depth %u blend %08x cb %08x param %08x lod %08x units %x (0x080 %08x); 1: %08x %ux%u fmt %u param %08x lod %08x; 2: %08x %ux%u fmt %u param %08x lod %08x\n",
                        R(0x2BA) & 0xffff, R(0x085) << 3, (R(0x080) & 1) ? pica_tex_key() : 0u, R(0x082) >> 16, R(0x082) & 0xffff, R(0x08E) & 15, nvlist, bad,
                        x0, x1, y0, y1, w0, w1, R(0x107) & 1, R(0x101), (R(0x11D) & 0x0fffffffu) << 3, R(0x083), R(0x084), R(0x080) & 7, R(0x080),
                        R(0x095) << 3, R(0x092) >> 16, R(0x092) & 0xffff, R(0x096) & 15, R(0x093), R(0x094),
                        R(0x09D) << 3, R(0x09A) >> 16, R(0x09A) & 0xffff, R(0x09E) & 15, R(0x09B), R(0x09C));
            }
        }
    }
    if (!albw_single() || (R(0x100) & 3) == 3 || f24(R(0x041)) != 120.f || f24(R(0x043)) != 200.f ||
        !nvlist || nvlist > 64 || pica_overlay_replaying()) return 0;
    /* ...and a curved one (9 to 64 vertices, its w within half again of the nearest): the swirl of a fissure's crossing
       between Hyrule and Lorule (48 vertices about the camera, 0.66 of the screen both ways at the camera's zoom 0.7: at
       21:9 a box of it in the middle of the swirl around it, 2026-12-10, the user's state and clip at 2:31). Shading such
       a draw to tell is not done for every small draw of the world: each mesh (its shader, texture and vertex buffer)
       is looked at once, and only one found to be such a layer is shaded again. */
    static uint64_t mesh_key[512]; static signed char mesh_is[512];
    uint64_t mkey = 0; int mslot = -1;
    if (nvlist > 8) {
        mkey = ((uint64_t)(R(0x2BA) & 0xffff) << 48) ^ ((uint64_t)R(0x085) << 20) ^ ((uint64_t)(R(0x200) + R(0x203)) << 7) ^ nvlist;
        mslot = (int)((mkey ^ mkey >> 17 ^ mkey >> 31) & 511);
        if (mesh_key[mslot] == mkey && mesh_is[mslot] == 0) return 0;
        /* (first its first vertex alone: such a layer lies just before the camera, w 2 to 2.5 where the world is 5 and
           more; most of the world's small draws, their buffers new each frame, stop here) */
        const uint32_t all = nvlist; nvlist = 1; job_shade(0, 1); nvlist = all;
        const float w = vcache[vlist_slot[0]].pos.w;
        if (!(w > 1e-6f) || (w > 4.f && !mist_like())) return 0;
    }
    {   /* PWR_SQSTAT=1 (a test): how many draws of 9 to 64 vertices are shaded to look at, each second */
        static int st = -1; static unsigned shaded, skipped; static double last;
        if (st < 0) st = getenv("PWR_SQSTAT") != NULL;
        if (st && nvlist > 8) {
            shaded++;
            struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); const double now = (double)ts.tv_sec + ts.tv_nsec * 1e-9;
            if (now - last >= 1.0) { fprintf(stderr, "sqstat: %u curved candidates shaded in %.1f s\n", shaded, now - last); shaded = 0; last = now; }
            (void)skipped;
        }
    }
    const int depth = R(0x107) & 1;
    if (!depth) {
        const V4 *c0 = &pica_vs_cf[0];
        if (c0->x == 0.f && c0->y == 0.f && c0->z > 0.f && c0->w == 0.f) return 0;
    }
    job_shade(0, 1);
    float x0 = 1e9f, x1 = -1e9f, y0 = 1e9f, y1 = -1e9f, w0 = 1e30f, w1 = 0.f;
    for (uint32_t i = 0; i < nvlist; i++) {
        const Vtx *v = &vcache[vlist_slot[i]];
        if (!(v->pos.w > 1e-6f)) return 0;
        const float x = v->pos.x / v->pos.w, y = v->pos.y / v->pos.w;
        if (x < x0) x0 = x; if (x > x1) x1 = x;
        if (y < y0) y0 = y; if (y > y1) y1 = y;
        if (v->pos.w < w0) w0 = v->pos.w; if (v->pos.w > w1) w1 = v->pos.w;
    }
    const int flat = w1 <= w0 * 1.01f, curved = nvlist > 8;
    screen_quad_k = 1.f;
    const int whole = !curved && depth && x0 <= -.99f && x1 >= .99f && y0 <= -.99f && y1 >= .99f && flat;
    {   static int told; if (whole && told < 3) { told++; fprintf(stderr, "pica: a flat quad over the whole top screen with depth test (x %.2f..%.2f y %.2f..%.2f, %u vertices): laid across the view\n", x0, x1, y0, y1, nvlist); } }
    if (whole) return 1;
    const float hx = (x1 - x0) * .5f, hy = (y1 - y0) * .5f;
    const int shape = curved ? w1 <= w0 * 1.5f : flat;
    /* a curved one is put back at the 3DS's framing: as large as the camera zoom made it smaller (the fissure's two
       layers, 0.66 and 1.1 of the screen at zoom 0.6, both past the 3DS's edges at its own: one only filling the view
       left a box of it in the middle, and both were drawn once each frame, a mesh's two sizes) */
    if (curved) {
        extern float albw_zoom_factor(void);
        const float zf = albw_zoom_factor();
        /* The Lost Woods' mist (#33, 2026-12-19, the reporter's picture at zoom 0.7): a see-through sheet of 48 vertices
           about the camera, without depth test, as far off as the ground (w 19 to 23) and 1.27 times the 3DS's own view
           both ways. The camera zoomed out, or a wider view, saw past its edges: a lighter box in the middle of the
           picture. Laid over the view when it covers the 3DS's frame and not all of this one, never smaller. */
        if (mist_like()) {
            const float native = 400.f / 240.f, au = pica_world_aspect();
            const float nv = zf > 1.f ? 1.f / zf : 1.f, na = nv * (au > native + .01f ? native / au : 1.f);
            const int mist = fabsf(x0 + x1) < .05f * hx && fabsf(y0 + y1) < .05f * hy && w1 <= w0 * 1.5f && w0 < 500.f && hx >= .97f * nv && hy >= .97f * na;   /* (x runs up the screen, y across it) */
            if (mslot >= 0) { mesh_key[mslot] = mkey; mesh_is[mslot] = mist; }
            extern void albw_world_scale(float *msx, float *msy);
            float sx = 1.f, sy = 1.f; albw_world_scale(&sx, &sy);   /* (how the world is placed in a wider view: the sheet with it) */
            if (!mist || fminf(hx, hy) * fminf(sx, sy) >= 1.f) return 0;   /* (it covers the view as it is) */
            screen_quad_k = fmaxf(1.f, fmaxf(1.f / hx, 1.f / hy) * 1.02f);
            static int told; if (told < 3) { told++; fprintf(stderr, "pica: a mist over the 3DS's whole picture, %.3f by %.3f of the screen (%u vertices): %.2f times larger, over the view\n", hx, hy, nvlist, screen_quad_k); }
            return 1;
        }
        if (shape && w0 < 500.f && fabsf(x0 + x1) < .02f && fabsf(y0 + y1) < .02f && hx >= .3f && fabsf(hx - hy) < .03f * hx) {
            screen_quad_k = zf > 1.f ? zf : 2.f / (hx + hy) > 1.f ? 2.f / (hx + hy) : 1.f;
            if (mslot >= 0) { mesh_key[mslot] = mkey; mesh_is[mslot] = 1; }
            { extern void albw_crossing_note(void); albw_crossing_note(); }   /* (a fissure's crossing: the camera zoom held off, albw/screen.cpp) */
            static int told; if (told < 4) { told++; fprintf(stderr, "pica: a curved layer about the camera, %.3f of the screen (%u vertices): %.2f times larger, across the view\n", .5f * (hx + hy), nvlist, screen_quad_k); }
            return 1;
        }
        if (mslot >= 0 && !(mesh_key[mslot] == mkey && mesh_is[mslot] == 1)) { mesh_key[mslot] = mkey; mesh_is[mslot] = 0; }   /* (one found such stays so) */
        return 0;
    }
    { static int lg = -1; if (lg < 0) lg = getenv("PWR_SQLOG") != NULL; static unsigned nn;   /* (PWR_SQLOG=1: the curved ones looked at, a test) */
      if (lg && curved && w0 < 500.f && hx > .25f && nn++ < 400) fprintf(stderr, "sqlog: %u vertices x %.3f..%.3f y %.3f..%.3f w %.2f..%.2f tex %08x\n", nvlist, x0, x1, y0, y1, w0, w1, R(0x085) << 3); }
    if (shape && w0 < 500.f && fabsf(x0 + x1) < .02f && fabsf(y0 + y1) < .02f && hx >= .3f && hx < .99f && fabsf(hx - hy) < .03f * hx) {
        screen_quad_k = 2.f / (hx + hy);
        static int told; if (told < 3) { told++; fprintf(stderr, "pica: a flat quad over the camera's whole picture, %.3f of the screen (%u vertices, %s depth test): stretched across the view\n", .5f * (hx + hy), nvlist, depth ? "with" : "no"); }
        return 1;
    }
    /* ...and a flat layer without depth test over all of the 3DS's own picture, of another shape than the camera's: the
       final battle's flash and darkening as Yuga Ganon is struck (two quads before him, larger up the screen than across,
       sized to cover the game's own framing as its camera closes in). The camera zoom (its frustum widened) and a wider
       view left the view's sides bright beside a dark middle, the dark ~60% of a 21:9 view at zoom 0.6 (2026-12-16, the
       user's state). One that covers the 3DS's frame (its half-extents there: the zoom's 1/factor, and across that over
       the camera's widening) is made as large as covers the view, about its middle, never smaller. */
    if (!depth && flat && nvlist >= 4 && w0 < 500.f && fabsf(x0 + x1) < .05f * hx && fabsf(y0 + y1) < .05f * hy) {
        extern float albw_zoom_factor(void);
        const float zf = albw_zoom_factor(), native = 400.f / 240.f, au = pica_world_aspect();
        const float nv = zf > 1.f ? 1.f / zf : 1.f, na = nv * (au > native + .01f ? native / au : 1.f);
        if (hx >= .97f * nv && hy >= .97f * na && (hx < 1.f || hy < 1.f)) {
            screen_quad_k = fmaxf(1.f / hx, 1.f / hy);
            static int told; if (told < 3) { told++; fprintf(stderr, "pica: a flat layer over the 3DS's whole picture, %.3f by %.3f of the screen (%u vertices, no depth test): %.2f times larger, over the view\n", hx, hy, nvlist, screen_quad_k); }
            return 1;
        }
    }
    return 0;
}
float pica_screen_quad_k(void) { return screen_quad_k; }
/* pica.c, before a draw: whether it is the top screen's dim, the game's 8x8 black (dc38d7a7, L4) as one quad over its
   whole screen (a dialog's, the pause's over the Items and Gear screens). Shaded here to tell (only such a texture's
   draws are); the draw itself starts over after. */
static int whole_quad(int indexed, float half, float *alpha, float *light) {   /* one quad over the whole of a screen: its least alpha, its most color */
    if (imm_active || f24(R(0x041)) != 120.f || f24(R(0x043)) != half) return 0;
    const uint32_t n = R(0x228);
    if (n < 3 || n > 6) return 0;
    const uint32_t first = R(0x22A), ib = R(0x227), ibase = vtx_va(ib & 0x0fffffff);
    const int idx16 = (int)(ib >> 31);
    if (++draw_stamp == 0) { memset(vstamp, 0, sizeof vstamp); draw_stamp = 1; }
    nvlist = 0;
    for (uint32_t i = 0; i < n; i++) {
        const uint32_t v = indexed ? (idx16 ? rd16(ibase + 2 * i) : rd8(ibase + i)) : first + i, slot = indexed ? v : i;
        if (vstamp[slot] != draw_stamp) { vstamp[slot] = draw_stamp; vlist_index[nvlist] = v; vlist_slot[nvlist++] = slot; }
    }
    job_shade(0, 1);
    float x0 = 1e9f, x1 = -1e9f, y0 = 1e9f, y1 = -1e9f, a = 1.f, l = 0.f;
    for (uint32_t i = 0; i < nvlist; i++) {
        const Vtx *v = &vcache[vlist_slot[i]];
        if (!(v->pos.w > 1e-6f)) return 0;
        const float x = v->pos.x / v->pos.w, y = v->pos.y / v->pos.w;
        if (x < x0) x0 = x; if (x > x1) x1 = x;
        if (y < y0) y0 = y; if (y > y1) y1 = y;
        if (v->col.w < a) a = v->col.w;
        l = fmaxf(l, fmaxf(v->col.x, fmaxf(v->col.y, v->col.z)));
    }
    if (alpha) *alpha = a;
    if (light) *light = l;
    return x0 <= -.99f && x1 >= .99f && y0 <= -.99f && y1 >= .99f;
}
static int whole_black(int indexed, float half, float *alpha) {
    if (!albw_single() || !(R(0x080) & 1) || R(0x082) != 0x00080008u || (R(0x08E) & 15) != 10) return 0;
    if (imm_active || f24(R(0x041)) != 120.f || f24(R(0x043)) != half || R(0x228) > 6) return 0;
    extern uint32_t pica_tex_key(void);
    return pica_tex_key() == 0xdc38d7a7u && whole_quad(indexed, half, alpha, NULL);
}
/* pica.c, before a draw without a texture: how far it blackens the whole top screen (its alpha), 0 if it does not (the plain
   black sheet the game fades with as it leaves an area; it draws one of another color, solid, in every picture) */
float pica_fade_draw(int indexed) {
    float a = 0.f, l = 1.f;
    return whole_quad(indexed, 200.f, &a, &l) && l < .05f ? a : 0.f;
}
int pica_top_dim_draw(int indexed) { return whole_black(indexed, 200.f, NULL); }
/* pica.c, before a draw: whether it paints the whole touch screen over in that black, solid (its vertices' alpha, and
   the fourth combiner's constant it takes its color from: a dialog's dim there is the same quad at 0.78) */
int pica_touch_cover_draw(int indexed) {
    float a = 0.f;
    return whole_black(indexed, 160.f, &a) && a > .995f && R(0x0DB) >> 24 == 0xffu;
}
int pica_screen_quad(void) { return screen_quad_probe_last; }
static int ui_world_probe(void) {
    extern int albw_map_shown(void); extern int pica_overlay_replaying(void);
    if (!albw_single() || !ui_ngroups || !(R(0x107) & 1) || (R(0x100) & 3) == 3 || f24(R(0x041)) != 120.f || f24(R(0x043)) != 200.f ||
        pica_overlay_replaying() || !nvlist || !albw_map_shown()) return 0;
    const float au = pica_world_aspect(), g = au > 1.7f ? au * (240.f / 400.f) : 1.f;   /* (the camera widened, or the 3DS's) */
    if (!(au > 1.6f && au < 8.f)) return 0;
    const uint32_t all = nvlist; nvlist = 1; job_shade(0, 1); nvlist = all;
    const Vtx *v = &vcache[vlist_slot[0]];
    if (!(v->pos.w > 1e-6f)) return 0;
    const float x = v->pos.x / v->pos.w * g, y = v->pos.y / v->pos.w * g * g;
    float dx, dy;
    return ui_world_group(x, x, y, y, &dx, &dy);
}
void pica_sw_draw(int indexed) {
    {   /* PWR_SKIP_TEX=<hex>: drop the draws with that texture (its address register, 0x085), to see what they are */
        static int st = -1; static uint32_t tex;
        if (st < 0) { const char *e = getenv("PWR_SKIP_TEX"); st = e != NULL; if (e) tex = (uint32_t)strtoul(e, NULL, 16); }
        if (st && R(0x085) == tex) return;
    }
    {   /* PWR_SKIP_BLEND=<hex>: drop the draws with that blend function (0x101), to see what they are */
        static int sb = -1; static uint32_t bl;
        if (sb < 0) { const char *e = getenv("PWR_SKIP_BLEND"); sb = e != NULL; if (e) bl = (uint32_t)strtoul(e, NULL, 16); }
        if (sb && R(0x101) == bl && (R(0x100) >> 8 & 1)) return;
    }
    {   /* PWR_SKIP_ENTRY=<hex>[,r]: drop the draws with that vertex shader entry (0x2BA); r: only those the port replays (pica.c) */
        static int se = -1, ronly; static uint32_t ev;
        if (se < 0) { const char *e = getenv("PWR_SKIP_ENTRY"); se = e != NULL; if (e) { ev = (uint32_t)strtoul(e, NULL, 16); ronly = strchr(e, 'r') != NULL; } }
        if (se && (R(0x2BA) & 0xffff) == ev && (!ronly || pica_overlay_replaying())) return;
    }
    {   /* PWR_SKIP_STENCIL=<hex>: drop the draws with that stencil test (0x105) */
        static int ss = -1; static uint32_t sv;
        if (ss < 0) { const char *e = getenv("PWR_SKIP_STENCIL"); ss = e != NULL; if (e) sv = (uint32_t)strtoul(e, NULL, 16); }
        if (ss && R(0x105) == sv) return;
    }
    {   /* PWR_SKIP=<first>-<last>: drop those draws of every game frame (counted from each top-screen swap), to find
           which draw makes an artifact by bisection */
        static int lo = -2, hi; static unsigned frame, n;
        if (lo == -2) { const char *e = getenv("PWR_SKIP"); lo = -1; if (e) { lo = atoi(e); const char *d = strchr(e, '-'); hi = d ? atoi(d + 1) : lo; } }
        if (lo >= 0) {
            extern unsigned g_gsp_top_swaps;
            if (frame != g_gsp_top_swaps) { frame = g_gsp_top_swaps; n = 0; }
            int i = (int)n++;
            static int dump = -1, dumped_frame = -1; if (dump < 0) dump = getenv("PWR_SKIP_DUMP") ? atoi(getenv("PWR_SKIP_DUMP")) : 0;
            force_dd = 0;
            if (i >= lo && i <= hi) {
                if (!dump) return;
                /* dump: the frame numbered PWR_SKIP_DUMP (top-screen swaps since boot) */
                if ((int)frame == dump || dumped_frame == (int)frame) { dumped_frame = (int)frame; force_dd = 1; fprintf(stderr, "skipdump: frame %u draw %d\n", frame, i); }
            }
        }
    }
    if (R(0x229) & 3) { g_gs_draws++; static int once; if (!once && getenv("PWR_VK_TRACE")) { once = 1; fprintf(stderr, "sw: geometry-shader draw: 0x229=%08x topo=%u n=%u\n", R(0x229), (R(0x25E) >> 8) & 3, R(0x228)); } }
    fb_w = R(0x11E) & 0x7ff; fb_h = ((R(0x11E) >> 12) & 0x3ff) + 1;
    cbuf = pa_to_va((R(0x11D) & 0x0fffffff) << 3); dbuf = pa_to_va((R(0x11C) & 0x0fffffff) << 3);
    cfmt = (int)((R(0x117) >> 16) & 7); dfmt = (int)(R(0x116) & 3);
    if (cfmt > 4) cfmt = 0;
    if (!cbuf || !fb_w || !fb_h) {
        static int once; if (!once) { once = 1; fprintf(stderr, "pica: draw dropped, bad target 0x11D=%08x 0x11E=%08x\n", R(0x11D), R(0x11E)); }
        return;
    }
    cull_mode = (int)(R(0x040) & 3);
    uint32_t n = imm_active ? imm_n : R(0x228), first = imm_active ? 0 : R(0x22A), ib = R(0x227);
    uint32_t ibase = vtx_va(ib & 0x0fffffff);
    int idx16 = (int)(ib >> 31), topo = (int)((R(0x25E) >> 8) & 3);
    if (n > 65536) return;
    static uint32_t idx[65536];   /* cache slot of each vertex in draw order */
    if (++draw_stamp == 0) { memset(vstamp, 0, sizeof vstamp); draw_stamp = 1; }
    nvlist = 0;
    for (uint32_t i = 0; i < n; i++) {
        uint32_t v = indexed ? (idx16 ? rd16(ibase + 2 * i) : rd8(ibase + i)) : first + i, slot = indexed ? v : i;
        idx[i] = slot;
        if (vstamp[slot] != draw_stamp) { vstamp[slot] = draw_stamp; vlist_index[nvlist] = v; vlist_slot[nvlist++] = slot; }
    }
    /* (the touch screen's replays are shaded here for their boxes, pica.c pica_overlay_skip; the course HUD's placing pass
       needs none, its groups placed by the viewport: on the GPU, as the rest. Shaded here for each picture it was ~1.5 ms
       of a Steam Deck's GX thread a picture, 2026-12-07) */
    extern int pica_hud_placing(void);
#ifdef __aarch64__
    vb_draw();
#endif
    screen_quad_probe_last = screen_quad_probe();
    if (!screen_quad_probe_last && pica_vk_enabled() && pica_vk_gpu_vs() && pica_vk_vs_ready() && !pica_top_ui() && (!pica_overlay_replaying() || pica_hud_placing()) && !ui_world_probe()) { draw_debug(n, topo, idx, 0); pica_vk_draw(NULL, vlist_index, vlist_slot, nvlist, idx, n, topo); return; }
    if (screen_quad_probe_last) ;   /* (shaded already) */
    else if (nvlist < 128) job_shade(0, 1); else pool_run(job_shade);   /* waking the pool costs more than a small draw */
    draw_debug(n, topo, idx, 1);
    if (pica_vk_enabled()) { pica_vk_draw(vcache, vlist_index, vlist_slot, nvlist, idx, n, topo); return; }
    Vtx *vb = vcache;
    ntris = 0;
    #define V(i) (&vb[idx[i]])
    if (topo == 1) { for (uint32_t i = 2; i < n; i++) { if (i & 1) triangle(V(i - 1), V(i - 2), V(i)); else triangle(V(i - 2), V(i - 1), V(i)); } }
    else if (topo == 2) { for (uint32_t i = 2; i < n; i++) triangle(V(0), V(i - 1), V(i)); }
    else { for (uint32_t i = 0; i + 2 < n; i += 3) triangle(V(i), V(i + 1), V(i + 2)); }
    #undef V
    if (ntris) pool_run(job_raster);
}

/* ---- save states: the GPU's registers and what was uploaded through them (between command lists) ---- */
void pica_state_save(SBuf *b) {
    sb_put(b, pica_regs, sizeof(uint32_t) * 0x300);
    sb_put(b, pica_vs_prog, sizeof pica_vs_prog); sb_u32(b, prog_ptr); sb_u32(b, swz_ptr);
    sb_put(b, pica_vs_cf, sizeof pica_vs_cf); sb_u32(b, uni_idx); sb_put(b, uni_buf, sizeof uni_buf); sb_u32(b, uni_n);
    sb_put(b, fixed_attr, sizeof fixed_attr); sb_u32(b, fixed_idx); sb_put(b, fixed_buf, sizeof fixed_buf); sb_u32(b, fixed_n);
    sb_put(b, light_lut, sizeof light_lut); sb_put(b, fog_lut, sizeof fog_lut); sb_u32(b, lut_idx); sb_u32(b, lut_type); sb_u32(b, fog_idx);
}
void pica_state_load(SRd *r) {
    sr_get(r, pica_regs, sizeof(uint32_t) * 0x300);
    sr_get(r, pica_vs_prog, sizeof pica_vs_prog); prog_ptr = sr_u32(r); swz_ptr = sr_u32(r);
    sr_get(r, pica_vs_cf, sizeof pica_vs_cf); uni_idx = sr_u32(r); sr_get(r, uni_buf, sizeof uni_buf); uni_n = sr_u32(r);
    sr_get(r, fixed_attr, sizeof fixed_attr); fixed_idx = sr_u32(r); sr_get(r, fixed_buf, sizeof fixed_buf); fixed_n = sr_u32(r);
    sr_get(r, light_lut, sizeof light_lut); sr_get(r, fog_lut, sizeof fog_lut); lut_idx = sr_u32(r); lut_type = sr_u32(r); fog_idx = sr_u32(r);
    imm_n = 0;
    pica_vs_version++; light_lut_version++;   /* uploaded again, and the vertex shaders looked up again */
}
