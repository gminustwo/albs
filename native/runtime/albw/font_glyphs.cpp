// aLinkBetweenScreens: the game's button symbols as the player's device names the button each is bound to. The game writes
// the 3DS's buttons with its fonts: Ⓐ Ⓑ Ⓧ Ⓨ are their characters U+E000 to U+E003, and L and R (a box with the letter)
// U+E004 and U+E005 (the delete prompt's X, L and R written so: below). Each face shows the button the 3DS's is on
// now (glyphs.cpp: the bindings, in the menus' layout where it holds, in play's elsewhere): on an Xbox or Nintendo pad
// the game's own glyph of the button its label names (in play the 3DS's A is an Xbox pad's B, the right one, so Ⓐ shows
// the game's Ⓑ; in menus its A), on a PlayStation pad the symbol in the game's ring, on the keyboard the key (its letter
// or digit as the game's own font draws it, in the ring; Space: a drawn space sign; a key with a longer name leaves the
// game's glyph). L and R show the name of the button each is bound to in their box (L1, RB, a key's letter: glyphs.cpp
// albw_shoulder_mark), in the font's own letters, or the PlayStation symbol of a face button.
//
// The cells are drawn as the renderer uploads the font's sheet (albw_font_sheet_patch), never in the game's memory:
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
#ifdef __SWITCH__
#include "nx.h"
#endif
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
#include "release.h"
#include "common/cityhash.h"
#ifdef _WIN32
#include <windows.h>
#endif
extern "C" int* input_key_binds(void);   // input.c: each control's key (SDL keycode), -1 for none
extern "C" int albw_shoulder_mark(int which, char* text, unsigned* symbol);   // glyphs.cpp: what L and R show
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
// The sheets drawn into: the game's font sheet as ALBW 4K names its two versions (512x1024 A4), and the Japanese game's
// (1024x1024: its kanji too, the cells the same size)
constexpr uint64_t kSheets[] = {0x6E6BEE6B031136F8ull, 0xD8373A57FACBA0EAull, 0x7BABD0847973CE86ull};

// The cells drawn: the four faces' (U+E000 to U+E003), then L's and R's (U+E004, U+E005; a font without them: theirs left)
constexpr int kCells = 6;
// What a cell shows: 0 the game's own, 0x200 + f the game's glyph of face f, 0x10 + s a PlayStation symbol (0 Cross, 1
// Circle, 2 Triangle, 3 Square), 0x100 + c a key (its character), 0x300 + n a name of n characters (L's and R's: the
// characters' cells in key[])
struct Plan {
    bool ok = false;
    uint32_t sw = 0, sh = 0;
    Rect cell[kCells];   // the glyphs' cells
    Rect key[kCells][2]; // the characters' cells, where a cell shows a key or a name
    int kind[kCells] = {};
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
struct Saved { Rect cell[kCells], key[kCells][2]; std::vector<uint8_t> px[kCells * 3]; };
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
#elif defined(__SWITCH__)
    return albw_nx_guest_present(a);   // (nothing is behind the parts the game was not given there: nx.c)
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

// a character's glyph in `font` (lock), looked up once: each look walks the font's tables, asking the system at every step
// whether the memory is there, and each frame looks up the same few characters (more than half of the main thread's time
// on Windows, 2026-12-22). Scan empties it when it finds another font, the frame function when the font is gone.
std::map<uint32_t, int> glyph_of;   // (lock)
int GlyphOfFont(uint32_t code) {
    const auto it = glyph_of.find(code);
    if (it != glyph_of.end()) return it->second;
    return glyph_of[code] = GlyphIndex(font, code);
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
    Font f{}, had{};
    bool any = false;
    {   // the font it has, still there: no need to look through the whole heap
        std::lock_guard<std::mutex> g(lock);
        if (have_font) { had = font; any = true; }
    }
    if (any) any = ReadFont(had.a, f);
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
    if (!any || !have_font || f.a != font.a || f.cmap != font.cmap || f.sheets != font.sheets) glyph_of.clear();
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

// L's or R's box with what it shows now: the letter inside cleared, and the name's characters (the font's own glyphs,
// side by side, fitted into the box's middle) or a PlayStation symbol drawn in the box's place of it
Block ComposeBox(const Block& own, int kind, const Block chars[2]) {
    Block out = own;
    if (!kind) return out;
    int bx0 = out.w, by0 = out.h, bx1 = -1, by1 = -1;   // the box's bounds
    for (int y = 0; y < out.h; y++)
        for (int x = 0; x < out.w; x++)
            if (out.at(x, y)[3] > 96) { bx0 = std::min(bx0, x); by0 = std::min(by0, y); bx1 = std::max(bx1, x); by1 = std::max(by1, y); }
    if (bx1 < 0) return out;
    const float cx = (bx0 + bx1 + 1) * .5f, cy = (by0 + by1 + 1) * .5f;
    // the inside: the box less its stroke (a seventh of the box), all of it cleared (the old letter reaches near the
    // stroke), the name a little in from it
    const int sx = std::max(1, static_cast<int>(std::lround(.14f * static_cast<float>(bx1 - bx0 + 1))));
    const int sy = std::max(1, static_cast<int>(std::lround(.14f * static_cast<float>(by1 - by0 + 1))));
    const int cl = bx0 + sx, cr = bx1 - sx, ct = by0 + sy, cb = by1 - sy;
    if (cr - cl < 3 || cb - ct < 3) return out;
    const float margin = .05f * static_cast<float>(std::min(bx1 - bx0, by1 - by0) + 1);
    const float ix0 = cl + margin, ix1 = cr + 1 - margin, iy0 = ct + margin, iy1 = cb + 1 - margin;
    // the characters' ink bounds in their cells, and one scale for both: the name within the box's inside
    const int n = kind >= 0x300 ? kind - 0x300 : 0;
    int gx0[2], gx1[2], gy0 = 1 << 20, gy1 = -1;
    float wsum = 0.f;
    for (int c = 0; c < n; c++) {
        gx0[c] = chars[c].w; gx1[c] = -1;
        for (int y = 0; y < chars[c].h; y++)
            for (int x = 0; x < chars[c].w; x++)
                if (chars[c].at(x, y)[3] > 64) { gx0[c] = std::min(gx0[c], x); gx1[c] = std::max(gx1[c], x); gy0 = std::min(gy0, y); gy1 = std::max(gy1, y); }
        if (gx1[c] < 0) return out;
        wsum += static_cast<float>(gx1[c] - gx0[c] + 1);
    }
    const float gap = n > 1 ? .12f * static_cast<float>(gy1 - gy0 + 1) : 0.f;
    const float fit = n ? std::min((ix1 - ix0) * .96f / (wsum + gap), (iy1 - iy0) * .9f / static_cast<float>(gy1 - gy0 + 1)) : 0.f;
    float left = cx - (wsum + gap) * fit * .5f;   // the first character's left edge in the cell
    float start[2] = {};
    for (int c = 0; c < n; c++) { start[c] = left; left += (static_cast<float>(gx1[c] - gx0[c] + 1) + gap) * fit; }
    for (int y = 0; y < out.h; y++)
        for (int x = 0; x < out.w; x++) {
            if (x < cl || x > cr || y < ct || y > cb) continue;   // (outside the box's inside: as it is)
            float a = 0.f;
            if (kind < 0x100) {   // a PlayStation symbol, in a unit box of the inside's size
                const float s = std::min(ix1 - ix0, iy1 - iy0) * 1.25f;
                for (int j = 0; j < 4; j++)
                    for (int m = 0; m < 4; m++) a += SymbolCover(kind - 0x10, (x + (m + .5f) / 4.f - cx) / s, (y + (j + .5f) / 4.f - cy) / s) / 16.f;
            } else {
                for (int c = 0; c < n; c++) {   // the character this pixel falls on (bilinear)
                    const float gx = (x + .5f - start[c]) / fit + gx0[c] - .5f, gy = (y + .5f - cy) / fit + (gy0 + gy1 + 1) * .5f - .5f;
                    if (gx < gx0[c] - 1.f || gx > gx1[c] + 1.f) continue;
                    const int qx = static_cast<int>(std::floor(gx)), qy = static_cast<int>(std::floor(gy));
                    const float fx = gx - qx, fy = gy - qy;
                    const auto al = [&](int px, int py) { return px < 0 || py < 0 || px >= chars[c].w || py >= chars[c].h ? 0.f : chars[c].at(px, py)[3] / 255.f; };
                    a = std::max(a, (al(qx, qy) * (1 - fx) + al(qx + 1, qy) * fx) * (1 - fy) + (al(qx, qy + 1) * (1 - fx) + al(qx + 1, qy + 1) * fx) * fy);
                }
            }
            uint8_t* o = out.at(x, y);
            o[0] = o[1] = o[2] = 255;
            o[3] = static_cast<uint8_t>(std::lround(std::clamp(a, 0.f, 1.f) * 255.f));
        }
    return out;
}

// the cells for an upload as the plan has them, from the cells saved at its whole upload; false when one needed is
// not saved (a key not seen then: the whole sheet again). A cell the font lacks (L, R) is left out (ok false).
bool Cells(const Plan& p, const Saved& s, int k, Block out[kCells]) {
    Block own[kCells], keys[kCells][2];
    for (int i = 0; i < kCells; i++) {
        if (!p.cell[i].ok) continue;
        if (!Same(s.cell[i], p.cell[i]) || s.px[i].empty()) return false;
        own[i].w = p.cell[i].w * k; own[i].h = p.cell[i].h * k; own[i].px = s.px[i];
    }
    for (int i = 0; i < kCells; i++) {
        const int kind = p.kind[i];
        const int nk = (kind > 0x100 + ' ' && kind < 0x200) ? 1 : kind >= 0x300 ? kind - 0x300 : 0;
        for (int c = 0; c < nk; c++) {
            const std::vector<uint8_t>& px = s.px[kCells + 2 * i + c];
            if (!Same(s.key[i][c], p.key[i][c]) || px.empty()) return false;
            keys[i][c].w = p.key[i][c].w * k; keys[i][c].h = p.key[i][c].h * k; keys[i][c].px = px;
        }
    }
    Block faces_keys[4];
    for (int i = 0; i < 4; i++) faces_keys[i] = keys[i][0];
    for (int i = 0; i < 4; i++) out[i] = Compose(i, p.kind[i], own, faces_keys);
    for (int i = 4; i < kCells; i++) if (p.cell[i].ok) out[i] = ComposeBox(own[i], p.kind[i], keys[i]);
    return true;
}

}  // namespace

// glyphs.cpp (albw_glyph_sheet): whether a texture is a font sheet the cells are drawn into (by its bytes' hash)
extern "C" int albw_font_sheet(const uint8_t* level0, uint32_t w, uint32_t h, int fmt) {
    if ((w != 512 && w != 1024) || h != 1024 || fmt != 11) return 0;
    const uint64_t k = Common::CityHash64(reinterpret_cast<const char*>(level0), std::size_t{w} * h / 2);
    for (const uint64_t s : kSheets) if (k == s) return 1;
    return 0;
}
// ---- the outline of a pack's letters (2026-12-13, issue #9: "a weird shadow behind all the text") ----
// The game's letters stand at full opacity in an outline of level 8 of 15 (136 of 255), and its text's shader takes that
// level as the border: below it is outline, above it the letter's color comes in. ALBW 4K draws its outline at about 176,
// so a third of the letter's color lay around each letter and filled its holes. The pack's level, the commonest one
// between clear and full, is brought to the game's as the sheet is decoded (textures.cpp, on its workers).
extern "C" void albw_font_sheet_outline(uint64_t hash, uint8_t* rgba, std::size_t pixels) {
    static const bool off = std::getenv("PWR_ALBW_NO_FONTOUTLINE") != nullptr;   // (a test: as before)
    bool sheet = false;
    for (const uint64_t s : kSheets) sheet |= hash == s;
    if (!sheet || off) return;
    std::size_t count[256] = {};
    for (std::size_t i = 0; i < pixels; i++) count[rgba[i * 4 + 3]]++;
    int level = 48;
    for (int a = 48; a < 240; a++) if (count[a] > count[level]) level = a;
    constexpr int kGame = 136;
    if (count[level] < pixels / 500 || std::abs(level - kGame) < 8) return;   // (no outline of one level, or the game's)
    uint8_t to[256];
    for (int a = 0; a < 256; a++)
        to[a] = static_cast<uint8_t>(a <= level ? (a * kGame + level / 2) / level : kGame + ((a - level) * (255 - kGame) + (255 - level) / 2) / (255 - level));
    for (std::size_t i = 0; i < pixels; i++) rgba[i * 4 + 3] = to[rgba[i * 4 + 3]];
    std::fprintf(stderr, "albw: the texture pack's font: its letters' outline brought to the game's (%d to %d of 255)\n", level, kGame);
}
extern "C" unsigned albw_font_version(void) { return version.load(std::memory_order_relaxed); }

// ---- the characters a pack's sheet lacks (2026-12-12, the user's state: a signpost's arrows) ----
// ALBW 4K's font has 279 of the game's 684 characters: the rest of its sheet is empty, and a text with one showed a gap
// (the signposts' arrows, French's oe, the quotation marks, the euro sign, Greek, Cyrillic, kana). They are drawn from the
// game's own sheet, enlarged to the pack's size: a character there is a white body over a halo of about half its opacity
// (level 8 of 15), which the pack draws as a sharp body over a soft halo, so each is enlarged on its own and the body's
// edge sharpened. The sheet's cells: 26 across (the Japanese game's 53), 40 down, 18 x 24 texels each, one between.
namespace {
constexpr int kDown = 40, kCellW = 18, kCellH = 24;
// the sheet's texel as the game keeps it (A4, 8 x 8 tiles in Morton order, rows from the top), 0 to 15
int SheetTexel(const uint8_t* level0, uint32_t w, int x, int y) {
    const uint32_t ux = static_cast<uint32_t>(x), uy = static_cast<uint32_t>(y);
    const uint32_t m = (ux & 1) | (uy & 1) << 1 | (ux & 2) << 1 | (uy & 2) << 2 | (ux & 4) << 2 | (uy & 4) << 3;
    const uint8_t v = level0[((uy / 8) * (w / 8) + ux / 8) * 32 + m / 2];
    return m & 1 ? v >> 4 : v & 15;
}
float Step01(float a, float b, float x) {
    const float t = std::clamp((x - a) / (b - a), 0.f, 1.f);
    return t * t * (3.f - 2.f * t);
}
// four taps of a cubic (Mitchell and Netravali's b and c) for each of the k positions in a texel: from the texel `first` on
struct Taps { int first; float w[4]; };
std::vector<Taps> TapsOf(int k, float b, float c) {
    const auto f = [&](float t) {
        t = std::fabs(t);
        if (t < 1.f) return ((12 - 9 * b - 6 * c) * t * t * t + (-18 + 12 * b + 6 * c) * t * t + (6 - 2 * b)) / 6.f;
        return t < 2.f ? ((-b - 6 * c) * t * t * t + (6 * b + 30 * c) * t * t + (-12 * b - 48 * c) * t + (8 * b + 24 * c)) / 6.f : 0.f;
    };
    std::vector<Taps> out(static_cast<std::size_t>(k));
    for (int i = 0; i < k; i++) {
        const float u = (static_cast<float>(i) + .5f) / static_cast<float>(k) - .5f;
        Taps& t = out[static_cast<std::size_t>(i)];
        t.first = static_cast<int>(std::floor(u)) - 1;
        for (int j = 0; j < 4; j++) t.w[j] = f(u - static_cast<float>(t.first + j));
    }
    return out;
}
// a cell (its texels 0 to 1, clear around it) enlarged k times
void Enlarge(const float cell[kCellH][kCellW], int k, const std::vector<Taps>& taps, std::vector<float>& across, std::vector<float>& out) {
    const int w = kCellW * k;
    across.assign(static_cast<std::size_t>(w) * (kCellH + 4), 0.f);   // (two clear rows above and below)
    for (int y = 0; y < kCellH; y++) {
        float* row = &across[static_cast<std::size_t>(y + 2) * w];
        for (int x = 0; x < w; x++) {
            const Taps& t = taps[static_cast<std::size_t>(x % k)];
            for (int j = 0; j < 4; j++) {
                const int sx = x / k + t.first + j;
                if (sx >= 0 && sx < kCellW) row[x] += cell[y][sx] * t.w[j];
            }
        }
    }
    out.assign(static_cast<std::size_t>(w) * kCellH * k, 0.f);
    for (int y = 0; y < kCellH * k; y++) {
        const Taps& t = taps[static_cast<std::size_t>(y % k)];
        float* row = &out[static_cast<std::size_t>(y) * w];
        for (int j = 0; j < 4; j++) {
            const int sy = y / k + t.first + j + 2;
            if (sy < 0 || sy >= kCellH + 4) continue;
            const float* from = &across[static_cast<std::size_t>(sy) * w];
            for (int x = 0; x < w; x++) row[x] += from[x] * t.w[j];
        }
    }
}
}  // namespace
// pica_vk.c, pica_gl.c (through glyphs.cpp albw_glyph_fill): a pack's sheet on its way to the GPU: pack, its pixels, and out,
// the copy that goes there (written only: it may be the GPU's memory), rows bottom first; level0: the game's sheet
extern "C" void albw_font_sheet_fill(const uint8_t* level0, uint32_t gw, uint32_t gh, const uint8_t* pack, uint8_t* out, uint32_t w, uint32_t h) {
    static const bool off = std::getenv("PWR_ALBW_NO_FONTFILL") != nullptr;   // (a test: as before)
    if (off || (gw != 512 && gw != 1024) || gh != 1024 || w % gw || h % gh || w / gw != h / gh) return;
    const int k = static_cast<int>(w / gw), kAcross = static_cast<int>(gw) / (kCellW + 1);
    const auto t0 = std::chrono::steady_clock::now();
    const auto pixel = [&](int x, int y) { return (static_cast<std::size_t>(h - 1 - static_cast<uint32_t>(y)) * w + static_cast<uint32_t>(x)) * 4; };
    struct Cell { int x, y; };
    std::vector<Cell> missing;
    int all = 0;
    for (int n = 0; n < kAcross * kDown; n++) {
        const Cell c{n % kAcross * (kCellW + 1) + 1, n / kAcross * (kCellH + 1) + 1};
        bool ink = false, there = false;
        for (int y = 0; y < kCellH && !ink; y++) for (int x = 0; x < kCellW && !ink; x++) ink = SheetTexel(level0, gw, c.x + x, c.y + y) != 0;
        if (!ink) continue;
        all++;
        const int step = std::max(1, k / 2);
        for (int y = 0; y < kCellH * k && !there; y += step)
            for (int x = 0; x < kCellW * k && !there; x += step) there = pack[pixel(c.x * k + x, c.y * k + y) + 3] != 0;
        if (!there) missing.push_back(c);
    }
    if (missing.empty()) return;
    const std::vector<Taps> soft = TapsOf(k, 1.f, 0.f), sharp = TapsOf(k, 1.f / 3.f, 1.f / 3.f);
    std::atomic<std::size_t> next{0};
    const auto work = [&] {
        constexpr float kHalo = 8.f / 15.f, kPackHalo = kHalo, kEdge = .14f;   // (the pack's outline at the game's level: albw_font_sheet_outline)
        float halo[kCellH][kCellW], body[kCellH][kCellW];
        std::vector<float> tmp, ha, bo;
        std::vector<uint8_t> row(static_cast<std::size_t>(kCellW) * k * 4);
        for (std::size_t i; (i = next.fetch_add(1)) < missing.size();) {
            const Cell c = missing[i];
            for (int y = 0; y < kCellH; y++) for (int x = 0; x < kCellW; x++) {
                const float v = static_cast<float>(SheetTexel(level0, gw, c.x + x, c.y + y)) / 15.f;
                halo[y][x] = std::min(v, kHalo) / kHalo;
                body[y][x] = std::max(v - kHalo, 0.f) / (1.f - kHalo);
            }
            Enlarge(halo, k, soft, tmp, ha);
            Enlarge(body, k, sharp, tmp, bo);
            for (int y = 0; y < kCellH * k; y++) {
                for (int x = 0; x < kCellW * k; x++) {
                    const std::size_t at = static_cast<std::size_t>(y) * kCellW * k + x;
                    const float b = Step01(.5f - kEdge, .5f + kEdge, bo[at]), o = Step01(0.f, 1.f, ha[at]) * kPackHalo;
                    uint8_t* p = &row[static_cast<std::size_t>(x) * 4];
                    p[0] = p[1] = p[2] = 0;   // (its color: as the sheet's own, alpha alone)
                    p[3] = static_cast<uint8_t>(std::lround((o * (1.f - b) + b) * 255.f));
                }
                std::memcpy(out + pixel(c.x * k, c.y * k + y), row.data(), row.size());
            }
        }
    };
    const unsigned threads = std::clamp(std::thread::hardware_concurrency() / 2, 1u, 6u);
    std::vector<std::thread> team;
    for (unsigned i = 1; i < threads; i++) team.emplace_back(work);
    work();
    for (std::thread& t : team) t.join();
    static int told;
    if (told < 4) {
        told++;
        std::fprintf(stderr, "albw: the texture pack's font lacks %zu of the game's %d characters: drawn from the game's own (%.0f ms)\n", missing.size(), all,
                     std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
    }
}

// glyphs.cpp (albw_glyph_patch): the cells drawn into a whole upload of the sheet (RGBA, rows bottom first, the game's
// size or a whole multiple: a pack's), the game's (or the pack's) cells saved first
extern "C" void albw_font_sheet_patch(uint8_t* rgba, uint32_t w, uint32_t h) {
    std::lock_guard<std::mutex> g(lock);
    const Plan p = plan;
    if (!p.ok || !p.sw || w % p.sw || h % p.sh || w / p.sw != h / p.sh) return;
    const int k = static_cast<int>(w / p.sw);
    Saved& s = saved[{w, h}];
    for (int i = 0; i < kCells; i++) {
        s.cell[i] = p.cell[i];
        s.px[i] = p.cell[i].ok ? ReadBlock(rgba, w, h, p.cell[i], k).px : std::vector<uint8_t>{};
        for (int c = 0; c < 2; c++) {
            s.key[i][c] = p.key[i][c];
            s.px[kCells + 2 * i + c] = p.key[i][c].ok ? ReadBlock(rgba, w, h, p.key[i][c], k).px : std::vector<uint8_t>{};
        }
    }
    Block cells[kCells];
    if (!Cells(p, s, k, cells)) return;
    if (dbg > 1)   // (PWR_ALBW_FONTDBG=2: the cells as drawn, fontcell_<i>_<w>x<h>.rgba in the working folder)
        for (int i = 0; i < kCells; i++) if (p.cell[i].ok) {
            char fn[64]; std::snprintf(fn, sizeof fn, "fontcell_%d_%dx%d.rgba", i, cells[i].w, cells[i].h);
            if (FILE* f = std::fopen(fn, "wb")) { std::fwrite(cells[i].px.data(), 1, cells[i].px.size(), f); std::fclose(f); }
        }
    for (int i = 0; i < kCells; i++)
        if (p.cell[i].ok) for (int y = 0; y < cells[i].h; y++)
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
    Block cells[kCells];
    if (!Cells(p, it->second, k, cells)) return 0;
    std::vector<uint8_t> rows;
    for (int i = 0; i < kCells; i++) {
        if (!p.cell[i].ok) continue;
        const Block& c = cells[i];
        rows.resize(c.px.size());
        for (int y = 0; y < c.h; y++) std::memcpy(rows.data() + static_cast<std::size_t>(c.h - 1 - y) * c.w * 4, c.at(0, y), static_cast<std::size_t>(c.w) * 4);
        emit(ctx, p.cell[i].x * k, static_cast<int>(h) - (p.cell[i].y + p.cell[i].h) * k, c.w, c.h, rows.data());
    }
    return 1;
}

extern "C" void albw_font_glyphs_frame(void) {
    if (dbg < 0) { const char* e = std::getenv("PWR_ALBW_FONTDBG"); dbg = e ? std::max(1, std::atoi(e)) : 0; }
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
    if (have_font && std::memcmp(g_mem + font.a, "CFN", 3) && std::memcmp(g_mem + font.a, "FFNT", 4)) { have_font = false; glyph_of.clear(); }   // (gone)
    if (have_font) {
        p.ok = true;
        p.sw = font.sw; p.sh = font.sh;
        for (int i = 0; i < 4; i++) p.cell[i] = CellOf(font, GlyphOfFont(0xE000u + static_cast<uint32_t>(i)));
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
                    p.key[i][0] = CellOf(font, GlyphOfFont(static_cast<uint32_t>(c)));
                    if (p.key[i][0].ok) kind = 0x100 + c;
                }
            }
            p.kind[i] = kind;
        }
        for (int i = 4; i < kCells; i++) {   // L and R: the name of the button each is bound to, or its symbol
            p.cell[i] = CellOf(font, GlyphOfFont(0xE000u + static_cast<uint32_t>(i)));
            char text[3] = {};
            unsigned symbol = 0;
            int kind = 0;
            if (p.cell[i].ok && albw_shoulder_mark(i - 4, text, &symbol)) {
                if (symbol) kind = 0x10 + (symbol == G::Cross ? 0 : symbol == G::Circle ? 1 : symbol == G::Triangle ? 2 : 3);
                else {
                    const int n = static_cast<int>(std::strlen(text));
                    bool all = n > 0 && n <= 2;
                    for (int c = 0; c < n && all; c++) {
                        p.key[i][c] = CellOf(font, GlyphOfFont(static_cast<uint32_t>(static_cast<unsigned char>(text[c]))));
                        all = p.key[i][c].ok;
                    }
                    if (all) kind = 0x300 + n;
                    else for (int c = 0; c < 2; c++) p.key[i][c] = Rect{};
                }
            }
            p.kind[i] = kind;
        }
    }
    bool changed = p.ok != plan.ok || p.sw != plan.sw || std::memcmp(p.kind, plan.kind, sizeof p.kind);
    for (int i = 0; i < kCells && !changed; i++)
        changed = !Same(p.cell[i], plan.cell[i]) || !Same(p.key[i][0], plan.key[i][0]) || !Same(p.key[i][1], plan.key[i][1]);
    if (changed) {
        plan = p;
        version.fetch_add(1);
        if (dbg > 0) std::fprintf(stderr, "fontglyphs: the cells: %x %x %x %x, L %x R %x%s\n", p.kind[0], p.kind[1], p.kind[2], p.kind[3], p.kind[4], p.kind[5], p.ok ? "" : " (no font)");
    }
}

// ---- The file select's delete prompt names the buttons to hold in letters ("Hold the X, L, and R Buttons for three seconds
// to delete.", its message T_Delete_00): written as the game's button characters instead (Ⓧ, and L's and R's boxes,
// U+E002, U+E004, U+E005), which the cells above show as the device names them. Changed in the message file as the game
// opens it (LibMessageStudio's LMS_InitMessage, 0x11EE2C: r0 the unpacked MsgStdBn, before any text of it is read; the
// file select lays its texts out at the title already): each X, L or R standing alone (no letter beside it) in that
// message, in whatever language; the Japanese one writes the three as one run, XLR. The message file's own memory, nothing else.
namespace {
constexpr uint32_t kInitMessage = 0x0011EE2Cu;   // (the North American game's: albw_addr)
void PatchMessage(CPU* c) {
    const uint32_t f = c->r[0];
    if (!InRam(f, 0x20) || std::memcmp(g_mem + f, "MsgStdBn", 8) || rd16(f + 8) != 0xFEFF || g_mem[f + 0xC] != 1) return;   // (UTF-16, little-endian)
    const uint32_t size = rd32(f + 0x12), nsec = rd16(f + 0xE);
    if (!InRam(f, size)) return;
    uint32_t lbl = 0, txt = 0, off = 0x20;
    for (uint32_t i = 0; i < nsec && off + 0x10 <= size; i++) {
        const uint32_t ssz = rd32(f + off + 4);
        if (!std::memcmp(g_mem + f + off, "LBL1", 4)) lbl = f + off + 0x10;
        if (!std::memcmp(g_mem + f + off, "TXT2", 4)) txt = f + off + 0x10;
        off = (off + 0x10 + ssz + 15) & ~15u;
    }
    if (!lbl || !txt) return;
    static const char label[] = "T_Delete_00";
    const uint32_t slots = rd32(lbl);
    if (!slots || slots > 0x1000) return;
    uint32_t hash = 0;
    for (const char* q = label; *q; q++) hash = hash * 0x492u + static_cast<uint32_t>(static_cast<int32_t>(static_cast<signed char>(*q)));
    const uint32_t count = rd32(lbl + 4 + 8 * (hash % slots)), at = rd32(lbl + 8 + 8 * (hash % slots));
    uint32_t e = lbl + at, index = ~0u;
    for (uint32_t i = 0; i < count && e + 1 < f + size; i++) {
        const uint32_t len = g_mem[e];
        if (len == sizeof label - 1 && !std::memcmp(g_mem + e + 1, label, len)) { index = rd32(e + 1 + len); break; }
        e += 1 + len + 4;
    }
    if (index == ~0u || index >= rd32(txt)) return;
    const uint32_t start = txt + rd32(txt + 4 + 4 * index);
    const auto letter = [](uint32_t ch) { return (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || (ch >= 0xC0 && ch <= 0x24F) || (ch >= '0' && ch <= '9'); };
    int changed = 0;
    uint32_t prev = 0;
    for (uint32_t a = start; a + 2 <= f + size; ) {
        const uint32_t ch = rd16(a);
        if (!ch) break;
        if (ch == 0x0E) {   // a tag: group, type, its parameters' size, the parameters
            prev = 0;
            a += 8 + rd16(a + 6);
            continue;
        }
        if (ch == 0x0F) { prev = 0; a += 6; continue; }   // a tag's end
        const uint32_t next = rd16(a + 2);
        if (ch == 'X' && next == 'L' && rd16(a + 4) == 'R' && !letter(prev) && !letter(rd16(a + 6))) {   // (the Japanese game's)
            constexpr uint16_t v[3] = {0xE002, 0xE004, 0xE005};
            std::memcpy(g_mem + a, v, sizeof v);
            changed += 3;
            prev = 0;
            a += sizeof v;
            continue;
        }
        if ((ch == 'X' || ch == 'L' || ch == 'R') && !letter(prev) && !letter(next) && next != 0x0E) {
            const uint16_t v = ch == 'X' ? 0xE002 : ch == 'L' ? 0xE004 : 0xE005;
            std::memcpy(g_mem + a, &v, 2);
            changed++;
        }
        prev = ch;
        a += 2;
    }
    if (changed) std::fprintf(stderr, "albw: the delete prompt's buttons written as the game's button characters (%d)\n", changed);
}
}  // namespace

extern "C" void albw_messages_install(void) {
    const uint32_t at = albw_addr(kInitMessage);
    if (!at || rd32(at) != 0xE92D4070u) {   // (push {r4-r6, lr})
        std::fprintf(stderr, "albw: the game's message set-up is not where expected: the delete prompt names its buttons in letters\n");
        return;
    }
    rt_add_call_hook(at, PatchMessage);
}
