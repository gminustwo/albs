// aLinkBetweenScreens: the game's button symbols as the player's device names the button each is bound to. The game writes
// the 3DS's buttons with its fonts: Ⓐ Ⓑ Ⓧ Ⓨ are their characters U+E000 to U+E003. Each shows the button the 3DS's is on
// now (glyphs.cpp: the bindings, in the menus' layout where it holds, in play's elsewhere): on an Xbox or Nintendo pad
// the game's own glyph of the button its label names (in play the 3DS's A is an Xbox pad's B, the right one, so Ⓐ shows
// the game's Ⓑ; in menus its A), on a PlayStation pad the symbol in the game's ring, on the keyboard the key (its letter
// or digit as the game's own font draws it, in the ring; Space: a drawn space sign; a key with a longer name leaves the
// game's glyph).
//
// The four cells are drawn as the renderer uploads the font's sheet (albw_font_sheet_patch), never in the game's memory:
// the sheet's bytes stay the game's, so a texture pack's sheet (ALBW 4K's, eight times as large) is still found by their
// hash and shown, with the cells drawn into it at its size, and the dumps are the game's. (Until 2026-12-09 the cells were
// drawn in the game's memory: the sheet's hash changed, and ALBW 4K's font was dropped for the game's own whenever they
// were.) When the menus' layout comes and goes (a dialog over play) only the four cells are sent again
// (albw_font_sheet_cells: pica_vk.c draws them into the pack's sheet in place, not its 128 MB again). The game lays its
// texts out once (its menus' labels long before they show), so a glyph's pixels are what must change: which glyph a
// character is (its CMAP) is read only then.
// ALBW_BUTTON_ICONS=playstation|keyboard|xbox|nintendo forces one (tests).
//
// The fonts are found in the game's memory by their headers (a scan on a worker thread every 2 s), read as the game
// relocated them (absolute pointers): where the four glyphs and the keys' letters are in the sheet. PWR_ALBW_FONTDBG=1
// logs what is found and drawn.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>
#include "cpu.h"
#include "common/cityhash.h"
#ifdef _WIN32
#include <windows.h>
#endif
extern "C" int* input_key_binds(void);   // input.c: each control's key (SDL keycode), -1 for none
#include "albw/button_glyphs.h"

namespace {

namespace G = ALBW::ButtonGlyphs;

struct Font {
    uint32_t a = 0, sheets = 0, sheet_size = 0, nsheets = 0, cols = 0, rows = 0, sw = 0, sh = 0, cmap = 0;
    int fmt = 0, cw = 0, ch = 0;
};
struct Rect {   // a glyph's cell in its sheet (pixels, the sheet's rows as the game keeps them)
    int x = 0, y = 0, w = 0, h = 0;
    bool ok = false;
};
bool Same(const Rect& a, const Rect& c) { return a.ok == c.ok && a.x == c.x && a.y == c.y && a.w == c.w && a.h == c.h; }
// The sheets drawn into: the game's font sheet as ALBW 4K names its two versions (512x1024 A4)
constexpr uint64_t kSheets[] = {0x6E6BEE6B031136F8ull, 0xD8373A57FACBA0EAull};

// What the four cells show: 0 the game's own, 0x200 + f the game's glyph of face f, 0x10 + s a PlayStation symbol (0
// Cross, 1 Circle, 2 Triangle, 3 Square), 0x100 + c a key (its character)
struct Plan {
    bool ok = false;
    uint32_t sw = 0, sh = 0;
    Rect cell[4];   // the four glyphs' cells
    Rect key[4];    // the keys' letters' cells, where a face shows a key
    int kind[4] = {};
};

std::mutex lock;
Font font;                 // the font the cells are in (lock)
bool have_font = false;    // (lock)
Plan plan;                 // (lock)
std::atomic<unsigned> version{1};
std::atomic<bool> scanning{false};
int dbg = -1;
// the cells as the game (or a pack) has them, per size of the sheet's upload: saved at a whole upload, so that the cells
// alone can be drawn again (lock)
struct Saved { Rect cell[4], key[4]; std::vector<uint8_t> px[8]; };
std::map<std::pair<uint32_t, uint32_t>, Saved> saved;

bool Used(uint32_t a);
// in the game's linear memory, and used (every 64 KB of it)
bool InRam(uint32_t a, uint32_t n) {
    if (!(a >= 0x14000000u && a + n <= 0x1C000000u && a + n >= a)) return false;
    for (uint32_t c = a & ~0xFFFFu; c < a + n; c += 0x10000u)
        if (!Used(c)) return false;
    return true;
}
// the game has used this 64 KB of its memory: on Windows a page is committed when first touched (runtime.c), and the
// scan must not touch, and so commit, what the game never did (save states keep what is committed)
bool Used(uint32_t a) {
#ifdef _WIN32
    MEMORY_BASIC_INFORMATION mbi;
    return VirtualQuery(g_mem + a, &mbi, sizeof mbi) && mbi.State == MEM_COMMIT;
#else
    (void)a;
    return true;   // (an untouched page reads as the shared zero page)
#endif
}

uint32_t Ptr(const Font& f, uint32_t p) { return p >= f.a ? p : f.a + p; }   // (relocated by the game, or an offset)

// a character's glyph in a font (its CMAP chain), or -1
int GlyphIndex(const Font& f, uint32_t code) {
    uint32_t cmap = f.cmap;
    for (int guard = 0; cmap && guard < 64; guard++) {
        if (!InRam(cmap, 0x18) || std::memcmp(g_mem + cmap, "CMAP", 4)) break;
        const uint32_t lo = rd16(cmap + 8), hi = rd16(cmap + 10), method = rd16(cmap + 12), pnext = rd32(cmap + 16);
        if (method == 2) {   // (a scan list: any codes)
            const uint32_t n = rd16(cmap + 0x14);
            for (uint32_t k = 0; k < n && k < 0x4000; k++)
                if (rd16(cmap + 0x16 + 4 * k) == code) return static_cast<int>(rd16(cmap + 0x18 + 4 * k));
        } else if (code >= lo && code <= hi) {
            if (method == 0) return static_cast<int>(rd16(cmap + 0x14) + code - lo);
            if (method == 1) { const uint32_t v = rd16(cmap + 0x14 + 2 * (code - lo)); return v == 0xFFFF ? -1 : static_cast<int>(v); }
        }
        cmap = pnext ? Ptr(f, pnext) - 8 : 0;
    }
    return -1;
}

// a glyph's cell (geometry only); not ok outside the font's first sheet (the one drawn into)
Rect CellOf(const Font& f, int glyph) {
    Rect r;
    const uint32_t per = f.cols * f.rows;
    if (glyph < 0 || !per || static_cast<uint32_t>(glyph) >= per) return r;
    const uint32_t cell = static_cast<uint32_t>(glyph);
    r.x = static_cast<int>((cell % f.cols) * static_cast<uint32_t>(f.cw + 1) + 1);
    r.y = static_cast<int>((cell / f.cols) * static_cast<uint32_t>(f.ch + 1) + 1);
    r.w = f.cw;
    r.h = f.ch;
    r.ok = r.x + r.w <= static_cast<int>(f.sw) && r.y + r.h <= static_cast<int>(f.sh);
    return r;
}

// Read a font at `a` (its header): true when it writes the four buttons in its first sheet, and that sheet is one drawn into
bool ReadFont(uint32_t a, Font& out) {
    if (!InRam(a, 0x40) || rd16(a + 4) != 0xFEFF) return false;
    const uint32_t finf = a + rd16(a + 6);
    if (!InRam(finf, 0x20) || std::memcmp(g_mem + finf, "FINF", 4)) return false;
    Font f;
    f.a = a;
    // (A Link Between Worlds' fonts are FFNT, version 4: their FINF's pointers 4 bytes on, the sheets' count a byte at
    // TGLP +0xA; their CMAP as CFNT's)
    const bool ffnt = !std::memcmp(g_mem + a, "FFNT", 4);
    const uint32_t ptglp = rd32(finf + (ffnt ? 0x14 : 0x10)), pcmap = rd32(finf + (ffnt ? 0x1C : 0x18));
    const uint32_t tglp = Ptr(f, ptglp) - 8;
    f.cmap = pcmap ? Ptr(f, pcmap) - 8 : 0;
    if (!InRam(tglp, 0x20) || std::memcmp(g_mem + tglp, "TGLP", 4)) return false;
    f.cw = g_mem[tglp + 8];
    f.ch = g_mem[tglp + 9];
    f.sheet_size = rd32(tglp + 12);
    f.nsheets = ffnt ? g_mem[tglp + 10] : rd16(tglp + 16);
    f.fmt = static_cast<int>(rd16(tglp + 18));
    f.cols = rd16(tglp + 20);
    f.rows = rd16(tglp + 22);
    f.sw = rd16(tglp + 24);
    f.sh = rd16(tglp + 26);
    f.sheets = Ptr(f, rd32(tglp + 28));
    if (dbg > 0) std::fprintf(stderr, "fontglyphs: font %08x: cell %dx%d, %u sheets of %ux%u format %d (%u x %u cells, %u bytes) at %08x\n",
                              a, f.cw, f.ch, f.nsheets, f.sw, f.sh, f.fmt, f.cols, f.rows, f.sheet_size, f.sheets);
    if (!f.cols || !f.rows || !f.sw || !f.sh || !f.nsheets || !InRam(f.sheets, f.sheet_size)) return false;
    for (int i = 0; i < 4; i++)
        if (!CellOf(f, GlyphIndex(f, 0xE000u + static_cast<uint32_t>(i))).ok) return false;
    const uint64_t h = Common::CityHash64(reinterpret_cast<const char*>(g_mem + f.sheets), f.sheet_size);
    bool known = false;
    for (const uint64_t k : kSheets) known |= h == k;
    if (dbg > 0) std::fprintf(stderr, "fontglyphs:   its buttons in the first sheet, hash %016llx%s\n", static_cast<unsigned long long>(h),
                              known ? " (drawn into)" : " (not one drawn into)");
    if (!known) return false;
    out = f;
    return true;
}

void Scan() {
    Font f{};
    bool any = false;
    for (uint32_t chunk = 0x14000000u; chunk < 0x1C000000u && !any; chunk += 0x10000u) {   // (the 128 MB linear heap)
        if (!Used(chunk)) continue;
        const uint32_t end = chunk + 0x10000u - 4;
        for (uint32_t a = chunk; a < end && !any; a += 4) {
            const uint8_t* p = g_mem + a;
            if ((p[0] == 'C' && p[1] == 'F' && p[2] == 'N' && (p[3] == 'T' || p[3] == 'U')) || (p[0] == 'F' && p[1] == 'F' && p[2] == 'N' && p[3] == 'T'))
                any = ReadFont(a, f);
        }
    }
    std::lock_guard<std::mutex> g(lock);
    have_font = any;
    if (any) font = f;
}

// ---- drawing the cells (render thread) ----
// a PlayStation symbol's coverage 0..1 at (x, y) in a unit box about its middle (-.5 to .5, y down)
float SymbolCover(int symbol, float x, float y) {
    const float t = .055f, aa = .03f;   // the line's half width, its soft edge
    const auto line = [&](float d) { return std::clamp((t - d) / aa + .5f, 0.f, 1.f); };
    const auto seg = [&](float ax, float ay, float bx, float by) {
        const float vx = bx - ax, vy = by - ay, wx = x - ax, wy = y - ay;
        const float k = std::clamp((wx * vx + wy * vy) / (vx * vx + vy * vy), 0.f, 1.f);
        return std::hypot(wx - vx * k, wy - vy * k);
    };
    switch (symbol) {
    case 0: return line(std::min(seg(-.19f, -.19f, .19f, .19f), seg(-.19f, .19f, .19f, -.19f)));   // Cross
    case 1: return line(std::fabs(std::hypot(x, y) - .18f));                                         // Circle
    case 2: return line(std::min({seg(0.f, -.2f, -.19f, .14f), seg(-.19f, .14f, .19f, .14f), seg(.19f, .14f, 0.f, -.2f)}));   // Triangle
    default: return line(std::fabs(std::max(std::fabs(x), std::fabs(y)) - .16f));                   // Square
    }
}

// A block of pixels: a cell at the upload's scale, rows as the sheet keeps them (top first)
struct Block {
    int w = 0, h = 0;
    std::vector<uint8_t> px;
    uint8_t* at(int x, int y) { return px.data() + (static_cast<std::size_t>(y) * w + x) * 4; }
    const uint8_t* at(int x, int y) const { return px.data() + (static_cast<std::size_t>(y) * w + x) * 4; }
};
// the upload's pixel of the sheet's (x, y) (rows bottom first: the sheet's rows as the game keeps them run up it)
uint8_t* Px(uint8_t* rgba, uint32_t w, uint32_t h, int x, int y) { return rgba + (static_cast<std::size_t>(h - 1 - static_cast<uint32_t>(y)) * w + static_cast<uint32_t>(x)) * 4; }
Block ReadBlock(uint8_t* rgba, uint32_t w, uint32_t h, const Rect& r, int k) {
    Block b;
    b.w = r.w * k; b.h = r.h * k;
    b.px.resize(static_cast<std::size_t>(b.w) * b.h * 4);
    for (int y = 0; y < b.h; y++)
        for (int x = 0; x < b.w; x++) std::memcpy(b.at(x, y), Px(rgba, w, h, r.x * k + x, r.y * k + y), 4);
    return b;
}

// What a cell shows by its kind, from the cells as the game has them (own: the four; keys: the keys' letters)
Block Compose(int face, int kind, const Block own[4], const Block keys[4]) {
    if (!kind) return own[face];
    if (kind >= 0x200) return own[kind - 0x200];
    Block out = own[face];
    // the ring's bounds in the cell: its middle and size
    int bx0 = out.w, by0 = out.h, bx1 = -1, by1 = -1;
    for (int y = 0; y < out.h; y++)
        for (int x = 0; x < out.w; x++)
            if (out.at(x, y)[3] > 96) { bx0 = std::min(bx0, x); by0 = std::min(by0, y); bx1 = std::max(bx1, x); by1 = std::max(by1, y); }
    if (bx1 < 0) return out;
    const float side = static_cast<float>(std::max(bx1 - bx0 + 1, by1 - by0 + 1));
    const float cx = (bx0 + bx1 + 1) * .5f, cy = (by0 + by1 + 1) * .5f;
    const char ch = kind >= 0x100 ? static_cast<char>(kind - 0x100) : 0;
    const Block& key = keys[face];
    // the key's letter: its bounds in its cell, fitted into the ring's middle (its larger side 0.44 of the ring's)
    int kx0 = key.w, ky0 = key.h, kx1 = -1, ky1 = -1;
    for (int y = 0; ch && ch != ' ' && y < key.h; y++)
        for (int x = 0; x < key.w; x++)
            if (key.at(x, y)[3] > 64) { kx0 = std::min(kx0, x); ky0 = std::min(ky0, y); kx1 = std::max(kx1, x); ky1 = std::max(ky1, y); }
    const float kfit = kx1 >= 0 ? .44f * side / static_cast<float>(std::max(kx1 - kx0 + 1, ky1 - ky0 + 1)) : 0.f;
    for (int y = 0; y < out.h; y++)
        for (int x = 0; x < out.w; x++) {
            const float u = (x + .5f - cx) / side, v = (y + .5f - cy) / side;
            if (std::hypot(u, v) >= .345f) continue;   // the ring (and its glow) as it is
            float a = 0.f;   // inside: the symbol or the key
            if (kind < 0x100) {
                for (int j = 0; j < 4; j++)
                    for (int m = 0; m < 4; m++) a += SymbolCover(kind - 0x10, u + (m - 1.5f) / 4.f / side, v + (j - 1.5f) / 4.f / side) / 16.f;
            } else if (ch == ' ') {   // the space bar's sign: a low bracket
                const float t = .05f, bx = std::fabs(u), base = .1f;
                a = (bx < .22f && std::fabs(v - base) < t) || (std::fabs(bx - .22f) < t && v > -.02f && v < base + t) ? 1.f : 0.f;
            } else if (kfit > 0.f) {   // the key's own glyph, scaled (bilinear)
                const float gx = (x + .5f - cx) / kfit + (kx0 + kx1 + 1) * .5f - .5f, gy = (y + .5f - cy) / kfit + (ky0 + ky1 + 1) * .5f - .5f;
                const int ix = static_cast<int>(std::floor(gx)), iy = static_cast<int>(std::floor(gy));
                const float fx = gx - ix, fy = gy - iy;
                const auto al = [&](int qx, int qy) { return qx < 0 || qy < 0 || qx >= key.w || qy >= key.h ? 0.f : key.at(qx, qy)[3] / 255.f; };
                a = (al(ix, iy) * (1 - fx) + al(ix + 1, iy) * fx) * (1 - fy) + (al(ix, iy + 1) * (1 - fx) + al(ix + 1, iy + 1) * fx) * fy;
            }
            uint8_t* o = out.at(x, y);
            o[0] = o[1] = o[2] = 255;
            o[3] = static_cast<uint8_t>(std::lround(std::clamp(a, 0.f, 1.f) * 255.f));
        }
    return out;
}

// the four cells for an upload as the plan has them, from the cells saved at its whole upload; false when one needed is
// not saved (a key not seen then: the whole sheet again)
bool Cells(const Plan& p, const Saved& s, int k, Block out[4]) {
    Block own[4], keys[4];
    for (int i = 0; i < 4; i++) {
        if (!Same(s.cell[i], p.cell[i]) || s.px[i].empty()) return false;
        own[i].w = p.cell[i].w * k; own[i].h = p.cell[i].h * k; own[i].px = s.px[i];
    }
    for (int i = 0; i < 4; i++) {
        const int kind = p.kind[i];
        if (kind > 0x100 + ' ' && kind < 0x200) {
            if (!Same(s.key[i], p.key[i]) || s.px[4 + i].empty()) return false;
            keys[i].w = p.key[i].w * k; keys[i].h = p.key[i].h * k; keys[i].px = s.px[4 + i];
        }
    }
    for (int i = 0; i < 4; i++) out[i] = Compose(i, p.kind[i], own, keys);
    return true;
}

}  // namespace

// glyphs.cpp (albw_glyph_sheet): whether a texture is a font sheet the cells are drawn into (by its bytes' hash)
extern "C" int albw_font_sheet(const uint8_t* level0, uint32_t w, uint32_t h, int fmt) {
    if (w != 512 || h != 1024 || fmt != 11) return 0;
    const uint64_t k = Common::CityHash64(reinterpret_cast<const char*>(level0), std::size_t{w} * h / 2);
    for (const uint64_t s : kSheets) if (k == s) return 1;
    return 0;
}
extern "C" unsigned albw_font_version(void) { return version.load(std::memory_order_relaxed); }

// glyphs.cpp (albw_glyph_patch): the cells drawn into a whole upload of the sheet (RGBA, rows bottom first, the game's
// size or a whole multiple: a pack's), the game's (or the pack's) cells saved first
extern "C" void albw_font_sheet_patch(uint8_t* rgba, uint32_t w, uint32_t h) {
    std::lock_guard<std::mutex> g(lock);
    const Plan p = plan;
    if (!p.ok || !p.sw || w % p.sw || h % p.sh || w / p.sw != h / p.sh) return;
    const int k = static_cast<int>(w / p.sw);
    Saved& s = saved[{w, h}];
    for (int i = 0; i < 4; i++) {
        s.cell[i] = p.cell[i];
        s.px[i] = ReadBlock(rgba, w, h, p.cell[i], k).px;
        s.key[i] = p.key[i];
        s.px[4 + i] = p.key[i].ok ? ReadBlock(rgba, w, h, p.key[i], k).px : std::vector<uint8_t>{};
    }
    Block cells[4];
    if (!Cells(p, s, k, cells)) return;
    for (int i = 0; i < 4; i++)
        for (int y = 0; y < cells[i].h; y++)
            for (int x = 0; x < cells[i].w; x++) std::memcpy(Px(rgba, w, h, p.cell[i].x * k + x, p.cell[i].y * k + y), cells[i].at(x, y), 4);
}

// pica_vk.c: the four cells alone for an upload of w x h already shown (the menus' layout came or went): each with its
// place in the upload (x, and y in its rows, bottom first) and its pixels in those rows; false when they cannot be (the
// whole sheet again)
extern "C" int albw_font_sheet_cells(uint32_t w, uint32_t h, void (*emit)(void* ctx, int x, int y, int cw, int ch, const uint8_t* rgba), void* ctx) {
    std::lock_guard<std::mutex> g(lock);
    const Plan p = plan;
    const auto it = saved.find({w, h});
    if (!p.ok || it == saved.end() || !p.sw || w % p.sw || h % p.sh) return 0;
    const int k = static_cast<int>(w / p.sw);
    Block cells[4];
    if (!Cells(p, it->second, k, cells)) return 0;
    std::vector<uint8_t> rows;
    for (int i = 0; i < 4; i++) {
        const Block& c = cells[i];
        rows.resize(c.px.size());
        for (int y = 0; y < c.h; y++) std::memcpy(rows.data() + static_cast<std::size_t>(c.h - 1 - y) * c.w * 4, c.at(0, y), static_cast<std::size_t>(c.w) * 4);
        emit(ctx, p.cell[i].x * k, static_cast<int>(h) - (p.cell[i].y + p.cell[i].h) * k, c.w, c.h, rows.data());
    }
    return 1;
}

extern "C" void albw_font_glyphs_frame(void) {
    if (dbg < 0) dbg = std::getenv("PWR_ALBW_FONTDBG") != nullptr;
    static double last_scan;
    const double now = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
    static const bool no_scan = std::getenv("PWR_ALBW_NO_FONTSCAN") != nullptr;   // (a test: memory watches see no scan)
    if (!no_scan && now - last_scan >= 2.0 && !scanning.exchange(true)) {
        last_scan = now;
        std::thread([] { Scan(); scanning = false; }).detach();
    }
    static int forced = -1;   // ALBW_BUTTON_ICONS
    if (forced < 0) {
        const char* e = std::getenv("ALBW_BUTTON_ICONS");
        forced = !e ? 0 : !std::strcmp(e, "playstation") ? 1 : !std::strcmp(e, "keyboard") ? 2 : !std::strcmp(e, "xbox") ? 3 : !std::strcmp(e, "nintendo") ? 4 : 0;
    }
    const unsigned device = G::device.load(std::memory_order_relaxed);
    const bool ps = forced == 1 || (!forced && device == G::PlayStation);
    const bool letters = forced == 3 || forced == 4 || (!forced && (device == G::Xbox || device == G::Nintendo));   // (the pad's labels)
    const bool keyboard = forced == 2 || (!forced && device == G::Keyboard);
    const u32 shown = G::shown.load(std::memory_order_relaxed), symbols = G::symbols.load(std::memory_order_relaxed);
    const int* keys = input_key_binds();
    std::lock_guard<std::mutex> g(lock);
    Plan p;
    if (have_font && std::memcmp(g_mem + font.a, "CFN", 3) && std::memcmp(g_mem + font.a, "FFNT", 4)) have_font = false;   // (gone)
    if (have_font) {
        p.ok = true;
        p.sw = font.sw; p.sh = font.sh;
        for (int i = 0; i < 4; i++) p.cell[i] = CellOf(font, GlyphIndex(font, 0xE000u + static_cast<uint32_t>(i)));
        for (int i = 0; i < 4; i++) {
            p.ok &= p.cell[i].ok;
            int kind = 0;
            if (letters) {   // the game's glyph of the face whose letter the button bears
                const u32 f = G::Shown(shown, static_cast<u32>(i));
                if (f != static_cast<u32>(i)) kind = 0x200 + static_cast<int>(f);
            } else if (ps) {   // the symbol of the button it is bound to
                const u32 sym = G::SymbolOf(symbols, static_cast<u32>(i));
                if (sym) kind = 0x10 + (sym == G::Cross ? 0 : sym == G::Circle ? 1 : sym == G::Triangle ? 2 : 3);
            } else if (keyboard && keys) {   // A, B, X, Y are the controls 0..3 (input.c)
                const int key = keys[i];
                const char c = key == ' ' ? ' ' : key >= '0' && key <= '9' ? static_cast<char>(key) : key >= 'a' && key <= 'z' ? static_cast<char>(key - 'a' + 'A') : 0;
                if (c == ' ') kind = 0x100 + ' ';
                else if (c) {
                    p.key[i] = CellOf(font, GlyphIndex(font, static_cast<uint32_t>(c)));
                    if (p.key[i].ok) kind = 0x100 + c;
                }
            }
            p.kind[i] = kind;
        }
    }
    bool changed = p.ok != plan.ok || p.sw != plan.sw || std::memcmp(p.kind, plan.kind, sizeof p.kind);
    for (int i = 0; i < 4 && !changed; i++) changed = !Same(p.cell[i], plan.cell[i]) || !Same(p.key[i], plan.key[i]);
    if (changed) {
        plan = p;
        version.fetch_add(1);
        if (dbg > 0) std::fprintf(stderr, "fontglyphs: the cells: %x %x %x %x%s\n", p.kind[0], p.kind[1], p.kind[2], p.kind[3], p.ok ? "" : " (no font)");
    }
}
