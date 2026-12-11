// aLinkBetweenScreens: the terrain of the overworld areas around the current one, while the view shows past it.
//
// The game keeps one overworld area loaded (two while the screen scrolls to the next), and on the 3DS nothing else is
// ever seen. With a view wider than the 3DS's (16:9, 21:9) or the camera pulled back (DISPLAY's Camera zoom) the view
// reaches past the area's edge, where nothing is loaded: the sky's blue. albw-native (spacestate1/albw-native, MIT:
// native/NEIGHBOUR_TERRAIN.md, native/runtime/neighbour_terrain.c) draws the terrain model of each area around Link
// there, made as the game makes its own (actor MapField) but alone: no actor, collision, objects or people. Done here
// the same way, with its USA addresses (this port's game), calling the game's own functions from a hook:
//   - the areas: each overworld course's areas (World/Byaml/<course>_course.byaml SET[]: name, place), the terrain model
//     each holds (Archive/<area>.szs, World/MapActor/<model>.bch, not a "_low" copy of another's) and the model's place in
//     the area (World/Byaml/<area>_stage.byaml), read from the game's files at the first need (a worker thread) and
//     kept for the session (albw-native writes the same table from the ROM ahead of time: here it is never stored);
//   - per area ("slot"): a sead ExpHeap in a block of the game's linear memory this file keeps for itself (the top of
//     the linear range, far above what the game's 64 MB reach), the BCH bytes in it, the "bch" resource factory's
//     resource made from them and set up as the area loader sets up every BCH, the model by name, ModelFactory::create
//     with MapField's argument, the model placed at the area's centre; removed with the model's and the resource's
//     destructors (that heap current) and the block given back;
//   - once a frame, at the start of the game's frame (the framework's frame function its main loop 0x49AD58 calls each frame, on the game's main thread): the areas
//     wanted are those of the current course whose square reaches into the view around Link, nearest first, at most 8;
//     one is loaded a frame; all go at once when the course changes or a scene change is pending, before the game takes
//     its area down. The slots are kept in the block (so a save state brings back the slots its models are in).
// The game's own models win where both draw (pica_vk.c: a draw whose vertices are in the block is pushed back in depth),
// so the neighbours only fill what would be the sky.
// PWR_ALBW_NEIGHBOURS=0: off; PWR_ALBW_NEIGHBOUR_LOG=1: what is wanted and loaded, each change.
#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <map>
#include <set>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include "cpu.h"
#include "release.h"
#include "albw/presentation.h"
extern "C" {
#include "../third_party/albw-native/bch.h"
uint8_t* albw_romfs_file(const char* path, size_t* size);   // layered_fs.cpp (malloc'd)
uint32_t k_region_state(uint32_t addr);
void k_add_region(uint32_t base, uint32_t size, uint32_t perm, uint32_t state);
int k_region_list(uint32_t* base, uint32_t* size, uint32_t* state, int max);
unsigned albw_state_loads(void);   // state.c
}

namespace P = ALBW::Presentation;

namespace {

// ---- the game (the North American game's addresses, albw-native's; the running release's: release.h) ----
constexpr GameAddr kMainLoop{0x0049AD58u};         // sead's framework main loop: each frame its virtual +0x64 (the frame)
constexpr GameAddr kSceneMgr{0x00709DF8u};         // *: +0x18 s8 course, +0x1C s32 scene, +0x48 s8 scene change pending (-1 none)
constexpr GameAddr kHeapMgr{0x00715210u};          // *: sead::HeapMgr
constexpr GameAddr kPlayerData{0x0070FB60u};       // *: +0x1C Vec3* Link's place
constexpr GameAddr kSafeStringVt{0x006F5988u};     // sead::SafeString's vtable (a string object: vtable, chars)
constexpr GameAddr kExpHeapCreate{0x0010CC7Cu};    // ExpHeap::create(addr, size, SafeString* name, lock)
constexpr GameAddr kSetCurrentHeap{0x0010983Cu};   // HeapMgr::setCurrentHeap_(mgr, heap) -> the one before
constexpr GameAddr kNew{0x0010CF28u};              // operator new(size, heap, align)
constexpr GameAddr kNewBchResource{0x006893ECu};   // the "bch" factory's newResource(factory, heap, align)
constexpr GameAddr kBchSetUp{0x0023387Cu};         // the set-up the area loader gives every BCH (res, heap)
constexpr GameAddr kModelResource{0x00533400u};    // the model resource by name (res, SafeString*)
constexpr GameAddr kModelCreate{0x002C2D00u};      // ModelFactory::create(arg)
constexpr GameAddr kWorldMatrix{0x004CEAF0u};      // a model's world matrix from +0x80
const GameAddr kCalls[] = {kMainLoop, kExpHeapCreate, kSetCurrentHeap, kNew, kNewBchResource, kBchSetUp, kModelResource, kModelCreate, kWorldMatrix};
enum : uint32_t {
    SmCourse = 0x18, SmScene = 0x1C, SmPending = 0x48,
    MLocal = 0x80, MFlags = 0x164, MFlagMapField = 0x90000, MFlagDirty = 0x40000000,
    RData = 0x14, RSize = 0x18, RBufSize = 0x1C, RFlags = 0x20,
};

// ---- the block: a header (magic, the slots), strings and arguments, then the slots' heaps ----
constexpr uint32_t kBlock = 0x18800000u, kBlockSize = 0x03800000u;   // (VA; the linear range ends at 0x1C000000)
constexpr uint32_t kMagic = 0x5254424Eu;                               // "NBTR"
constexpr int kSlots = 8;
constexpr uint32_t kSlotSize = 0x00680000u;                            // 6.5 MB a heap (FieldLight16, the largest: ~4.8 needed)
constexpr uint32_t kScratch = kBlock + 0x1000u, kHeaps = kBlock + 0x10000u;
struct SlotRec { int32_t area; uint32_t heap, res, model, freed_frame; };   // (in the block, little-endian as the game's)
uint32_t SlotAddr(int i) { return kBlock + 16u + static_cast<uint32_t>(i) * sizeof(SlotRec); }
SlotRec ReadSlot(int i) { SlotRec s; std::memcpy(&s, g_mem + SlotAddr(i), sizeof s); return s; }
void WriteSlot(int i, const SlotRec& s) { std::memcpy(g_mem + SlotAddr(i), &s, sizeof s); }
uint32_t HeapBlock(int i) { return kHeaps + static_cast<uint32_t>(i) * kSlotSize; }

// ---- the areas ----
struct Area { int course, scene; float x, z, hx, hz; std::string model, archive; };
std::mutex areas_lock;
std::vector<Area> areas;                 // (areas_lock)
std::atomic<int> areas_state{0};         // 0 not asked, 1 being read, 2 read
int dbg = -1;

uint32_t U32(const uint8_t* p) { uint32_t v; std::memcpy(&v, p, 4); return v; }
uint32_t BE32(const uint8_t* p) { return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3]; }

std::vector<uint8_t> Yaz0(const uint8_t* b, size_t n) {
    std::vector<uint8_t> out;
    if (n < 16 || std::memcmp(b, "Yaz0", 4)) return out;
    const uint32_t size = BE32(b + 4);
    out.reserve(size);
    size_t i = 16;
    while (out.size() < size && i < n) {
        const uint8_t code = b[i++];
        for (int bit = 0; bit < 8 && out.size() < size && i < n; bit++) {
            if (code & (0x80 >> bit)) { out.push_back(b[i++]); continue; }
            if (i + 1 >= n) return {};
            const uint8_t b1 = b[i], b2 = b[i + 1];
            i += 2;
            const size_t dist = (size_t(b1 & 0xF) << 8 | b2) + 1;
            size_t cnt = b1 >> 4;
            if (!cnt) { if (i >= n) return {}; cnt = size_t(b[i++]) + 0x12; } else cnt += 2;
            if (dist > out.size()) return {};
            for (size_t k = 0; k < cnt && out.size() < size; k++) out.push_back(out[out.size() - dist]);
        }
    }
    return out;
}
// a little-endian SARC's files by their names' hashes, and the hash's key
bool Sarc(const std::vector<uint8_t>& d, std::map<uint32_t, std::pair<uint32_t, uint32_t>>& files, uint32_t& key) {
    if (d.size() < 0x20 || std::memcmp(d.data(), "SARC", 4)) return false;
    const uint32_t hdr = d[4] | d[5] << 8, data = U32(&d[0xC]);
    if (hdr + 12 > d.size() || std::memcmp(&d[hdr], "SFAT", 4)) return false;
    const uint32_t count = d[hdr + 6] | d[hdr + 7] << 8;
    key = U32(&d[hdr + 8]);
    for (uint32_t i = 0; i < count && hdr + 12 + 16 * i + 16 <= d.size(); i++) {
        const uint8_t* e = &d[hdr + 12 + 16 * i];
        const uint32_t s = data + U32(e + 8), t = data + U32(e + 12);
        if (s <= t && t <= d.size()) files[U32(e)] = {s, t};
    }
    return true;
}
uint32_t SarcHash(const std::string& name, uint32_t key) { uint32_t h = 0; for (unsigned char c : name) h = h * key + c; return h; }

// a little-endian BYAML (version 1): dictionaries, arrays, strings, numbers
struct Byaml {
    const std::vector<uint8_t>& b;
    std::vector<std::string> keys, strings;
    explicit Byaml(const std::vector<uint8_t>& d) : b(d) {
        if (b.size() < 16) return;
        keys = Table(U32(&b[4]));
        strings = Table(U32(&b[8]));
    }
    std::vector<std::string> Table(uint32_t o) const {
        std::vector<std::string> t;
        if (!o || o + 4 > b.size()) return t;
        const uint32_t n = U32(&b[o]) >> 8;
        for (uint32_t i = 0; i < n && o + 4 + 4 * i + 4 <= b.size(); i++) {
            const uint32_t s = o + U32(&b[o + 4 + 4 * i]);
            std::string v;
            for (uint32_t k = s; k < b.size() && b[k]; k++) v.push_back(static_cast<char>(b[k]));
            t.push_back(v);
        }
        return t;
    }
    uint32_t Root() const { return b.size() >= 16 ? U32(&b[12]) : 0; }
    // a dictionary's value for key: its type and raw value, false when none
    bool Get(uint32_t dict, const char* key, int& type, uint32_t& value) const {
        if (!dict || dict + 4 > b.size() || b[dict] != 0xC1) return false;
        const uint32_t n = U32(&b[dict]) >> 8;
        for (uint32_t i = 0; i < n && dict + 4 + 8 * i + 8 <= b.size(); i++) {
            const uint8_t* e = &b[dict + 4 + 8 * i];
            const uint32_t k = U32(e) & 0xFFFFFF;
            if (k < keys.size() && keys[k] == key) { type = e[3]; value = U32(e + 4); return true; }
        }
        return false;
    }
    // an array's entries (type, raw value)
    std::vector<std::pair<int, uint32_t>> Items(uint32_t arr) const {
        std::vector<std::pair<int, uint32_t>> v;
        if (!arr || arr + 4 > b.size() || b[arr] != 0xC0) return v;
        const uint32_t n = U32(&b[arr]) >> 8, vo = arr + 4 + ((n + 3) & ~3u);
        for (uint32_t i = 0; i < n && vo + 4 * i + 4 <= b.size(); i++) v.push_back({b[arr + 4 + i], U32(&b[vo + 4 * i])});
        return v;
    }
    std::string Str(int type, uint32_t v) const { return type == 0xA0 && v < strings.size() ? strings[v] : std::string(); }
    static float Num(int type, uint32_t v) { float f; std::memcpy(&f, &v, 4); return type == 0xD2 ? f : type == 0xD1 ? static_cast<float>(static_cast<int32_t>(v)) : 0.f; }
};

std::vector<uint8_t> RomFile(const std::string& path) {
    size_t n = 0;
    uint8_t* p = albw_romfs_file(path.c_str(), &n);
    std::vector<uint8_t> v;
    if (p) { v.assign(p, p + n); std::free(p); }
    return v;
}

// the areas of both overworlds (worker thread)
void ReadAreas() {
    std::vector<Area> got;
    static const struct { const char* course; int number; char letter; } kCourses[] = {{"FieldLight", 0, 'o'}, {"FieldDark", 1, 'u'}};
    for (const auto& c : kCourses) {
        const std::vector<uint8_t> cb = RomFile(std::string("World/Byaml/") + c.course + "_course.byaml");
        if (cb.empty()) { std::fprintf(stderr, "albw: neighbours: no %s_course.byaml\n", c.course); continue; }
        const Byaml course(cb);
        int t; uint32_t v;
        if (!course.Get(course.Root(), "SET", t, v) || t != 0xC0) continue;
        for (const auto& [et, ev] : course.Items(v)) {
            if (et != 0xC1) continue;
            int nt, pt; uint32_t nv, pv;
            if (!course.Get(ev, "NME", nt, nv) || !course.Get(ev, "POS", pt, pv) || pt != 0xC0) continue;
            const std::string name = course.Str(nt, nv);
            if (name.rfind(c.course, 0) != 0) continue;
            const int number = std::atoi(name.c_str() + std::strlen(c.course));
            const auto pos = course.Items(pv);
            if (number < 1 || pos.size() < 3) continue;
            // the area's own terrain model: a fld_<letter>_XX named in its archive, stored as World/MapActor/<name>.bch
            const std::vector<uint8_t> szs = RomFile("Archive/" + name + ".szs");
            const std::vector<uint8_t> arc = Yaz0(szs.data(), szs.size());
            std::map<uint32_t, std::pair<uint32_t, uint32_t>> files;
            uint32_t key = 0;
            if (!Sarc(arc, files, key)) continue;
            std::vector<std::string> own;
            const std::string pre = std::string("fld_") + c.letter + "_";
            for (size_t i = 0; i + pre.size() + 3 < arc.size(); i++) {
                if (std::memcmp(&arc[i], pre.data(), pre.size())) continue;
                const char* h = reinterpret_cast<const char*>(&arc[i + pre.size()]);
                if (!std::isxdigit(static_cast<unsigned char>(h[0])) || !std::isxdigit(static_cast<unsigned char>(h[1])) || h[2] != 0) continue;
                const std::string m = pre + std::string(h, 2);
                if (files.count(SarcHash("World/MapActor/" + m + ".bch", key)) && std::find(own.begin(), own.end(), m) == own.end()) own.push_back(m);
            }
            if (own.size() != 1) { if (dbg > 0) std::fprintf(stderr, "albw: neighbours: %s: %zu terrain models, left out\n", name.c_str(), own.size()); continue; }
            // its place in the area (the stage file; 0 but for the 4th areas)
            float ox = 0.f, oz = 0.f;
            {
                const std::vector<uint8_t> sb = RomFile("World/Byaml/" + name + "_stage.byaml");
                const Byaml stage(sb);
                int ot; uint32_t ov;
                bool ok = false;
                if (stage.Get(stage.Root(), "Objs", ot, ov) && ot == 0xC0)
                    for (const auto& [it, iv] : stage.Items(ov)) {
                        int mt, st; uint32_t mv, sv;
                        if (it != 0xC1 || !stage.Get(iv, "NME", mt, mv) || stage.Str(mt, mv) != own[0] || !stage.Get(iv, "SRT", st, sv)) continue;
                        const auto srt = stage.Items(sv);
                        if (srt.size() < 9) break;
                        float f[9];
                        for (int k = 0; k < 9; k++) f[k] = Byaml::Num(srt[k].first, srt[k].second);
                        ok = std::fabs(f[0] - 1) < 1e-3f && std::fabs(f[1] - 1) < 1e-3f && std::fabs(f[2] - 1) < 1e-3f &&
                             std::fabs(f[3]) < 1e-3f && std::fabs(f[4]) < 1e-3f && std::fabs(f[5]) < 1e-3f;
                        ox = f[6]; oz = f[8];
                        break;
                    }
                if (!ok) { if (dbg > 0) std::fprintf(stderr, "albw: neighbours: %s: %s not placed plainly, left out\n", name.c_str(), own[0].c_str()); continue; }
            }
            Area a;
            a.course = c.number;
            a.scene = number - 1;
            a.x = Byaml::Num(pos[0].first, pos[0].second) + ox;
            a.z = Byaml::Num(pos[2].first, pos[2].second) + oz;
            const auto half = [](float v) { return static_cast<long>(std::lround(v)) % 32 == 0 ? 32.f : 16.f; };
            a.hx = half(a.x); a.hz = half(a.z);
            a.model = own[0];
            a.archive = name;
            got.push_back(a);
        }
    }
    // a model two areas of a course name (an alternate version of an area) is left out
    std::vector<Area> keep;
    for (const auto& a : got) {
        int same = 0;
        for (const auto& b : got) same += b.course == a.course && b.model == a.model;
        if (same == 1) keep.push_back(a);
    }
    std::sort(keep.begin(), keep.end(), [](const Area& p, const Area& q) { return p.course != q.course ? p.course < q.course : p.scene < q.scene; });
    std::fprintf(stderr, "albw: neighbours: %zu overworld areas read from the game's files\n", keep.size());
    std::lock_guard<std::mutex> g(areas_lock);
    areas = std::move(keep);
    areas_state = 2;
}

// ---- calls into the game (from the hook, on the game's thread) ----
uint32_t Call(const CPU& at, uint32_t pc, uint32_t a0 = 0, uint32_t a1 = 0, uint32_t a2 = 0, uint32_t a3 = 0) {
    CPU k = at;
    k.r[0] = a0; k.r[1] = a1; k.r[2] = a2; k.r[3] = a3;
    k.r[13] = (at.r[13] - 0x200u) & ~7u;
    k.r[14] = EXIT_MAGIC;
    k.r[15] = pc & ~1u;
    k.thumb = pc & 1;
    rt_run(&k);
    return k.r[0];
}
uint32_t VCall(const CPU& at, uint32_t obj, uint32_t slot, uint32_t a1 = 0, uint32_t a2 = 0, uint32_t a3 = 0) {
    return Call(at, rd32(rd32(obj) + slot), obj, a1, a2, a3);
}
// a SafeString in the scratch area at `at` for the chars written after it
uint32_t PutString(uint32_t& at, const std::string& s) {
    const uint32_t obj = at, chars = at + 8;
    wr32(obj, kSafeStringVt);
    wr32(obj + 4, chars);
    std::memcpy(g_mem + chars, s.c_str(), s.size() + 1);
    at = (chars + static_cast<uint32_t>(s.size()) + 1 + 7) & ~7u;
    return obj;
}

bool BlockFree() {   // no memory of the game's in the block (checked once: the game's 64 MB keep far below it)
    static int ok = -1;
    if (ok >= 0) return ok != 0;
    uint32_t base[256], size[256], state[256];
    const int n = k_region_list(base, size, state, 256);
    ok = 1;
    for (int i = 0; i < n; i++)
        if (base[i] < kBlock + kBlockSize && base[i] + size[i] > kBlock) {
            std::fprintf(stderr, "albw: neighbours: the game has memory at %08x (%x bytes), where they would go: none\n", base[i], size[i]);
            ok = 0;
        }
    return ok != 0;
}
bool Ready() {
    if (!BlockFree()) return false;
    if (k_region_state(kBlock) == 0) k_add_region(kBlock, kBlockSize, 3, 7);   // (again after a state loaded without it)
    if (rd32(kBlock) != kMagic) {   // the block new (or not this file's): its slots free
        wr32(kBlock, kMagic);
        for (int i = 0; i < kSlots; i++) WriteSlot(i, SlotRec{-1, 0, 0, 0, 0});
    }
    return true;
}

unsigned frame_no = 0;

// a model in the scene's model list (*0x70B960 +0x50: sead list nodes {prev, next}, the model's node at its +0x10)
bool InScene(uint32_t model) {
    const uint32_t scene = rd32(Rel(0x0070B960u));
    if (scene < 0x00100000u || !k_region_state(scene)) return false;
    const uint32_t head = scene + 0x50;
    uint32_t n = rd32(head + 4);
    for (int guard = 0; n && n != head && guard < 100000; guard++) {
        if (n < 0x00100000u || !k_region_state(n)) return false;
        if (n - 0x10 == model) return true;
        n = rd32(n + 4);
    }
    return false;
}
// after a state loaded: the slots whose models its scene does not hold (a state from before they were made, or from
// another build) are forgotten, never destroyed (their memory is not the game's any more)
void CheckAfterLoad() {
    for (int i = 0; i < kSlots; i++) {
        const SlotRec s = ReadSlot(i);
        if (s.area < 0) continue;
        const bool ok = s.heap >= HeapBlock(i) && s.heap < HeapBlock(i) + kSlotSize && s.model && InScene(s.model);
        if (!ok) {
            if (dbg > 0) std::fprintf(stderr, "albw: neighbours: slot %d forgotten after a state loaded (its model not in the scene)\n", i);
            WriteSlot(i, SlotRec{-1, 0, 0, 0, 0});
        }
    }
}

void SlotFree(const CPU& at, int i, const char* why) {
    SlotRec s = ReadSlot(i);
    if (s.area < 0) return;
    const uint32_t mgr = rd32(kHeapMgr);
    const uint32_t prev = s.heap ? Call(at, kSetCurrentHeap, mgr, s.heap) : 0;
    if (s.model) VCall(at, s.model, 0);        // ~Model: out of the scene, the render list, the list draws
    if (s.res) VCall(at, s.res, 0x0C);         // the resource's deleting destructor
    if (s.heap) Call(at, kSetCurrentHeap, mgr, prev);
    if (dbg > 0) {
        std::lock_guard<std::mutex> g(areas_lock);
        std::fprintf(stderr, "albw: neighbours: %s unloaded (%s)\n", s.area < static_cast<int>(areas.size()) ? areas[s.area].archive.c_str() : "?", why);
    }
    WriteSlot(i, SlotRec{-1, 0, 0, 0, frame_no});
}

// ---- a terrain model cut to its area's square (albw-native's clip_to_square): a model reaches a few units past its
// square (what the game shows while it scrolls to the next area), and drawn there it showed through the game's own
// ground where that writes no depth (the sand below Link's house tinted green by the area south of it, 2026-12-09).
// Per connected piece of a mesh (triangles joined by shared vertices): a small one (8 units across at most: a tree, a
// rock, a fence) is kept or dropped whole by its middle, so nothing on the edge is sliced; a large one (the ground) per
// triangle, kept when it overlaps the square, then its vertices past the square moved onto the edge. A dropped triangle
// becomes degenerate (its three indices the first vertex). ----
bool TriOverlaps(const float* x, const float* z, float hx, float hz) {
    if (std::max({x[0], x[1], x[2]}) < -hx || std::min({x[0], x[1], x[2]}) > hx ||
        std::max({z[0], z[1], z[2]}) < -hz || std::min({z[0], z[1], z[2]}) > hz) return false;
    for (int i = 0; i < 3; i++) {
        const int j = (i + 1) % 3, k = (i + 2) % 3;
        const float nx = z[j] - z[i], nz = x[i] - x[j];
        const float d = nx * x[i] + nz * z[i], dk = nx * x[k] + nz * z[k], r = std::fabs(nx) * hx + std::fabs(nz) * hz;
        if (dk >= d ? r < d : -r > d) return false;
    }
    return true;
}
uint32_t UfFind(std::vector<uint32_t>& p, uint32_t x) { while (p[x] != x) x = p[x] = p[p[x]]; return x; }
int CutToSquare(std::vector<uint8_t>& raw, const Area& a) {
    BchFile bf;
    std::memset(&bf, 0, sizeof bf);
    if (bch_load(&bf, raw.data(), raw.size()) != 0) { std::fprintf(stderr, "albw: neighbours: %s: %s\n", a.model.c_str(), bf.error); bch_free(&bf); return -1; }
    int dropped = 0;
    constexpr float kPieceMax = 8.f;
    for (int mi = 0; mi < bf.model_count; mi++) {
        const BchModel* md = &bf.models[mi];
        std::vector<float> bones(static_cast<size_t>(md->bone_count + 1) * 12);
        bch_bone_world(md, reinterpret_cast<float(*)[12]>(bones.data()));
        for (int k = 0; k < md->mesh_count; k++) {
            const BchMesh* m = &md->meshes[k];
            const BchAttrib* pa = bch_mesh_attr(m, BCH_ATTR_POSITION);
            const uint32_t nv = m->vertex_count;
            if (!pa || !nv) continue;
            std::vector<float> vx(nv), vz(nv), box(static_cast<size_t>(nv) * 4);
            std::vector<uint32_t> par(nv);
            bool skinned = false;
            for (uint32_t i = 0; i < nv; i++) {
                float p[4];
                bch_vertex_attr(m, pa, i, p);
                vx[i] = p[0] + m->position_offset[0];
                vz[i] = p[2] + m->position_offset[2];
                par[i] = i;
            }
            const auto index = [&](const BchSubMesh* sm, uint32_t e) {
                const uint8_t* ix = raw.data() + (sm->indices - bf.data);
                const uint32_t v = sm->index_16bit ? static_cast<uint32_t>(ix[2 * e] | ix[2 * e + 1] << 8) : ix[e];
                return v < nv ? v : 0u;
            };
            for (int si = 0; si < m->submesh_count; si++) {   // rigid sub-meshes: their vertices in their bone's space
                const BchSubMesh* sm = &m->submeshes[si];
                skinned |= sm->skinning != 0;
                if (sm->skinning == 2 && sm->bone_count && sm->bones[0] < md->bone_count) {
                    const float* w = &bones[static_cast<size_t>(sm->bones[0]) * 12];
                    for (uint32_t e = 0; e < sm->index_count; e++) {
                        const uint32_t v = index(sm, e);
                        float p[4];
                        bch_vertex_attr(m, pa, v, p);
                        for (int q = 0; q < 3; q++) p[q] += m->position_offset[q];
                        vx[v] = w[0] * p[0] + w[1] * p[1] + w[2] * p[2] + w[3];
                        vz[v] = w[8] * p[0] + w[9] * p[1] + w[10] * p[2] + w[11];
                    }
                }
            }
            for (int si = 0; si < m->submesh_count; si++) {   // the pieces: each triangle's vertices joined
                const BchSubMesh* sm = &m->submeshes[si];
                if (sm->primitive != 0) continue;
                for (uint32_t t = 0; t + 2 < sm->index_count; t += 3) {
                    const uint32_t r0 = UfFind(par, index(sm, t)), r1 = UfFind(par, index(sm, t + 1));
                    par[r1] = r0;
                    par[UfFind(par, index(sm, t + 2))] = r0;
                }
            }
            for (uint32_t i = 0; i < nv; i++) { box[4 * i] = box[4 * i + 2] = 1e30f; box[4 * i + 1] = box[4 * i + 3] = -1e30f; }
            for (uint32_t i = 0; i < nv; i++) {
                float* b = &box[4 * static_cast<size_t>(UfFind(par, i))];
                b[0] = std::min(b[0], vx[i]); b[1] = std::max(b[1], vx[i]);
                b[2] = std::min(b[2], vz[i]); b[3] = std::max(b[3], vz[i]);
            }
            std::vector<uint8_t> big(nv, 0);
            for (int si = 0; si < m->submesh_count; si++) {
                const BchSubMesh* sm = &m->submeshes[si];
                if (sm->primitive != 0) continue;
                uint8_t* ix = raw.data() + (sm->indices - bf.data);
                for (uint32_t t = 0; t + 2 < sm->index_count; t += 3) {
                    const uint32_t v[3] = {index(sm, t), index(sm, t + 1), index(sm, t + 2)};
                    const float* b = &box[4 * static_cast<size_t>(UfFind(par, v[0]))];
                    float cx, cz;
                    if (b[1] - b[0] <= kPieceMax && b[3] - b[2] <= kPieceMax) { cx = (b[0] + b[1]) / 2; cz = (b[2] + b[3]) / 2; }
                    else {
                        const float tx[3] = {vx[v[0]], vx[v[1]], vx[v[2]]}, tz[3] = {vz[v[0]], vz[v[1]], vz[v[2]]};
                        big[v[0]] = big[v[1]] = big[v[2]] = 1;
                        cx = cz = TriOverlaps(tx, tz, a.hx, a.hz) ? 0.f : 1e30f;
                    }
                    if (cx >= -a.hx && cx <= a.hx && cz >= -a.hz && cz <= a.hz) continue;
                    for (uint32_t c = 1; c < 3; c++) {
                        const uint32_t e = t + c;
                        if (sm->index_16bit) { ix[2 * e] = static_cast<uint8_t>(v[0]); ix[2 * e + 1] = static_cast<uint8_t>(v[0] >> 8); }
                        else ix[e] = static_cast<uint8_t>(v[0]);
                    }
                    dropped++;
                }
            }
            if (!pa->fixed && !skinned && m->vertices && pa->scale != 0) {   // the ground's vertices past the square onto its edge
                uint8_t* vb = raw.data() + (m->vertices - bf.data);
                for (uint32_t i = 0; i < nv; i++) {
                    if (!big[i]) continue;
                    float p[4];
                    bch_vertex_attr(m, pa, i, p);
                    const float lim[3] = {a.hx, 0, a.hz};
                    for (int c = 0; c < 3 && c < pa->components; c += 2) {
                        const float w = p[c] + m->position_offset[c];
                        if (w >= -lim[c] && w <= lim[c]) continue;
                        const float edge = (w > 0 ? lim[c] : -lim[c]) - m->position_offset[c];
                        float r = edge / pa->scale;
                        r = w > 0 ? std::floor(r) : std::ceil(r);
                        uint8_t* q = vb + static_cast<size_t>(i) * m->stride + pa->offset;
                        switch (pa->type) {
                        case BCH_TYPE_S8: reinterpret_cast<int8_t*>(q)[c] = static_cast<int8_t>(r); break;
                        case BCH_TYPE_U8: q[c] = static_cast<uint8_t>(r); break;
                        case BCH_TYPE_S16: { const int16_t v16 = static_cast<int16_t>(r); std::memcpy(q + 2 * c, &v16, 2); break; }
                        default: { const float f = edge / pa->scale; std::memcpy(q + 4 * c, &f, 4); break; }
                        }
                    }
                }
            }
        }
    }
    bch_free(&bf);
    return dropped;
}

double Ms() { return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
// an area's terrain bytes, cut (a worker thread: Prepare); empty when they cannot be read
struct Prepared { std::vector<uint8_t> bch; int dropped = 0; double ms = 0; };
Prepared ReadTerrain(const Area& a) {
    Prepared r;
    const double t0 = Ms();
    // World/MapActor/<model>.bch from Archive/<area>.szs
    const std::vector<uint8_t> szs = RomFile("Archive/" + a.archive + ".szs");
    const std::vector<uint8_t> arc = Yaz0(szs.data(), szs.size());
    std::map<uint32_t, std::pair<uint32_t, uint32_t>> files;
    uint32_t key = 0;
    if (!Sarc(arc, files, key)) return r;
    const auto f = files.find(SarcHash("World/MapActor/" + a.model + ".bch", key));
    if (f == files.end()) return r;
    r.bch.assign(arc.begin() + f->second.first, arc.begin() + f->second.second);
    static const bool uncut = [] { const char* e = std::getenv("PWR_ALBW_NEIGHBOUR_CUT"); return e && *e == '0'; }();
    r.dropped = uncut ? 0 : CutToSquare(r.bch, a);
    r.ms = Ms() - t0;
    return r;
}

bool SlotLoad(const CPU& at, int i, int ai, const Area& a, const Prepared& p) {
    if (p.bch.empty()) return false;
    const std::vector<uint8_t>& bch = p.bch;
    const uint32_t n = static_cast<uint32_t>(bch.size());
    const int dropped = p.dropped;
    const double t1 = Ms();
    const uint32_t size = kSlotSize;
    if (n * 2 + 0x100000u > size) { std::fprintf(stderr, "albw: neighbours: %s's terrain (%u bytes) does not fit a slot\n", a.archive.c_str(), n); return false; }
    uint32_t scratch = kScratch;
    const uint32_t heap = Call(at, kExpHeapCreate, HeapBlock(i), size, PutString(scratch, "NeighbourTerrain"), 0);
    if (!heap) return false;
    SlotRec s{ai, heap, 0, 0, 0};
    WriteSlot(i, s);
    const uint32_t mgr = rd32(kHeapMgr);
    const uint32_t prev = Call(at, kSetCurrentHeap, mgr, heap);
    const uint32_t data = Call(at, kNew, n, heap, 0x80);
    const uint32_t res = data ? Call(at, kNewBchResource, 0, heap, 4) : 0;
    uint32_t model = 0;
    if (res) {
        std::memcpy(g_mem + data, bch.data(), n);
        s.res = res;
        WriteSlot(i, s);
        wr32(res + RData, data);
        wr32(res + RSize, n);
        wr32(res + RBufSize, n);
        wr32(res + RFlags, rd32(res + RFlags) & ~1u);   // (the heap owns the bytes)
        VCall(at, res, 0x18, data, n, heap);            // doCreate_
        Call(at, kBchSetUp, res, heap);
        const uint32_t mres = Call(at, kModelResource, res, PutString(scratch, a.model));
        if (mres) {   // the ModelCreateArg MapField builds
            const uint32_t arg = (scratch + 15) & ~15u;
            std::memset(g_mem + arg, 0, 64);
            uint32_t es = arg + 64;
            const uint32_t empty = PutString(es, "");
            wr32(arg + 0x00, rd32(empty)); wr32(arg + 0x04, rd32(empty + 4));
            wr32(arg + 0x08, rd32(empty)); wr32(arg + 0x0C, rd32(empty + 4));
            wr32(arg + 0x10, mres);
            wr32(arg + 0x18, 1);
            for (uint32_t h = 0x20; h <= 0x2C; h += 4) wr32(arg + h, heap);
            g_mem[arg + 0x38] = 1;
            g_mem[arg + 0x39] = 0xC4;
            model = Call(at, kModelCreate, arg);
        }
    }
    if (model) {
        s.model = model;
        WriteSlot(i, s);
        wr32(model + MFlags, rd32(model + MFlags) | MFlagMapField);
        const float m[12] = {1, 0, 0, a.x, 0, 1, 0, 0, 0, 0, 1, a.z};
        std::memcpy(g_mem + model + MLocal, m, sizeof m);
        wr32(model + MFlags, rd32(model + MFlags) | MFlagDirty);
        Call(at, kWorldMatrix, model);
    }
    Call(at, kSetCurrentHeap, mgr, prev);
    if (!model) {
        std::fprintf(stderr, "albw: neighbours: %s: its %s failed\n", a.archive.c_str(), res ? "model" : "resource");
        SlotFree(at, i, "failed");
        return false;
    }
    if (dbg > 0) std::fprintf(stderr, "albw: neighbours: %s loaded (%s, %u bytes) at %.0f %.0f, %d triangles past its %.0fx%.0f square cut; %.1f ms reading and cutting (a worker), %.1f ms the game's set-up\n", a.archive.c_str(), a.model.c_str(), n, a.x, a.z,
                              dropped, 2 * a.hx, 2 * a.hz, p.ms, Ms() - t1);
    return true;
}

void FreeAll(const CPU& at, const char* why) {
    for (int i = 0; i < kSlots; i++) if (ReadSlot(i).area >= 0) SlotFree(at, i, why);
}

std::map<int, unsigned> retry_at;   // an area that failed: not tried again before then

// the areas' bytes read and cut ahead on a worker thread, so the game's thread only makes the model (0.5-3 ms; the
// reading and cutting took 2-8 ms an area there)
std::mutex prep_lock;
std::condition_variable prep_cv;
std::deque<int> prep_queue;            // (prep_lock) areas asked for
std::set<int> prep_busy;               // (prep_lock) asked for or being read
std::map<int, Prepared> prepared;      // (prep_lock) read and cut
bool prep_started = false;
void PrepWorker() {
    for (;;) {
        int ai;
        {
            std::unique_lock<std::mutex> g(prep_lock);
            prep_cv.wait(g, [] { return !prep_queue.empty(); });
            ai = prep_queue.front();
            prep_queue.pop_front();
        }
        Area a;
        { std::lock_guard<std::mutex> g(areas_lock); if (ai < 0 || ai >= static_cast<int>(areas.size())) continue; a = areas[ai]; }
        Prepared p = ReadTerrain(a);
        std::lock_guard<std::mutex> g(prep_lock);
        prepared[ai] = std::move(p);
        prep_busy.erase(ai);
    }
}
// area ai's bytes if read (taken), else asked for (false)
bool TakePrepared(int ai, Prepared& out) {
    std::lock_guard<std::mutex> g(prep_lock);
    if (!prep_started) { prep_started = true; std::thread(PrepWorker).detach(); }
    const auto it = prepared.find(ai);
    if (it != prepared.end()) { out = std::move(it->second); prepared.erase(it); return true; }
    if (!prep_busy.count(ai)) { prep_busy.insert(ai); prep_queue.push_back(ai); prep_cv.notify_one(); }
    return false;
}
// the bytes kept for areas no longer wanted are let go (a few kept: an area left and come back to)
void TrimPrepared(const std::vector<std::pair<float, int>>& wanted) {
    std::lock_guard<std::mutex> g(prep_lock);
    for (auto it = prepared.begin(); it != prepared.end();) {
        bool want = false;
        for (const auto& w : wanted) want |= w.second == it->first;
        it = want || prepared.size() <= 4 ? std::next(it) : prepared.erase(it);
    }
}

void FrameHook(CPU* c) {
    frame_no++;
    static const bool off = [] { const char* e = std::getenv("PWR_ALBW_NEIGHBOURS"); return e && *e == '0'; }();
    if (dbg < 0) dbg = std::getenv("PWR_ALBW_NEIGHBOUR_LOG") != nullptr;
    if (off || !Ready()) return;
    {   static unsigned loads = albw_state_loads();
        if (loads != albw_state_loads()) { loads = albw_state_loads(); CheckAfterLoad(); } }
    const CPU at = *c;
    // how far the view reaches past the 3DS's: the camera pulled back (Camera zoom below 1) and the view wider
    const float zoom = P::world_zoom.load(std::memory_order_relaxed);
    const float out = zoom > .05f && zoom < 1.f ? 1.f / zoom : 1.f;
    const float wide = std::max(1.f, P::view_aspect.load(std::memory_order_relaxed) / (400.f / 240.f));
    const uint32_t sm = rd32(kSceneMgr), pd = rd32(kPlayerData);
    const bool have = sm >= 0x00100000u && k_region_state(sm) && pd >= 0x00100000u && k_region_state(pd);
    const int course = have ? static_cast<int8_t>(g_mem[sm + SmCourse]) : -1;
    const int pending = have ? static_cast<int8_t>(g_mem[sm + SmPending]) : 0;
    const bool on = have && (course == 0 || course == 1) && pending == -1 && (out > 1.01f || wide > 1.01f) &&
                    !P::original.load(std::memory_order_relaxed);
    if (dbg > 0 && frame_no % 600 == 1)
        std::fprintf(stderr, "albw: neighbours: frame %u: course %d scene %d pending %d, view %.2f x %.2f, areas %d\n", frame_no, course,
                     have ? static_cast<int32_t>(rd32(sm + SmScene)) : -9, pending, out, wide, areas_state.load());
    if (!on) { FreeAll(at, "off the overworld, a scene change, or the 3DS's view"); return; }
    if (areas_state.load() == 0 && !areas_state.exchange(1)) std::thread(ReadAreas).detach();
    if (areas_state.load() != 2) return;
    const uint32_t ppos = rd32(pd + 0x1C);
    if (ppos < 0x00100000u || !k_region_state(ppos)) return;
    float lx, lz;
    std::memcpy(&lx, g_mem + ppos, 4);
    std::memcpy(&lz, g_mem + ppos + 8, 4);
    const int scene = static_cast<int32_t>(rd32(sm + SmScene));
    std::lock_guard<std::mutex> g(areas_lock);
    // wanted: this course's other areas whose square reaches into the view around Link, nearest first, at most kSlots
    const float reach_x = 16.f * out * wide * 1.15f, reach_z = 16.f * out * 1.25f;
    std::vector<std::pair<float, int>> cand;
    for (int i = 0; i < static_cast<int>(areas.size()); i++) {
        const Area& a = areas[i];
        if (a.course != course || a.scene == scene) continue;
        const float dx = a.x - lx, dz = a.z - lz;
        if (std::fabs(dx) >= reach_x + a.hx || std::fabs(dz) >= reach_z + a.hz) continue;
        cand.push_back({dx * dx + dz * dz, i});
    }
    std::sort(cand.begin(), cand.end());
    if (cand.size() > kSlots) cand.resize(kSlots);
    // what is no longer wanted goes
    for (int i = 0; i < kSlots; i++) {
        const SlotRec s = ReadSlot(i);
        if (s.area < 0) continue;
        bool keep = s.area < static_cast<int>(areas.size());
        if (keep) { keep = false; for (const auto& w : cand) keep |= w.second == s.area; }
        if (!keep) SlotFree(at, i, "out of view");
    }
    // the nearest wanted area not loaded, one a frame, into a slot free for 3 frames (the game's last command list may
    // still read the bytes of one freed now)
    for (const auto& w : cand) {
        bool loaded = false;
        int free_i = -1;
        for (int i = 0; i < kSlots; i++) {
            const SlotRec s = ReadSlot(i);
            if (s.area == w.second) loaded = true;
            if (s.area < 0 && free_i < 0 && frame_no - s.freed_frame > 3) free_i = i;
        }
        if (loaded) continue;
        if (free_i < 0) break;
        if (retry_at.count(w.second) && frame_no < retry_at[w.second]) continue;
        Prepared p;
        if (!TakePrepared(w.second, p)) continue;   // (asked for: a later frame; the next nearest may be ready)
        if (!SlotLoad(at, free_i, w.second, areas[w.second], p)) retry_at[w.second] = frame_no + 600;
        break;
    }
    for (const auto& w : cand) { Prepared p; bool loaded = false; for (int i = 0; i < kSlots; i++) loaded |= ReadSlot(i).area == w.second;
        if (!loaded) { std::lock_guard<std::mutex> g2(prep_lock); if (!prepared.count(w.second) && !prep_busy.count(w.second)) { prep_busy.insert(w.second); prep_queue.push_back(w.second); prep_cv.notify_one(); } } }
    TrimPrepared(cand);
}

// the main loop, entered once: its frame function (the framework's virtual +0x64) hooked
void MainLoopHook(CPU* c) {
    if (dbg < 0) dbg = std::getenv("PWR_ALBW_NEIGHBOUR_LOG") != nullptr;
    static bool done = false;
    if (done) return;
    done = true;
    const uint32_t self = c->r[0], vt = self >= 0x00100000u && k_region_state(self) ? rd32(self) : 0;
    const uint32_t fn = vt ? rd32(vt + 0x64) : 0;
    if (!fn || !rt_has_code(fn) || !rt_add_call_hook(fn & ~1u, FrameHook))
        std::fprintf(stderr, "albw: neighbours: the game's frame function was not found (%08x): the view past the area stays as the game has it\n", fn);
    else if (dbg > 0) std::fprintf(stderr, "albw: neighbours: the game's frame: %06X\n", fn);
}

}  // namespace

// pica_vk.c: a draw whose vertices are in the block (a neighbour's terrain): drawn behind the game's own
extern "C" int albw_neighbour_draw(uint32_t va) { return va >= kHeaps && va < kBlock + kBlockSize; }

// screen.cpp (at the start): the frame hook, where the game's code is as albw-native knows it
extern "C" void albw_neighbours_install(void) {
    for (const uint32_t pc : kCalls)
        if (!pc || !rt_has_code(pc)) {
            std::fprintf(stderr, "albw: neighbours: the game's code is not where albw-native has it (%06X): the view past the area stays as the game has it\n", pc);
            return;
        }
    if (rt_add_call_hook(kMainLoop, MainLoopHook)) std::fprintf(stderr, "albw: neighbours: the terrain around the area drawn where the view reaches past it\n");
}
