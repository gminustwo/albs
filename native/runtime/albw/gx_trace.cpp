// PWR_ALBW_GXQ_TRACE=1: the game's GPU request queue (nngx's command list at *(0x41cfa0 + 0xa0)) at each request it issues
// (0x28c638) and each completion interrupt's handler (PSC0 0x1072e8, PSC1 0x1072ec, PPF 0x1072e4, P3D 0x107218, DMA
// 0x28aee8): running/stop flags, count, issued and completed, and the entry about to complete. A debugging aid.
#include "albw.h"
#include "cpu.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace {
constexpr GameAddr State{0x41cfa0};   // (the North American game's addresses here; the running release's: release.h)

void Show(const char* what, CPU* c) {
    const uint32_t q = rd32(State + 0xa0);
    if (!q) { std::fprintf(stderr, "gxq: %s lr=%08x (no list)\n", what, c->r[14]); return; }
    const uint32_t count = rd32(q + 0x20), issued = rd32(q + 0x24), done = rd32(q + 0x28), entries = rd32(q + 0x18);
    const uint32_t e = entries + done * 28;
    std::fprintf(stderr, "gxq: %-5s run %u auto %u stop %u list %08x count %u issued %u done %u next-done type %u flags %u %u\n",
                 what, rd8(State + 0x11), rd8(State + 0x12), rd8(State + 0x18), q, count, issued, done,
                 done < 0x400 ? rd8(e) : 255, done < 0x400 ? rd8(e + 1) : 255, done < 0x400 ? rd8(e + 2) : 255);
}
}  // namespace

extern "C" void albw_gx_trace_install(void) {
    if (!std::getenv("PWR_ALBW_GXQ_TRACE")) return;
    rt_add_call_hook(Rel(0x28c638), [](CPU* c) { Show("issue", c); });
    rt_add_call_hook(Rel(0x1072e8), [](CPU* c) { Show("PSC0", c); });
    rt_add_call_hook(Rel(0x1072ec), [](CPU* c) { Show("PSC1", c); });
    rt_add_call_hook(Rel(0x1072e4), [](CPU* c) { Show("PPF", c); });
    rt_add_call_hook(Rel(0x107218), [](CPU* c) { Show("P3D", c); });
    rt_add_call_hook(Rel(0x28aee8), [](CPU* c) { Show("DMA", c); });
    rt_add_call_hook(Rel(0x28488c), [](CPU* c) { Show("run", c); });
    std::fprintf(stderr, "gxq: tracing the GPU request queue\n");
}

// PWR_ALBW_HOOKLOG=<hex addr>,... (a test, for finding the game's functions): each function's first 12 calls with
// distinct r0, their r0-r3 and lr
extern "C" void albw_hooklog_install(void) {
    const char* e = std::getenv("PWR_ALBW_HOOKLOG");
    if (!e) return;
    for (const char* p = e; *p;) {
        char* end;
        const uint32_t a = static_cast<uint32_t>(std::strtoul(p, &end, 16));
        if (end == p) break;
        p = *end == ',' ? end + 1 : end;
        rt_add_call_hook(a, [](CPU* c) {
            static uint32_t seen[64][13];
            const uint32_t a = c->r[15];   // (the hooked function's address)
            const uint32_t slot = (a >> 2) & 63;
            uint32_t* s = seen[slot];
            if (s[0] >= 12) return;
            for (uint32_t i = 1; i <= s[0]; i++) if (s[i] == c->r[0]) return;
            s[++s[0]] = c->r[0];
            std::fprintf(stderr, "hooklog: %06x r0 %08x r1 %08x r2 %08x r3 %08x lr %08x\n", a, c->r[0], c->r[1], c->r[2],
                         c->r[3], c->r[14]);
            // PWR_ALBW_HOOKLOG_FLOATS=<hex offset>:<count>: that many floats from r0 + offset too
            if (const char* f = std::getenv("PWR_ALBW_HOOKLOG_FLOATS"); f && c->r[0] >= 0x00100000u && c->r[0] < 0x20000000u) {
                char* x;
                const uint32_t off = static_cast<uint32_t>(std::strtoul(f, &x, 16));
                const int n = *x == ':' ? std::atoi(x + 1) : 8;
                for (int reg = 0; reg < 3; reg++) {   // (r0, r1 and r2 where they point into memory)
                    const uint32_t base = c->r[reg];
                    if (base < 0x00100000u || base >= 0x20000000u) continue;
                    std::fprintf(stderr, "hooklog:   r%d+%x:", reg, off);
                    for (int i = 0; i < n && i < 32; i++) {
                        float v;
                        const uint32_t w = rd32(base + off + 4u * static_cast<uint32_t>(i));
                        std::memcpy(&v, &w, 4);
                        std::fprintf(stderr, " %g", v);
                    }
                    std::fprintf(stderr, "\n");
                }
            }
        });
    }
}
// PWR_ALBW_VSYNC=<n> (a test): the game's frame controller (its frame wait, 0x1cee48: the object in r0) waits n vblanks a
// frame (+0x5c; the game's own: 2, 30 FPS). Logged once with the controller's address and its value.
extern "C" void albw_vsync_test_install(void) {
    const char* e = std::getenv("PWR_ALBW_VSYNC");
    if (!e) return;
    static uint32_t want = static_cast<uint32_t>(std::atoi(e));
    rt_add_call_hook(Rel(0x1cee48), [](CPU* c) {
        static bool told;
        const uint32_t obj = c->r[0];
        if (!told) { told = true; std::fprintf(stderr, "vsync: frame controller %08x, %u vblanks a frame -> %u\n", obj, rd32(obj + 0x5c), want); }
        wr32(obj + 0x5c, want);
    });
}

// PWR_ALBW_SNDTRACE=1 (a test): the sound library's wave-buffer queues (a voice's list at +0x30, its lock at +0x70; a
// buffer's next at +0x14, status byte at +0x11: 0 new, 1 queued, 2 playing, 3 done; its id at +0x12). Each append of a
// buffer that is already in its voice's list is logged with the list, and the voice's last DSP status updates.
namespace {
struct SndHist { uint32_t voice; uint32_t ev[8][4]; int n; };
SndHist g_snd[64];
SndHist* SndFor(uint32_t voice) {
    for (auto& h : g_snd) if (h.voice == voice) return &h;
    for (auto& h : g_snd) if (!h.voice) { h.voice = voice; return &h; }
    return &g_snd[voice % 64];
}
void SndNote(uint32_t voice, uint32_t a, uint32_t b, uint32_t c, uint32_t d) {
    SndHist* h = SndFor(voice);
    uint32_t* e = h->ev[h->n++ & 7]; e[0] = a; e[1] = b; e[2] = c; e[3] = d;
}
void SndList(const char* tag, uint32_t voice) {
    std::fprintf(stderr, "snd: %s voice %08x next-id %u sent %d:", tag, voice, rd32(voice + 4) & 0xFFFF, (int16_t)(rd32(voice + 0x34) & 0xFFFF));
    uint32_t n = rd32(voice + 0x30);
    for (int i = 0; i < 10 && n; i++) {
        std::fprintf(stderr, " %08x(id %u st %u)", n, rd32(n + 0x10) >> 16, (rd32(n + 0x10) >> 8) & 0xFF);
        const uint32_t nx = rd32(n + 0x14);
        if (nx == n) { std::fprintf(stderr, " ->itself"); break; }
        n = nx;
    }
    std::fprintf(stderr, "\n");
}
}
extern "C" void albw_snd_trace_install(void) {
    if (!std::getenv("PWR_ALBW_SNDTRACE")) return;
    rt_add_call_hook(Rel(0x3e14a0), [](CPU* c) {   // append: r0 the voice's holder (the voice at +0x68), r1 buffer
        const uint32_t voice = rd32(c->r[0] + 0x68), buf = c->r[1];
        SndNote(voice, 1, buf, (rd32(buf + 0x10) >> 8) & 0xFF, 0);
        static unsigned calls; if (++calls == 200) std::fprintf(stderr, "snd: 200 appends seen\n");
        bool in = false;
        uint32_t n = rd32(voice + 0x30);
        for (int i = 0; i < 64 && n; i++) { if (n == buf) { in = true; break; } const uint32_t nx = rd32(n + 0x14); if (nx == n) break; n = nx; }
        static int told;
        if (!in || told >= 8) return;
        told++;
        std::fprintf(stderr, "snd: buffer %08x appended again while in its voice's list (status %u, lr %08x)\n", buf,
                     (rd32(buf + 0x10) >> 8) & 0xFF, c->r[14]);
        SndList("before", voice);
        const SndHist* h = SndFor(voice);
        for (int i = 0; i < 8; i++) {
            const uint32_t* e = h->ev[(h->n + i) & 7];
            if (e[0] == 1) std::fprintf(stderr, "snd:   append %08x (status %u)\n", e[1], e[2]);
            else if (e[0] == 2) std::fprintf(stderr, "snd:   DSP status: sync %d (voice %d) playing id %u, last id %u\n",
                                             (int16_t)(e[1] >> 16), (int16_t)(e[1] & 0xFFFF), e[2], e[3]);
        }
    });
    rt_add_call_hook(Rel(0x3e1068), [](CPU* c) {   // the DSP's status for a voice: r0 the table, r1 its index, r2 status
        const uint32_t voice = rd32(rd32(c->r[0] + c->r[1] * 4 + 0x15dc) + 0x68), st = c->r[2];
        static unsigned calls; if (++calls == 200) std::fprintf(stderr, "snd: 200 DSP status updates seen\n");
        SndNote(voice, 2, ((rd32(st) & 0xFFFF0000u)) | (rd32(voice + 4) & 0xFFFF), rd32(st + 8) & 0xFFFF, rd32(st + 8) >> 16);
    });
    rt_add_call_hook(Rel(0x3de244), [](CPU* c) {   // a buffer cleared for reuse (r0): still in a voice's list?
        const uint32_t buf = c->r[0];
        static int told;
        if (told >= 8) return;
        for (const auto& h : g_snd) {
            if (!h.voice) continue;
            uint32_t n = rd32(h.voice + 0x30);
            bool in = false;
            for (int i = 0; i < 64 && n; i++) { if (n == buf) { in = true; break; } const uint32_t nx = rd32(n + 0x14); if (nx == n) break; n = nx; }
            if (!in) continue;
            told++;
            std::fprintf(stderr, "snd: buffer %08x cleared for reuse while in voice %08x's list (lr %08x)\n", buf, h.voice, c->r[14]);
            SndList("then", h.voice);
            for (int i = 0; i < 8; i++) {
                const uint32_t* e = h.ev[(h.n + i) & 7];
                if (e[0] == 1) std::fprintf(stderr, "snd:   append %08x (status %u)\n", e[1], e[2]);
                else if (e[0] == 2) std::fprintf(stderr, "snd:   DSP status: sync %d (voice %d) playing id %u, last id %u\n",
                                                 (int16_t)(e[1] >> 16), (int16_t)(e[1] & 0xFFFF), e[2], e[3]);
            }
        }
    });
    rt_add_call_hook(Rel(0x41a57c), [](CPU* c) {   // a stream's block loaded into slot r2 of each channel: r0 the stream player
        const uint32_t p = c->r[0], slot = c->r[2], nch = rd32(p + 0xfc);
        static int told;
        if (told >= 400 || nch > 8) return;
        told++;
        std::fprintf(stderr, "snd: stream %08x loads slot %u (%u channels):", p, slot, nch);
        for (uint32_t ch = 0; ch < nch && ch < 2; ch++) {
            std::fprintf(stderr, " ch%u [", ch);
            for (uint32_t k = 0; k < 6; k++) {
                const uint32_t b = p + ch * 0x340 + 0x138 + k * 0x18;
                std::fprintf(stderr, "%s%u:%u", k ? " " : "", rd32(b + 0x10) >> 16, (rd32(b + 0x10) >> 8) & 0xFF);
            }
            std::fprintf(stderr, "]");
        }
        std::fprintf(stderr, "\n");
    });
    std::fprintf(stderr, "snd: tracing wave-buffer queues\n");
}
