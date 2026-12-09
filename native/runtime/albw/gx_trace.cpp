// PWR_ALBW_GXQ_TRACE=1: the game's GPU request queue (nngx's command list at *(0x41cfa0 + 0xa0)) at each request it issues
// (0x28c638) and each completion interrupt's handler (PSC0 0x1072e8, PSC1 0x1072ec, PPF 0x1072e4, P3D 0x107218, DMA
// 0x28aee8): running/stop flags, count, issued and completed, and the entry about to complete. A debugging aid.
#include "albw.h"
#include "cpu.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace {
constexpr uint32_t State = 0x41cfa0;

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
    rt_add_call_hook(0x28c638, [](CPU* c) { Show("issue", c); });
    rt_add_call_hook(0x1072e8, [](CPU* c) { Show("PSC0", c); });
    rt_add_call_hook(0x1072ec, [](CPU* c) { Show("PSC1", c); });
    rt_add_call_hook(0x1072e4, [](CPU* c) { Show("PPF", c); });
    rt_add_call_hook(0x107218, [](CPU* c) { Show("P3D", c); });
    rt_add_call_hook(0x28aee8, [](CPU* c) { Show("DMA", c); });
    rt_add_call_hook(0x28488c, [](CPU* c) { Show("run", c); });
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
    rt_add_call_hook(0x1cee48, [](CPU* c) {
        static bool told;
        const uint32_t obj = c->r[0];
        if (!told) { told = true; std::fprintf(stderr, "vsync: frame controller %08x, %u vblanks a frame -> %u\n", obj, rd32(obj + 0x5c), want); }
        wr32(obj + 0x5c, want);
    });
}
