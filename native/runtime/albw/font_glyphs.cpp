// aLinkBetweenScreens: the game's button symbols as the player's pad names them. Super Mario 3D Land writes the 3DS's buttons
// with its own fonts (LocalizedData/<language>/LayoutData/Font.szs): Ⓐ Ⓑ Ⓧ Ⓨ are their characters U+E000 to U+E003.
// With a PlayStation pad those four cells of the loaded fonts' sheets are drawn again (here, as shapes: nothing of the
// game's pixels copied) as Cross, Circle, Triangle and Square in the game's ring: in menus the pad chooses with Cross
// and goes back with Circle (the menus' layout), and in play both A and B jump and both X and Y run, so each symbol
// names a button that does what the text says. Other pads and the keyboard get the game's own glyphs back (an Xbox
// pad's letters are the game's in menus). On the keyboard the ring holds the key bound to the button, its letter or
// digit as the game's own font draws it (Space: a drawn space sign); a key with a longer name leaves the game's glyph.
// An Xbox pad's X and Y are the 3DS's Y and X by place (the top button and the left one): its X and Y cells change places,
// the game's own letters each in the other's cell. A Link Between Worlds' fonts are FFNT (version 4), and its text is
// drawn from copies of their sheets (the GPU's textures): those copies get the same cells.
// ALBW_BUTTON_ICONS=playstation|keyboard|xbox forces one (tests).
//
// The fonts are found in the game's memory by their CFNT headers (a scan on a worker thread every 2 s), read as the
// game relocated them (absolute pointers), and their cells changed on the main thread (albw_font_glyphs_frame), the
// renderer told of the writes (rt_mem_written). PWR_ALBW_FONTDBG=1 logs what is found.
//
// A cell is written only while it holds the game's glyph or ours: the game frees its sheets' copies and uses the memory
// for other things (seen within seconds of play), where our glyph, drawn again each frame as if the game had loaded its
// font there again, overwrote whatever the game kept there. So a cell holding anything else is left alone for good, and
// a copy found by the scan is one only if its cell holds the font's glyph too.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <thread>
#include <vector>
#include "cpu.h"
#ifdef _WIN32
#include <windows.h>
#endif
extern "C" void rt_mem_written(uint32_t start, uint32_t end);
extern "C" int* input_key_binds(void);   // input.c: each control's key (SDL keycode), -1 for none   // runtime.h (the renderer re-reads what was written)
#include "albw/button_glyphs.h"

namespace {

namespace G = ALBW::ButtonGlyphs;

struct Font {
    uint32_t a = 0, sheets = 0, sheet_size = 0, nsheets = 0, cols = 0, rows = 0, sw = 0, sh = 0, cmap = 0;
    int fmt = 0, cw = 0, ch = 0;
};
struct Cell {
    Font f;                             // its font
    uint32_t font = 0;                  // the CFNT header's address
    uint32_t sheet = 0;                 // the sheet image's address
    uint32_t sheet_w = 0, sheet_h = 0;  // its size in pixels
    int fmt = 0;                        // PICA texture format (8 A8, 9 IA4, 11 A4)
    int x0 = 0, y0 = 0, w = 0, h = 0;   // the cell in the sheet (image coordinates, y down)
    int glyph = 0;                      // 0..3: A, B, X, Y
    std::vector<uint8_t> original;      // the cell's pixels as the game had them (each a nibble or a byte)
    std::vector<uint8_t> mine;          // and as drawn here
    std::vector<uint8_t> ref;           // the game's glyph: what the cell must hold (or mine) to be written
    uint32_t src = 0;                   // a copy: its font's own sheet
    bool drawn = false;                 // something of ours is in it
    bool dead = false;                  // it held something else: not the glyph's any more, never written
    int kind = 0;                       // what: 1 the PlayStation symbol, 0x100 + a key's character
};
std::vector<uint8_t> ReadCell(const Cell& c);

std::mutex lock;
extern std::vector<Cell> cells;   // (defined with Draw, below)
std::vector<uint32_t> fonts;      // the fonts found (lock)
std::atomic<bool> scanning{false};
int dbg = -1;

bool Used(uint32_t a);
// in the game's linear memory, and used (every 64 KB of it)
bool InRam(uint32_t a, uint32_t n) {
    if (!(a >= 0x14000000u && a + n <= 0x1C000000u && a + n >= a)) return false;
    for (uint32_t c = a & ~0xFFFFu; c < a + n; c += 0x10000u)
        if (!Used(c)) return false;
    return true;
}

// a pixel's index in a PICA texture: 8x8 tiles in rows, Morton order inside. (The fonts' sheets are kept the other way up
// from other textures, so that their cells' places read from the top: checked against a sheet as the game has it.)
uint32_t PixelIndex(uint32_t w, uint32_t h, uint32_t x, uint32_t y) {
    (void)h;
    const uint32_t tile = (y / 8) * (w / 8) + x / 8;
    const uint32_t tx = x & 7, ty = y & 7;
    const uint32_t m = (tx & 1) | ((ty & 1) << 1) | ((tx & 2) << 1) | ((ty & 2) << 2) | ((tx & 4) << 2) | ((ty & 4) << 3);
    return tile * 64 + m;
}

uint32_t Ptr(const Font& f, uint32_t p) { return p >= f.a ? p : f.a + p; }   // (relocated by the game, or an offset)

// the glyph for a character in a font (its CMAP chain), or -1
int GlyphIndex(const Font& f, uint32_t code) {
    uint32_t cmap = f.cmap;
    for (int guard = 0; cmap && guard < 64; guard++) {
        if (!InRam(cmap, 0x18) || std::memcmp(g_mem + cmap, "CMAP", 4)) break;
        const uint32_t lo = rd16(cmap + 8), hi = rd16(cmap + 10), method = rd16(cmap + 12), pnext = rd32(cmap + 16);
        if (code >= lo && code <= hi) {
            if (method == 0) return static_cast<int>(rd16(cmap + 0x14) + code - lo);
            if (method == 1) { const uint32_t v = rd16(cmap + 0x14 + 2 * (code - lo)); return v == 0xFFFF ? -1 : static_cast<int>(v); }
            if (method == 2) {
                const uint32_t n = rd16(cmap + 0x14);
                for (uint32_t k = 0; k < n && k < 0x4000; k++)
                    if (rd16(cmap + 0x16 + 4 * k) == code) return static_cast<int>(rd16(cmap + 0x18 + 4 * k));
            }
        } else if (method == 2) {   // (a scan list covers any codes)
            const uint32_t n = rd16(cmap + 0x14);
            for (uint32_t k = 0; k < n && k < 0x4000; k++)
                if (rd16(cmap + 0x16 + 4 * k) == code) return static_cast<int>(rd16(cmap + 0x18 + 4 * k));
        }
        cmap = pnext ? Ptr(f, pnext) - 8 : 0;
    }
    return -1;
}

// a glyph's cell (geometry only); false when outside the font
bool CellOf(const Font& f, int glyph, Cell& c) {
    const uint32_t per = f.cols * f.rows;
    if (glyph < 0 || !per) return false;
    const uint32_t g = static_cast<uint32_t>(glyph), sheet = g / per, cell = g % per;
    if (sheet >= f.nsheets) return false;
    c.f = f;
    c.font = f.a;
    c.sheet = f.sheets + sheet * f.sheet_size;
    c.sheet_w = f.sw;
    c.sheet_h = f.sh;
    c.fmt = f.fmt;
    c.x0 = static_cast<int>((cell % f.cols) * static_cast<uint32_t>(f.cw + 1) + 1);
    c.y0 = static_cast<int>((cell / f.cols) * static_cast<uint32_t>(f.ch + 1) + 1);
    c.w = f.cw;
    c.h = f.ch;
    return c.x0 + c.w <= static_cast<int>(f.sw) && c.y0 + c.h <= static_cast<int>(f.sh);
}

// Read a font at `a` (its CFNT header): its button cells, or none when it is not a font as expected
void ReadFont(uint32_t a, std::vector<Cell>& out) {
    if (!InRam(a, 0x40) || rd16(a + 4) != 0xFEFF) return;
    const uint32_t finf = a + rd16(a + 6);
    if (!InRam(finf, 0x20) || std::memcmp(g_mem + finf, "FINF", 4)) return;
    Font f;
    f.a = a;
    // (A Link Between Worlds' fonts are FFNT, version 4: their FINF's pointers 4 bytes on, the sheets' count a byte at
    // TGLP +0xA; their CMAP as CFNT's)
    const bool ffnt = !std::memcmp(g_mem + a, "FFNT", 4);
    const uint32_t ptglp = rd32(finf + (ffnt ? 0x14 : 0x10)), pcmap = rd32(finf + (ffnt ? 0x1C : 0x18));
    const uint32_t tglp = Ptr(f, ptglp) - 8;
    f.cmap = pcmap ? Ptr(f, pcmap) - 8 : 0;
    if (!InRam(tglp, 0x20) || std::memcmp(g_mem + tglp, "TGLP", 4)) return;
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
    if (f.fmt != 8 && f.fmt != 9 && f.fmt != 11) return;
    if (!f.cols || !f.rows || !f.sw || !f.sh || f.sw % 8 || f.sh % 8 || !InRam(f.sheets, f.sheet_size * f.nsheets)) return;
    for (int b = 0; b < 4; b++) {
        Cell c;
        if (!CellOf(f, GlyphIndex(f, 0xE000u + static_cast<uint32_t>(b)), c)) continue;
        c.glyph = b;
        if (dbg > 0) std::fprintf(stderr, "fontglyphs:   U+%04X: sheet %08x cell at %d,%d\n", 0xE000 + b, c.sheet, c.x0, c.y0);
        out.push_back(std::move(c));
    }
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

void Scan() {
    std::vector<uint32_t> found;
    for (uint32_t chunk = 0x14000000u; chunk < 0x1C000000u; chunk += 0x10000u) {   // (the 128 MB linear heap: A Link Between Worlds keeps its fonts above the first 64)
        if (!Used(chunk)) continue;
        const uint32_t end = chunk + 0x10000u - 4;
        for (uint32_t a = chunk; a < end; a += 4) {
            const uint8_t* p = g_mem + a;
            if (((p[0] == 'C' && p[1] == 'F' && p[2] == 'N' && (p[3] == 'T' || p[3] == 'U')) || (p[0] == 'F' && p[1] == 'F' && p[2] == 'N' && p[3] == 'T')) && Used(a + 0x40 < 0x1C000000u ? a : chunk))
                found.push_back(a);
        }
    }
    std::vector<Cell> got;
    for (uint32_t a : found) ReadFont(a, got);
    // A Link Between Worlds draws its text from copies of its fonts' sheets (the GPU's textures), not from the fonts: each
    // copy of a sheet holding a button cell (found by the sheet's first 2 KB, in the heap's used memory) gets the cell too
    {
        std::vector<Cell> copies;
        std::vector<uint32_t> sheets;
        for (const auto& c : got) if (std::find(sheets.begin(), sheets.end(), c.sheet) == sheets.end()) sheets.push_back(c.sheet);
        for (const uint32_t sheet : sheets) {
            constexpr uint32_t probe = 2048;
            if (!InRam(sheet, probe)) continue;
            const uint8_t* want = g_mem + sheet;
            for (uint32_t chunk = 0x14000000u; chunk < 0x1C000000u; chunk += 0x10000u) {
                if (!Used(chunk)) continue;
                for (uint32_t a = chunk; a < chunk + 0x10000u; a += 0x80u) {   // (sheets are 128-byte aligned at least)
                    if (a == sheet || std::memcmp(g_mem + a, want, 64) || !InRam(a, probe) || std::memcmp(g_mem + a, want, probe)) continue;
                    for (const auto& c : got) if (c.sheet == sheet) { Cell k = c; k.sheet = a; k.src = sheet; copies.push_back(std::move(k)); }
                    if (dbg > 0) std::fprintf(stderr, "fontglyphs: a copy of sheet %08x at %08x\n", sheet, a);
                }
            }
        }
        for (auto& k : copies) got.push_back(std::move(k));
    }
    std::lock_guard<std::mutex> g(lock);
    // keep the cells already handled (what they held and hold) when they are found again; a font's own sheet seen first
    // holds the game's glyph; a copy found first is one only if its cell holds its font's (the game's glyph, or ours)
    std::vector<Cell> keep;
    for (auto& c : got) {
        const Cell* old = nullptr;
        for (const auto& o : cells)
            if (!o.dead && o.font == c.font && o.sheet == c.sheet && o.x0 == c.x0 && o.y0 == c.y0) old = &o;
        if (old) { c.ref = old->ref; c.original = old->original; c.mine = old->mine; c.drawn = old->drawn; c.kind = old->kind; }
        else if (!c.src) c.ref = ReadCell(c);
        else {
            const Cell* o = nullptr;
            for (const auto& k : keep) if (!k.src && k.font == c.font && k.sheet == c.src && k.glyph == c.glyph) o = &k;
            if (!o) continue;
            const std::vector<uint8_t> now = ReadCell(c);
            c.ref = o->ref;
            if (now == o->ref) {}
            else if (o->drawn && now == o->mine) { c.original = o->ref; c.mine = o->mine; c.drawn = true; c.kind = o->kind; }
            else continue;
        }
        keep.push_back(std::move(c));
    }
    cells = std::move(keep);
    fonts = found;
}

// alpha 0..1 of a symbol at (u, v) in a unit box (0..1, y down): the game's ring, the pad's symbol inside
float Coverage(int glyph, float u, float v) {
    const float x = u - .5f, y = v - .5f, r = std::sqrt(x * x + y * y);
    const float ring = std::clamp((.47f - r) / .03f + .5f, 0.f, 1.f) * std::clamp((r - .39f) / .03f + .5f, 0.f, 1.f);
    float in = 0.f;
    const float t = .055f;   // the symbol's line half width
    switch (glyph) {
    case 0: {   // Cross
        const float d1 = std::fabs(x - y) * .7071f, d2 = std::fabs(x + y) * .7071f;
        if (std::fabs(x) < .2f && std::fabs(y) < .2f) in = std::clamp((t - std::min(d1, d2)) / .03f + .5f, 0.f, 1.f);
        break;
    }
    case 1:   // Circle
        in = std::clamp((t - std::fabs(r - .18f)) / .03f + .5f, 0.f, 1.f);
        break;
    case 2: {   // Triangle (apex up)
        const float ax = 0.f, ay = -.2f, bx = -.19f, by = .14f, cx = .19f, cy = .14f;
        auto seg = [&](float px, float py, float qx, float qy) {
            const float vx = qx - px, vy = qy - py, wx = x - px, wy = y - py;
            const float k = std::clamp((wx * vx + wy * vy) / (vx * vx + vy * vy), 0.f, 1.f);
            const float dx = wx - vx * k, dy = wy - vy * k;
            return std::sqrt(dx * dx + dy * dy);
        };
        const float d = std::min({seg(ax, ay, bx, by), seg(bx, by, cx, cy), seg(cx, cy, ax, ay)});
        in = std::clamp((t - d) / .03f + .5f, 0.f, 1.f);
        break;
    }
    case 3: {   // Square
        const float d = std::fabs(std::max(std::fabs(x), std::fabs(y)) - .16f);
        in = std::clamp((t - d) / .03f + .5f, 0.f, 1.f);
        break;
    }
    }
    return std::max(ring, in);
}

uint32_t SheetBytes(const Cell& c) { return c.fmt == 11 ? c.sheet_w * c.sheet_h / 2 : c.sheet_w * c.sheet_h; }
uint8_t GetPix(const Cell& c, int x, int y) {
    const uint32_t i = PixelIndex(c.sheet_w, c.sheet_h, static_cast<uint32_t>(c.x0 + x), static_cast<uint32_t>(c.y0 + y));
    if (c.fmt == 11) return static_cast<uint8_t>((g_mem[c.sheet + i / 2] >> ((i & 1) ? 4 : 0)) & 15);
    return g_mem[c.sheet + i];
}
void SetPix(const Cell& c, int x, int y, uint8_t v) {
    const uint32_t i = PixelIndex(c.sheet_w, c.sheet_h, static_cast<uint32_t>(c.x0 + x), static_cast<uint32_t>(c.y0 + y));
    if (c.fmt == 11) {
        uint8_t& b = g_mem[c.sheet + i / 2];
        b = (i & 1) ? static_cast<uint8_t>((b & 0x0F) | (v << 4)) : static_cast<uint8_t>((b & 0xF0) | (v & 15));
    } else {
        g_mem[c.sheet + i] = v;
    }
}
int Alpha(const Cell& c, uint8_t v) { return c.fmt == 11 ? v : c.fmt == 9 ? (v & 15) : v >> 4; }
std::vector<uint8_t> ReadCell(const Cell& c) {
    std::vector<uint8_t> v(static_cast<size_t>(c.w * c.h));
    for (int y = 0; y < c.h; y++) for (int x = 0; x < c.w; x++) v[static_cast<size_t>(y * c.w + x)] = GetPix(c, x, y);
    return v;
}
void WriteCell(const Cell& c, const std::vector<uint8_t>& v) {
    for (int y = 0; y < c.h; y++) for (int x = 0; x < c.w; x++) SetPix(c, x, y, v[static_cast<size_t>(y * c.w + x)]);
    rt_mem_written(c.sheet, c.sheet + SheetBytes(c));
}

// the key's character as the font draws it: its alpha (0..1) over its own bounds, w x h; false when the font lacks it
bool KeyGlyph(const Cell& c, uint32_t code, std::vector<float>& alpha, int& w, int& h) {
    Cell k;
    if (!CellOf(c.f, GlyphIndex(c.f, code), k)) return false;
    int x0 = k.w, y0 = k.h, x1 = -1, y1 = -1;
    for (int y = 0; y < k.h; y++)
        for (int x = 0; x < k.w; x++)
            if (Alpha(k, GetPix(k, x, y)) > 2) { x0 = std::min(x0, x); y0 = std::min(y0, y); x1 = std::max(x1, x); y1 = std::max(y1, y); }
    if (x1 < 0) return false;
    w = x1 - x0 + 1;
    h = y1 - y0 + 1;
    alpha.assign(static_cast<size_t>(w * h), 0.f);
    const float full = k.fmt == 8 ? 15.f : 15.f;
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) alpha[static_cast<size_t>(y * w + x)] = static_cast<float>(Alpha(k, GetPix(k, x0 + x, y0 + y))) / full;
    return true;
}

std::vector<Cell> cells;   // the button cells found (lock)
void Draw(Cell& c, int kind) {
    if (!c.drawn) c.original = ReadCell(c);
    if (kind >= 0x200) {   // another of the font's button glyphs as the game draws it (an Xbox pad's X and Y: swapped)
        const Cell* other = nullptr;
        for (const auto& k : cells)
            if (!k.dead && k.font == c.font && k.sheet == c.sheet && k.glyph == kind - 0x200 && k.w == c.w && k.h == c.h) other = &k;
        if (!other) return;
        c.mine = other->drawn ? other->original : ReadCell(*other);
        WriteCell(c, c.mine);
        c.drawn = true;
        c.kind = kind;
        return;
    }
    // the game's glyph's bounds (its ring): ours over the same place, at the same size
    int bx0 = c.w, by0 = c.h, bx1 = -1, by1 = -1;
    for (int y = 0; y < c.h; y++)
        for (int x = 0; x < c.w; x++)
            if (Alpha(c, c.original[static_cast<size_t>(y * c.w + x)]) > 3) {
                bx0 = std::min(bx0, x); by0 = std::min(by0, y); bx1 = std::max(bx1, x); by1 = std::max(by1, y);
            }
    if (bx1 < 0) { bx0 = 0; by0 = 0; bx1 = c.w - 1; by1 = c.h - 1; }
    const float side = static_cast<float>(std::max(bx1 - bx0 + 1, by1 - by0 + 1));
    const float cx = (static_cast<float>(bx0) + static_cast<float>(bx1) + 1.f) * .5f, cy = (static_cast<float>(by0) + static_cast<float>(by1) + 1.f) * .5f;
    // a key: its character from the font, fitted into the ring's middle (Space: drawn)
    std::vector<float> key;
    int kw = 0, kh = 0;
    const uint32_t code = kind >= 0x100 ? static_cast<uint32_t>(kind - 0x100) : 0;
    const bool letter = code && code != ' ' && KeyGlyph(c, code, key, kw, kh);
    const float fit = letter ? .5f / static_cast<float>(std::max(kw, kh)) : 0.f;   // (unit box per key pixel)
    c.mine.assign(static_cast<size_t>(c.w * c.h), 0);
    for (int y = 0; y < c.h; y++)
        for (int x = 0; x < c.w; x++) {
            float a = 0.f;   // 4x4 samples a pixel
            for (int s = 0; s < 16; s++) {
                const float px = static_cast<float>(x) + (static_cast<float>(s & 3) + .5f) / 4.f, py = static_cast<float>(y) + (static_cast<float>(s >> 2) + .5f) / 4.f;
                const float u = (px - cx) / side + .5f, v = (py - cy) / side + .5f;
                if (kind == 1) { a += Coverage(c.glyph, u, v); continue; }
                const float ux = u - .5f, vy = v - .5f, r = std::sqrt(ux * ux + vy * vy);
                float cov = std::clamp((.47f - r) / .03f + .5f, 0.f, 1.f) * std::clamp((r - .39f) / .03f + .5f, 0.f, 1.f);
                if (letter) {   // the key's glyph, centered, its larger side half the ring's
                    const float gx = ux / fit + static_cast<float>(kw) * .5f, gy = vy / fit + static_cast<float>(kh) * .5f;
                    const int ix = static_cast<int>(std::floor(gx)), iy = static_cast<int>(std::floor(gy));
                    if (ix >= 0 && iy >= 0 && ix < kw && iy < kh) cov = std::max(cov, key[static_cast<size_t>(iy * kw + ix)]);
                } else if (code == ' ') {   // a space sign: a low bracket
                    const float t = .05f, bx = std::fabs(ux), base = .1f;
                    const float bottom = (bx < .22f && std::fabs(vy - base) < t) ? 1.f : 0.f;
                    const float sides = (std::fabs(bx - .22f) < t && vy > -.02f && vy < base + t) ? 1.f : 0.f;
                    cov = std::max({cov, bottom, sides});
                }
                a += cov;
            }
            a /= 16.f;
            uint8_t val;
            if (c.fmt == 11) val = static_cast<uint8_t>(std::lround(a * 15.f));
            else if (c.fmt == 9) val = static_cast<uint8_t>(0xF0 | std::lround(a * 15.f));   // white, the alpha
            else val = static_cast<uint8_t>(std::lround(a * 255.f));
            c.mine[static_cast<size_t>(y * c.w + x)] = val;
        }
    WriteCell(c, c.mine);
    c.drawn = true;
    c.kind = kind;
}

void Restore(Cell& c) {
    if (!c.drawn || c.original.empty()) return;
    WriteCell(c, c.original);
    c.drawn = false;
    c.kind = 0;
}

double Seconds() {
    using namespace std::chrono;
    return duration<double>(steady_clock::now().time_since_epoch()).count();
}

}  // namespace

extern "C" void albw_font_glyphs_frame(void) {
    if (dbg < 0) dbg = std::getenv("PWR_ALBW_FONTDBG") != nullptr;
    static double last_scan;
    const double now = Seconds();
    static const bool no_scan = std::getenv("PWR_ALBW_NO_FONTSCAN") != nullptr;   // (a test: memory watches see no scan)
    if (!no_scan && now - last_scan >= 2.0 && !scanning.exchange(true)) {
        last_scan = now;
        std::thread([] { Scan(); scanning = false; }).detach();
    }
    static int forced = -1;   // ALBW_BUTTON_ICONS: 1 playstation, 2 keyboard
    if (forced < 0) {
        const char* e = std::getenv("ALBW_BUTTON_ICONS");
        forced = e && !std::strcmp(e, "playstation") ? 1 : e && !std::strcmp(e, "keyboard") ? 2 : e && !std::strcmp(e, "xbox") ? 3 : 0;
    }
    const unsigned device = G::device.load(std::memory_order_relaxed);
    const bool ps = forced == 1 || (!forced && device == G::PlayStation);
    const bool xbox = forced == 3 || (!forced && device == G::Xbox);   // (its X and Y are the 3DS's Y and X by place)
    const bool keyboard = forced == 2 || (!forced && device == G::Keyboard);
    const int* keys = input_key_binds();
    std::lock_guard<std::mutex> g(lock);
    for (auto& c : cells) {
        if (c.dead) continue;
        if (std::memcmp(g_mem + c.font, "CFN", 3) && std::memcmp(g_mem + c.font, "FFNT", 4)) continue;   // (gone)
        {
            const std::vector<uint8_t> now = ReadCell(c);
            if (c.drawn && now == c.mine) {}
            else if (now == c.ref) { c.drawn = false; c.kind = 0; }   // the game's glyph (not drawn yet, or the game's copy again)
            else {   // something else: the game freed the sheet and uses the memory for another thing
                c.dead = true;
                static int told;
                if (told < 4 && ++told)
                    std::fprintf(stderr, "fontglyphs: the game uses a button cell's memory (%08x) for something else now: left alone%s\n",
                                 c.sheet, told == 4 ? " (no more of these)" : "");
                continue;
            }
        }
        int want = 0;
        if (ps) want = 1;
        else if (xbox && (c.glyph == 2 || c.glyph == 3)) want = 0x200 + (c.glyph == 2 ? 3 : 2);
        else if (keyboard && keys) {   // A, B, X, Y are the controls 0..3 (input.c)
            const int k = keys[c.glyph];
            if (k == ' ' || (k >= '0' && k <= '9')) want = 0x100 + k;
            else if (k >= 'a' && k <= 'z') want = 0x100 + (k - 'a' + 'A');
        }
        if (want == c.kind && (want != 0) == c.drawn) continue;
        if (c.drawn) Restore(c);
        if (want) {
            Draw(c, want);
            if (dbg > 0) std::fprintf(stderr, "fontglyphs: U+%04X drawn as %s%c\n", 0xE000 + c.glyph,
                                      want == 1 ? "the PlayStation symbol" : want >= 0x200 ? "the game's glyph of U+E00" : "the key ",
                                      want == 1 ? ' ' : want >= 0x200 ? static_cast<char>('0' + want - 0x200) : static_cast<char>(want - 0x100));
        }
    }
}
