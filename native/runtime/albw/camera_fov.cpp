// The camera zoom without objects popping in at the edges (alinkbetweenscreens). The zoom (and the 16:9 view, which shows 1/15
// more of the level at the sides) scales the top screen's draws in clip space (pica_vk.c, albw_world_scale): the picture
// is right, but the game culls and switches objects on by its own field of view, so things beyond the 3DS's frame
// appeared only as they crossed it. Here the game's camera draws with a field of view wide enough for what the zoomed
// view shows, and the renderer scales every draw made with it back by the same factor: the picture is the same, and the
// game draws everything in it.
//
// The camera (Samus Returns USA): the one object with the vtable 0x6D1FD4; +0x4C is the horizontal field of view in
// degrees (45 in play, 28 in a save station; it eases to +0x70, which the camera logic sets). Each frame its manager
// (0x2EB3B0) runs the camera in use's update through its vtable (0x33715C for this kind, called at 0x2EB644: logic,
// easing, and keeping the view inside the room's camera limits; a Metroid's fight has a camera of another kind), copies
// its position and field of view, lets its modifiers change them (a fight's framing of the arena), and hands them to the
// scene's render camera (0x173A70, called at 0x2EB850, the field of view in s0), which keeps the field of view and what
// comes of it (the half-angle tangents, the culling cone's sine and cosine: RenderFov) and builds the projection. That
// call's s0 is widened on entry (a call hook, dispatch.cpp), so the scene is drawn and culled wider. The camera's limits
// and framing are worked out with the render camera's last field of view: on the manager's entry the render camera gets
// the game's own values back (the next set-up widens them again), so the camera stays where it is at zoom 1 (with the
// wider values it moved off that place near the room's edges, and rose in a fight: the user saw the focus drift).
// A field of view whose tangent is G times wider brings every projected point G times closer to the screen's center,
// so clip x and y times G give the same picture (albw_fov_gain, measured per draw from its projection).
#include <array>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <thread>
#include "albw.h"
#include "common/common_types.h"
#include "albw/presentation.h"
#include "cpu.h"
extern "C" {
#include "kernel.h"
}
extern "C" unsigned g_gsp_top_swaps;   /* gsp.c: game frames */
extern "C" double albw_test_clock(double t0);   /* input.c: the test clock */

namespace {

namespace P = ALBW::Presentation;

// (the North American game's addresses; the running release's: release.h)
constexpr GameAddr Vtable{0x6D1FD4};
constexpr std::array<GameAddr, 3> VtableWords{{{0x337450}, {0x5B1770}, {0x33629C}}};   // its words 1-3 (functions): this game, this version
constexpr GameAddr ManagerFn{0x2EB3B0};                           // the camera manager's frame (push {r4-sl, lr})
constexpr GameAddr UpdateFn{0x33715C}, UpdateReturn{0x2EB648};     // the camera's update, called by its manager
constexpr GameAddr SetViewFn{0x173A70}, SetViewReturn{0x2EB854};   // the render camera's set-up, called by the manager
constexpr u32 SetViewCamera = 0xD8;                             // in the set-up's r0: the render camera
constexpr u32 FovNow = 0x4C, FovTarget = 0x70, Size = 0x100;
constexpr float Rad = 3.14159265f / 180.f;
constexpr GameAddr GamePointer{0x76F314};                         // the game; Samus's entity through a handle (albw/cheats.h)
constexpr std::array<u32, 3> PlayerHandles{0xFC, 0xF0, 0xF4};

bool Valid(u32 address) { return address >= 0x00100000 && k_region_state(address) != 0; }
float Rf(u32 a) { u32 w = rd32(a); float f; std::memcpy(&f, &w, 4); return f; }
void Wf(u32 a, float f) { u32 w; std::memcpy(&w, &f, 4); wr32(a, w); }
bool Sane(float fov) { return fov > 1.f && fov < 170.f; }
// a field of view whose half-angle tangent is g times the given one's
float Widen(float fov, float g) { return std::fmin(2.f * std::atan(g * std::tan(fov * Rad * .5f)) / Rad, 170.f); }

struct {
    std::atomic<int> scan{0};      // 0 idle, 1 running, 2 done
    std::atomic<u32> found{0};
    std::atomic<u32> camera{0};    // set by the main thread, read by the hooks (game thread)
    std::atomic<u32> active{0};    // the camera its manager last updated (UpdateHook, game thread)
    double next_scan = 0;
    std::atomic<float> gain{1};    // wanted (eased), main thread -> hooks
    float eased = 1;
    double last_s = 0;
    int supported = -1;
    std::array<std::atomic<uint64_t>, 8> history{};   // (frame << 32 | gain's bits), 0 = none; read by the GX thread
    unsigned hist_n = 0;
    std::atomic<float> published_now{0};   // the game's own current field of view, for the renderer
    // game thread (hooks): the render camera and the fields of view last handed to it, the game's and the widened one
    u32 render = 0;
    float render_own = 0, render_wide = 0;
    // the view last set up (SetViewHook), as drawn: the eye and the game's own field of view, for the mouse's aim
    std::atomic<float> view_x{0}, view_y{0}, view_z{0}, view_fov{0};
    std::atomic<unsigned> view_frame{0};
} cam;

u32 FindCamera() {
    uint32_t base[64], size[64], state[64];
    const int n = k_region_list(base, size, state, 64);
    const u32 vtable = Vtable;   // (looked up once for the scan)
    for (int r = 0; vtable && r < n; ++r) {
        if ((state[r] != 5 && state[r] != 7) || base[r] < 0x08000000 || size[r] < Size) continue;
        for (u32 o = 0; o + Size <= size[r]; o += 4) {
            const u32 at = base[r] + o;
            if (rd32(at) == vtable && Sane(Rf(at + FovNow)) && Sane(Rf(at + FovTarget))) return at;
        }
    }
    return 0;
}

void Note(float gain) {
    u32 bits; std::memcpy(&bits, &gain, 4);
    cam.history[cam.hist_n++ % cam.history.size()].store(static_cast<uint64_t>(g_gsp_top_swaps) << 32 | bits, std::memory_order_release);
}

// The render camera's fields that come from its field of view f (as 0x19997C sets them): the half-angle tangents
// (+0x4C, and +0x48 over its aspect +0x64), f (+0x50), the vertical angle (+0x54, radians), and the culling cone (half
// the angle plus a degree: sine, cosine, 1 / cosine, cosine squared, tangent at +0x1D8..+0x1E8).
void RenderFov(u32 rc, float f) {
    const float aspect = Rf(rc + 0x64);
    if (!(aspect > .1f && aspect < 10.f)) return;
    const float t = std::tan(f * Rad * .5f), tv = t / aspect, m = (f * .5f + 1.f) * Rad, sn = std::sin(m), cs = std::cos(m);
    Wf(rc + 0x48, tv);
    Wf(rc + 0x4C, t);
    Wf(rc + 0x50, f);
    Wf(rc + 0x54, 2.f * std::atan(tv));
    Wf(rc + 0x1D8, sn);
    Wf(rc + 0x1DC, cs);
    Wf(rc + 0x1E0, 1.f / cs);
    Wf(rc + 0x1E4, cs * cs);
    Wf(rc + 0x1E8, sn / cs);
}

// On entry to the camera manager's frame, before any camera logic of the frame (a camera's own update, the modifiers
// the manager runs on the view): the render camera's fields as the game set them, where they are still the widened
// ones the last set-up made. The camera's limits and a fight's framing are worked out from them. With the wider values
// the view kept away from a room's edges (the user saw the focus drift), and in a Metroid's fight, whose camera is
// another kind (its update is not 0x33715C) framed by a modifier, the camera rose with the wider view: in ultrawide
// Samus stood at the bottom edge, cut off (2026-11-05, the user's video). The next set-up widens them again.
void ManagerHook(CPU*) {
    const u32 rc = cam.render;
    if (!rc || cam.render_wide == cam.render_own || !Valid(rc + 0x1EC)) return;
    if (std::fabs(Rf(rc + 0x50) - cam.render_wide) > 1e-3f) return;   // set since by someone else
    RenderFov(rc, cam.render_own);
}

// On entry to the camera's update from its manager: the camera of its kind in use (albw_camera_frame)
void UpdateHook(CPU* c) {
    if (c->r[14] == UpdateReturn && rd32(c->r[0]) == Vtable) cam.active.store(c->r[0], std::memory_order_relaxed);
}

// On entry to the render camera's set-up from the camera's manager: the field of view (s0) the manager hands it, from
// whichever camera and modifiers made the view, widened by the zoom's gain; and the eye (r1: x, y, z), the view as
// drawn, for the mouse's aim (albw_samus_view).
void SetViewHook(CPU* c) {
    if (c->r[14] != SetViewReturn) return;
    float own; std::memcpy(&own, &c->s[0], 4);
    if (!Sane(own)) return;
    const float g = cam.gain.load(std::memory_order_relaxed);
    cam.published_now.store(own, std::memory_order_relaxed);
    Note(g);
    const u32 rc = rd32(c->r[0] + SetViewCamera);
    const float wide = g > 1.f ? Widen(own, g) : own;
    cam.render = Valid(rc + 0x1EC) ? rc : 0;
    cam.render_own = own;
    cam.render_wide = wide;
    if (wide != own) std::memcpy(&c->s[0], &wide, 4);
    if (Valid(c->r[1] + 12)) {
        cam.view_x.store(Rf(c->r[1]), std::memory_order_relaxed);
        cam.view_y.store(Rf(c->r[1] + 4), std::memory_order_relaxed);
        cam.view_z.store(Rf(c->r[1] + 8), std::memory_order_relaxed);
        cam.view_fov.store(own, std::memory_order_relaxed);
        cam.view_frame.store(g_gsp_top_swaps, std::memory_order_release);
    }
}

} // namespace

// Each VBlank (main.c), on the main thread: find the camera, choose the gain the zoom asks for.
namespace {
// (a test) PWR_ALBW_HOOKLOG=<hex pc>,...: the first 400 calls at those points: r0-r11, sp, s0-s3 and the return address
std::atomic<int> hooklog_n{0};
double hooklog_t0;   // (the clock when the hooks went in, at the start)
void HookLog(CPU* c) {
    static double from = -1;   // PWR_ALBW_HOOKLOG_FROM=<s>: only that long after the start
    static int most;   // PWR_ALBW_HOOKLOG_MAX: the most calls logged (400)
    if (from < 0) { const char* e = std::getenv("PWR_ALBW_HOOKLOG_FROM"); from = e ? std::atof(e) : 0; e = std::getenv("PWR_ALBW_HOOKLOG_MAX"); most = e ? std::atoi(e) : 400; }
    if (from > 0 && albw_test_clock(hooklog_t0) < from) return;
    if (hooklog_n.fetch_add(1) >= most) return;
    float s[4]; std::memcpy(s, c->s, sizeof s);
    std::fprintf(stderr, "hooklog: pc %06x lr %06x r0 %08x r1 %08x r2 %08x r3 %08x r4 %08x r5 %08x r6 %08x r7 %08x r8 %08x r9 %08x r10 %08x r11 %08x sp %08x s0-s3 %g %g %g %g\n",
                 c->r[15], c->r[14], c->r[0], c->r[1], c->r[2], c->r[3], c->r[4], c->r[5], c->r[6], c->r[7], c->r[8], c->r[9], c->r[10], c->r[11], c->r[13], s[0], s[1], s[2], s[3]);
    static int dump_reg[2] = {-2, -1}, dump_bytes[2];   // PWR_ALBW_HOOKLOG_DUMP=<register>,<bytes>[,<register>,<bytes>]: the words there too
    if (dump_reg[0] == -2) { const char* e = std::getenv("PWR_ALBW_HOOKLOG_DUMP"); dump_reg[0] = -1; if (e) std::sscanf(e, "%d,%d,%d,%d", &dump_reg[0], &dump_bytes[0], &dump_reg[1], &dump_bytes[1]); }
    for (int d = 0; d < 2; ++d) {
        const int r = dump_reg[d];
        if (r < 0 || r >= 16 || !Valid(c->r[r]) || !Valid(c->r[r] + static_cast<u32>(dump_bytes[d]) - 4)) continue;
        std::fprintf(stderr, "hookdump: r%d %08x:", r, c->r[r]);
        for (int k = 0; k < dump_bytes[d] / 4; ++k) std::fprintf(stderr, " %08x", rd32(c->r[r] + 4 * static_cast<u32>(k)));
        std::fprintf(stderr, "\n");
    }
}
// Super Mario 3D Land (aLinkBetweenScreens): its world's camera set up for the whole view. The game hides every actor outside its
// camera's view (the Goombas, blocks, coins and platforms beside the 3DS's frame appeared and vanished at 85% of a 21:9
// view as Mario walked: 2026-12-05, the user's clip), and the wider picture came from squeezing its draws. Its perspective
// cameras are set up each frame by 0x265BC0 (r0 the projection, s0-s3 near, far, field of view and aspect; it keeps the
// half angle's sine, cosine and tangent and the aspect at +0xA0..+0xAC and builds the matrices from them); the scene's
// camera update calls it at 0x274638 (the course's camera and the title's, with the top screen's 400 / 240). There, with
// G the view's aspect over the 3DS's (over a world map's zoom, which shows 16:9's width): the aspect becomes the view's,
// and the field of view's half-angle tangent G times wider. The game culls by its field of view, not its aspect (a wider
// aspect alone, in its projection or in every 5/3 of its memory and code, left the culling as it was; a wider field of
// view kept every actor at the sides), so it now draws all of the view. The renderer brings the picture back to the
// game's own framing: a world draw's projection tells its aspect, so G (pica_world_aspect), and it is scaled by G up the
// screen and G^2 across. The HUD's camera is another. With "Draw only the 3DS's view" (wide_culling off) the game's own
// camera is kept. PWR_ALBW_WIDE_CAMERA=0: off (a test).
// The game reads its field of view back (0x2684B0: the set-up's +0x9C, in degrees; nine places), and two of them copy it
// into a camera's settings: a camera switch starts its blend from it (0x158CB4), and another camera starts from it
// (0x324334). They got the widened one, which the set-up then widened again: 45 degrees became 78 and eased back over a
// second each time Mario crossed into another camera's area or ground-pounded (2026-12-06, the user's clip). Just after
// those two reads (the dispatcher looks up returns too), the widened value becomes the game's own. The rest keep the
// widened one: the game culls with it (given the game's own, it hid the Goombas and blocks at the view's sides again),
// and the effects' camera is made from it (0x27B22C), as the world's.
constexpr u32 PerspectiveSet = 0x265BC0, CameraUpdateReturn = 0x27463C, FovRead = 0x2684B0;
constexpr std::array<u32, 2> FovCopies{{0x158CB8, 0x324338}};   // (the return addresses of those reads)
constexpr float Deg = 180.f / 3.14159265f;
struct FovPair { std::atomic<float> wide{0.f}, own{0.f}; };   // in degrees, as the read returns them
FovPair fov_pairs[4];   // (the latest widenings: a camera switch blends between two cameras)
std::atomic<unsigned> fov_next{0};
std::atomic<int> wide_camera_calls{0}, fov_copies_own{0};
void FovCopyHook(CPU* c) {
    float s0; std::memcpy(&s0, &c->s[0], 4);
    for (auto& p : fov_pairs) {
        const float w = p.wide.load(std::memory_order_acquire);
        if (w > 0.f && std::fabs(s0 - w) < 1e-3f) {
            const float own = p.own.load(std::memory_order_relaxed);
            std::memcpy(&c->s[0], &own, 4);
            static const bool told = std::getenv("PWR_ALBW_PROJLOG") != nullptr;
            if (told && fov_copies_own.fetch_add(1) < 20) std::fprintf(stderr, "projlog: at %06x the field of view read back as %.3f, given as %.3f\n", c->r[15], s0, own);
            return;
        }
    }
}
void NoteWidened(float own_rad, float wide_rad) {
    const float own = own_rad * Deg, wide = wide_rad * Deg;
    for (auto& p : fov_pairs) if (p.wide.load(std::memory_order_relaxed) == wide) return;
    FovPair& p = fov_pairs[fov_next.fetch_add(1, std::memory_order_relaxed) % 4];
    p.wide.store(0.f, std::memory_order_relaxed);
    p.own.store(own, std::memory_order_relaxed);
    p.wide.store(wide, std::memory_order_release);
}
constexpr u32 MapObjViewSet = 0x24DDF8, MapObjViewCall = 0x1C5994;   // (the map objects' view: its set-up, the call)
constexpr float MapObjFar = 3000.f;
void MapObjViewHook(CPU* c) {
    if (c->r[14] != MapObjViewCall + 4 || !P::wide_culling.load(std::memory_order_relaxed) ||
        P::original.load(std::memory_order_relaxed)) return;
    float far; std::memcpy(&far, &c->s[3], 4);
    if (far < MapObjFar) std::memcpy(&c->s[3], &MapObjFar, 4);
}
// A view taller than the 3DS's 5:3 (4:3 mode; 16:10 with Fill 16:10, which keeps 16:9's width) shows more above and
// below: its field of view up the screen V times the game's, V the narrowest view at its full height (ViewFloor: 16:9
// or 5:3) over the view's aspect, and the aspect the view's, so the width is the game's (or 16:9's). The renderer draws
// such a camera's picture as it is (pica_world_aspect below 5:3). Without "Draw only the 3DS's view" off as well.
// With "Draw only the 3DS's view" (wide_culling off), a wider view's aspect alone: the game culls with its own field of
// view, and what lies beside the 3DS's comes into sight as it comes within it (the renderer: the aspect's gain across
// only, pica_vk.c); a taller view keeps the 3DS's framing.
void PerspectiveHook(CPU* c) {
    if (c->r[14] != CameraUpdateReturn || P::original.load(std::memory_order_relaxed)) return;   // (3DS mode: the game's own)
    float a; std::memcpy(&a, &c->s[3], 4);
    if (!(std::fabs(a - P::NativeAspect) < 1e-3f)) return;
    const bool widen = P::wide_culling.load(std::memory_order_relaxed);
    const float zoom = P::world_zoom.load(std::memory_order_relaxed);
    const float want = P::view_aspect.load(std::memory_order_relaxed) / (zoom > 1.f ? zoom : 1.f);
    float fov; std::memcpy(&fov, &c->s[2], 4);
    if (!(fov > .01f && fov < 2.5f)) return;   // (radians)
    if (want > a + 1e-3f && want < 8.f) {   // wider
        if (!widen) { std::memcpy(&c->s[3], &want, 4); return; }
        const float g = want / a, wide = 2.f * std::atan(std::tan(fov * .5f) * g);
        if (!(wide < 3.f)) return;
        NoteWidened(fov, wide);
        std::memcpy(&c->s[3], &want, 4);
        std::memcpy(&c->s[2], &wide, 4);
        wide_camera_calls.fetch_add(1, std::memory_order_relaxed);
    } else if (want < a - 1e-3f && want > 1.f && widen) {   // taller
        const float v = P::ViewFloor() / want, tall = 2.f * std::atan(std::tan(fov * .5f) * v);
        if (!(v > 1.f && tall < 3.f)) return;
        NoteWidened(fov, tall);
        std::memcpy(&c->s[3], &want, 4);
        std::memcpy(&c->s[2], &tall, 4);
        wide_camera_calls.fetch_add(1, std::memory_order_relaxed);
    }
}
}
extern "C" void albw_camera_frame(double now) {
    {   static bool hooked;
        if (!hooked) { hooked = true;
            {
                // this game's code: a push at the set-up, a bl to it just before the camera update's return address
                const u32 call = rd32(CameraUpdateReturn - 4);
                const u32 bl = 0xEB000000u | (((PerspectiveSet - (CameraUpdateReturn - 4 + 8)) >> 2) & 0xFFFFFFu);
                const char* off = std::getenv("PWR_ALBW_WIDE_CAMERA");
                if ((rd32(PerspectiveSet) & 0xFFFF0000u) == 0xE92D0000u && call == bl && !(off && *off == '0') &&
                    rt_add_call_hook(PerspectiveSet, PerspectiveHook)) {
                    std::fprintf(stderr, "albw: the world's camera set up for the whole view (0x%06X)\n", PerspectiveSet);
                    // the reads that copy it into a camera: a bl to the read just before each return address
                    // (PWR_ALBW_OWN_FOV=0: left widened, a test)
                    const char* own = std::getenv("PWR_ALBW_OWN_FOV");
                    int copies = 0;
                    for (const u32 back : FovCopies) {
                        const u32 read = 0xEB000000u | (((FovRead - (back - 4 + 8)) >> 2) & 0xFFFFFFu);
                        if (rd32(back - 4) == read && !(own && *own == '0') && rt_add_call_hook(back, FovCopyHook)) copies++;
                    }
                    if (copies != static_cast<int>(FovCopies.size()))
                        std::fprintf(stderr, "albw: %d of the camera's copies of its field of view see the game's own (%s)\n", copies,
                                     own && *own == '0' ? "PWR_ALBW_OWN_FOV=0" : "not this game's code");
                    // The map objects' view (crates and the like: 0x1C5970 sets it up by 0x24DDF8, s2 its near 300, s3 its
                    // far 2000) reaches 3000: a crate 2000 from a camera high over the lift in 1-1 was left out until the
                    // camera came down, mid-view (2026-12-06, the user's clip; shown from 2500 on). Not the 10000 of the
                    // game's other two views: at 9x internal resolution and 120 FPS that drew 40% more and frame
                    // interpolation's pictures took 0.8 ms more, late more often; 3000 takes about 0.3 ms. With "Draw only
                    // the 3DS's view" (wide_culling off) its own 2000.
                    if (rd32(MapObjViewCall) == (0xEB000000u | (((MapObjViewSet - (MapObjViewCall + 8)) >> 2) & 0xFFFFFFu)) &&
                        rd32(0x1C59C0) == 0x44FA0000u /* 2000.f */ && rt_add_call_hook(MapObjViewSet, MapObjViewHook))
                        std::fprintf(stderr, "albw: the map objects drawn to 3000 from the camera (0x%06X)\n", MapObjViewCall);
                    // (a test) PWR_ALBW_FAR_AT=<hex return address>:<factor>: the frustum set up there (0x24DDF8, s2 near,
                    // s3 far) made that much deeper
                    if (const char* e = std::getenv("PWR_ALBW_FAR_AT")) {
                        static u32 far_back; static float far_k;
                        far_back = static_cast<u32>(std::strtoul(e, nullptr, 16));
                        const char* k = std::strchr(e, ':'); far_k = k ? std::strtof(k + 1, nullptr) : 1.f;
                        rt_add_call_hook(0x24DDF8, [](CPU* c) {
                            if (c->r[14] != far_back) return;
                            float f; std::memcpy(&f, &c->s[3], 4);
                            static int told; if (told++ < 3) std::fprintf(stderr, "farat: near %g far %g -> %g\n", [&] { float n; std::memcpy(&n, &c->s[2], 4); return n; }(), f, f * far_k);
                            f *= far_k; std::memcpy(&c->s[3], &f, 4);
                        });
                    }
                    // (a test) PWR_ALBW_OWN_FOV_AT=<hex return address>,...: more reads given the game's own
                    for (const char* p = std::getenv("PWR_ALBW_OWN_FOV_AT"); p && *p;) {
                        char* e; const u32 back = static_cast<u32>(std::strtoul(p, &e, 16)); if (e == p) break;
                        rt_add_call_hook(back, FovCopyHook); p = *e == ',' ? e + 1 : e;
                    }
                } else
                    std::fprintf(stderr, "albw: the world's camera kept at the 3DS's view (%s)\n", off && *off == '0' ? "PWR_ALBW_WIDE_CAMERA=0" : "not this game's code");
            }
            if (const char* out = std::getenv("PWR_ALBW_DUMP_TEXT")) {   // (a test) the game's code (from 0x100000, as loaded) to a file
                uint32_t base[64], size[64], state[64];
                const int n = k_region_list(base, size, state, 64);
                for (int r = 0; r < n; ++r) if (base[r] >= 0x00100000u && base[r] < 0x08000000u) {   // (code, then its data)
                    char path[1024];
                    std::snprintf(path, sizeof path, base[r] == 0x00100000u ? "%s" : "%s.%08x", out, base[r]);
                    if (FILE* f = std::fopen(path, "wb")) { std::fwrite(g_mem + base[r], 1, size[r], f); std::fclose(f);
                        std::fprintf(stderr, "albw: region %08x+%x written to %s\n", base[r], size[r], path); }
                }
            }
            hooklog_t0 = albw_test_clock(0);
            for (const char* p = std::getenv("PWR_ALBW_HOOKLOG"); p && *p;) { char* e; const u32 pc = static_cast<u32>(std::strtoul(p, &e, 16)); if (e == p) break; rt_add_call_hook(pc, HookLog); p = *e == ',' ? e + 1 : e; } }
    }
    {   // (a test) PWR_ALBW_ASPECT_SCAN=<s>: once, that long after the start (or the quick load, PWR_TEST_FROM_LOAD), every
        // float 5/3 (the top screen's 400 / 240) in the game's memory, with the floats around it
        static double at_s = -2, t0;
        if (at_s == -2) { const char* e = std::getenv("PWR_ALBW_ASPECT_SCAN"); at_s = e ? std::atof(e) : -1; t0 = now; }
        extern double albw_test_clock(double t0);
        if (at_s >= 0 && (std::getenv("PWR_TEST_FROM_LOAD") ? albw_test_clock(t0) : now - t0) >= at_s) {
            at_s = -1;
            uint32_t base[64], size[64], state[64];
            const int n = k_region_list(base, size, state, 64);
            int found = 0;
            for (int r = 0; r < n && found < 200; ++r) {
                if (state[r] != 5 && state[r] != 7) continue;
                for (u32 o = 0; o + 4 <= size[r] && found < 200; o += 4) {
                    const u32 a = base[r] + o, w = rd32(a);
                    if (w != 0x3FD55555u && w != 0x3FD55556u) continue;
                    found++;
                    std::fprintf(stderr, "aspectscan: %08x (region %08x+%x):", a, base[r], size[r]);
                    static const int wide = std::getenv("PWR_ALBW_ASPECT_WIDE") ? 40 : 8;
                    if (wide > 8) for (int k = -24; k <= wide; ++k) { const u32 b = a + 4 * static_cast<u32>(k); std::fprintf(stderr, " [%+d]%08x=%g", 4 * k, rd32(b), Rf(b)); }
                    else for (int k = -8; k <= 8; ++k) { const u32 b = a + 4 * static_cast<u32>(k); if (b >= base[r] && b + 4 <= base[r] + size[r]) std::fprintf(stderr, " %g", Rf(b)); }
                    std::fprintf(stderr, "\n");
                }
            }
            std::fprintf(stderr, "aspectscan: %d found\n", found);
        }
        // (a test) PWR_ALBW_ASPECT_PATCH=<hex address>:<float>,...: those words written each VBlank
        static const char* patch = std::getenv("PWR_ALBW_ASPECT_PATCH");
        const bool before_load = patch && std::getenv("PWR_TEST_FROM_LOAD") && albw_test_clock(t0) < .5;   // (after the quick load only)
        for (const char* p = before_load ? nullptr : patch; p && *p;) {
            char* e; const u32 a = static_cast<u32>(std::strtoul(p, &e, 16));
            if (*e != ':') break;
            const float v = std::strtof(e + 1, &e);
            if (Valid(a)) Wf(a, v);
            p = *e == ',' ? e + 1 : e;
        }
    }
    return;   // Samus Returns only (its addresses): off in aLinkBetweenScreens until replaced

    if (cam.supported < 0) {
        cam.supported = Vtable && SetViewFn && SetViewReturn && UpdateFn && ManagerFn ? 1 : 0;
        for (std::size_t i = 0; i < VtableWords.size(); ++i)
            if (rd32(Vtable + 4 + 4 * static_cast<u32>(i)) != VtableWords[i]) cam.supported = 0;
        if (cam.supported && getenv("PWR_NO_CAMERA_FOV")) cam.supported = 0;
        // push {r4-r6, lr} at both; bl 0x173A70 before its return address; the manager's push {r4-sl, lr}
        if (cam.supported && (rd32(SetViewFn) != 0xE92D4070u || rd32(SetViewReturn - 4) != albw_word(0x2EB854 - 4, 0xEBFA2086u) || rd32(UpdateFn) != 0xE92D4070u ||
                              rd32(ManagerFn) != 0xE92D47F0u))
            cam.supported = 0;
        if (cam.supported && (!rt_add_call_hook(SetViewFn, SetViewHook) || !rt_add_call_hook(UpdateFn, UpdateHook) ||
                              !rt_add_call_hook(ManagerFn, ManagerHook)))
            cam.supported = 0;
        if (!cam.supported) std::fprintf(stderr, "albw: camera: not this game's version (or off), the zoom scales the picture only\n");
    }
    if (!cam.supported) return;
    const float seconds = cam.last_s > 0 ? static_cast<float>(std::fmin(now - cam.last_s, .1)) : 0.f;
    cam.last_s = now;

    // the camera: found again when its object is gone (an area load, a save state)
    u32 at = cam.camera.load();
    if (at && (!Valid(at + Size - 4) || rd32(at) != Vtable || !Sane(Rf(at + FovTarget)))) cam.camera.store(at = 0);
    // the camera the game updates, when it is another one of its kind than the one found (#31: the scan finds the first
    // in memory, and a camera kept but no longer used put Samus elsewhere on the screen for the mouse's aim)
    if (const u32 active = cam.active.load(std::memory_order_relaxed);
        active && active != at && Valid(active + Size - 4) && rd32(active) == Vtable && Sane(Rf(active + FovTarget))) {
        cam.camera.store(at = active);
        std::fprintf(stderr, "albw: camera at %08x, the one the game updates (field of view %g)\n", at, Rf(at + FovTarget));
    }
    if (!at) {
        if (cam.scan.load() == 2) {
            at = cam.found.exchange(0); cam.scan.store(0);
            if (at) {
                cam.camera.store(at);
                std::fprintf(stderr, "albw: camera at %08x (field of view %g)\n", at, Rf(at + FovTarget));
            }
        } else if (cam.scan.load() == 0 && now >= cam.next_scan && albw_world_in_play()) {
            cam.next_scan = now + 1.0;
            cam.scan.store(1);
            std::thread([] {   // ~25 ms: not on this thread
                k_background_thread();
                cam.found.store(FindCamera());
                cam.scan.store(2);
            }).detach();
        }
    }

    // the gain wanted: the zoomed view's widest axis over the game's, in play. With the menu's "Draw only the 3DS's view"
    // (Presentation::wide_culling off; the Minimum preset sets it), 1: the game draws what the 3DS's view shows, as in the emulator-based 1.x, whose zoom
    // and 16:9 only scaled the picture. The hooks stay, for the mouse's aim (albw_samus_view); PWR_NO_CAMERA_FOV=1 leaves
    // them out, and the aim with them.
    // the view's larger squeeze: 15/16 at 16:9, 15/32 at 32:9, 0.9 (up the view) at 16:10
    // (4:3 mode: 0.8 up the view; without either, the 5:3 view's 1)
    const float ws = P::widescreen.load(std::memory_order_relaxed) || P::aspect_4_3.load(std::memory_order_relaxed)
                         ? std::fmin(P::ViewScale(), P::ViewScaleV()) : 1.f;
    const float zoom = P::world_zoom.load(std::memory_order_relaxed);
    const bool widen = P::wide_culling.load(std::memory_order_relaxed);
    const float want = widen && at && albw_world_in_play() ? std::fmax(1.f, 1.f / (ws * zoom)) : 1.f;
    cam.eased += (want - cam.eased) * (1.f - std::exp(-8.f * seconds));
    if (std::fabs(want - cam.eased) < .0005f || albw_credits_showing()) cam.eased = want;   // (the credits: out of play at once)
    cam.gain.store(cam.eased, std::memory_order_relaxed);
    if (!at) { cam.published_now.store(0.f, std::memory_order_relaxed); Note(1.f); }
}

// The renderer (pica_vk.c): the gain a draw made with the camera's projection (x scale px) was made with: the game's
// own current field of view's scale over the draw's, when that lies among the gains of the last frames (the projection
// lags the fields by a frame or two); otherwise (the game's field of view changing) the gain of two frames before.
extern "C" float albw_fov_gain(float px) {
    return 1.f;   // Samus Returns only (its addresses): off in aLinkBetweenScreens until replaced

    const unsigned frame = g_gsp_top_swaps;
    float g2 = 1.f, lo = 4.f, hi = 1.f; unsigned best = 0; bool any = false;
    for (const auto& h : cam.history) {
        const uint64_t v = h.load(std::memory_order_acquire);
        if (!v) continue;
        const unsigned f = static_cast<unsigned>(v >> 32);
        float g; const u32 bits = static_cast<u32>(v); std::memcpy(&g, &bits, 4);
        if (f + 4 >= frame && f <= frame) { lo = std::fmin(lo, g); hi = std::fmax(hi, g); }
        if (f + 2 > frame || (any && f < best)) continue;
        g2 = g; best = f; any = true;
    }
    if (!any || !(g2 >= 1.f && g2 < 4.f)) g2 = 1.f;
    const float t = cam.published_now.load(std::memory_order_relaxed);
    if (Sane(t) && px > 0.f && hi >= lo) {
        const float r = (1.f / std::tan(t * Rad * .5f)) / px;
        if (r >= lo - 1e-4f && r <= hi + 1e-4f) return r;
    }
    return g2;
}

// video.c (mouse aiming): Samus on the top screen, in the game's own view (zoom 1, the 3DS's 5:3 frame): *h to the right
// and *v up, -1..1 across it. The point is where her entity is drawn, its transform's translation (+0x70, +0x80; her
// position at +0xFC, +0x100 is the same in play), which the camera (looking straight down -z) shows at about her arm
// cannon's height. Her entity is found as the game finds it (0x27109C): the first of the player handles that is set
// (#31: the next one was tried whenever the position and the translation differed, and the aim then followed another
// entity or froze). 0 outside play; PWR_AIM_TRACE=1 logs why, each time the reason changes.
extern "C" int albw_samus_view(float* h, float* v) {
    return 0;   // Samus Returns only (its addresses): off in aLinkBetweenScreens until replaced

    static const bool trace = std::getenv("PWR_AIM_TRACE") != nullptr;
    static const char* last = "";
    const auto result = [](const char* why) {
        if (trace && std::strcmp(why, last) != 0) { std::fprintf(stderr, "albw: aim: %s\n", why); last = why; }
        return why[0] == 'o' ? 1 : 0;
    };
    if (!albw_world_in_play()) return result("not in play");
    // the view as the manager last set it up (SetViewHook), whichever camera made it (a fight's is another kind, and
    // the camera found then stood still elsewhere)
    if (g_gsp_top_swaps - cam.view_frame.load(std::memory_order_acquire) > 30) return result("no view set up");
    const float ex = cam.view_x.load(std::memory_order_relaxed), ey = cam.view_y.load(std::memory_order_relaxed);
    const float ez = cam.view_z.load(std::memory_order_relaxed), fov = cam.view_fov.load(std::memory_order_relaxed);
    const u32 game = rd32(GamePointer);
    u32 entity = 0;
    for (const u32 offset : PlayerHandles) {
        if (!Valid(game + offset + 4)) return result("no game object");
        const u32 handle = rd32(game + offset);
        if (!handle) continue;
        entity = Valid(handle + 12) ? rd32(handle + 8) : 0;
        break;
    }
    if (!Valid(entity + 0x108)) return result("no Samus");
    const float x = Rf(entity + 0x70), y = Rf(entity + 0x80), z = Rf(entity + 0x104);
    const float dz = ez - z, t = std::tan(fov * Rad * .5f);
    if (!(dz > 1.f) || !(t > 0.f)) return result("camera not behind her");
    *h = (x - ex) / (dz * t);
    *v = (y - ey) / (dz * t * (240.f / 400.f));
    if (!std::isfinite(*h) || !std::isfinite(*v) || std::fabs(*h) >= 4.f || std::fabs(*v) >= 4.f) return result("off the screen");
    return result("ok");
}
