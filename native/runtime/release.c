/* The game's addresses in the running release (release.h). The port names them as the North American game has them;
   the European game's are translated as ranges that moved alike: tools/albw/recomp/release_map.py made the table from
   both games' code (its data, read-only data and bss are where the North American game has them; only code moved). */
#include "release.h"
#include "dump.h"
#include <pthread.h>
#include <stdio.h>

typedef struct { uint32_t lo, hi; int32_t delta; } Range;
static const Range europe[] = {
#include "../../tools/albw/recomp/release_map_europe.inc"
};

uint32_t albw_addr(uint32_t usa) {
    if (g_release != ALBW_EUROPE || !usa) return usa;
    size_t lo = 0, hi = sizeof europe / sizeof europe[0];   /* the last range starting at or below usa */
    while (lo < hi) { const size_t mid = (lo + hi) / 2; if (europe[mid].lo <= usa) lo = mid + 1; else hi = mid; }
    if (lo && usa < europe[lo - 1].hi) return (uint32_t)((int64_t)usa + europe[lo - 1].delta);
    if (usa >= 0x00800000u) return usa;   /* (above the program: the heap, VRAM, the system's: the same in every release) */
    {   /* (once for each address) */
        static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER; static uint32_t told[64]; static int n;
        int seen = 0;
        pthread_mutex_lock(&lock);
        for (int i = 0; i < n; i++) seen |= told[i] == usa;
        if (!seen && n < 64) told[n++] = usa;
        pthread_mutex_unlock(&lock);
        if (!seen) fprintf(stderr, "release: the European game has no counterpart of %08x (code or data it changed)\n", usa);
    }
    return 0;
}

uint32_t albw_word(uint32_t usa, uint32_t word) {
    if (g_release != ALBW_EUROPE || (word & 0x0E000000u) != 0x0A000000u) return word;   /* not B, BL or BLX (immediate) */
    const int blx = (word >> 28) == 0xF;
    const int32_t offset = (int32_t)(word << 8) >> 6 | (blx ? (int32_t)(word >> 23 & 2) : 0);
    const uint32_t at = albw_addr(usa), target = albw_addr(usa + 8 + (uint32_t)offset);
    if (!at || !target) return 0;
    const int32_t moved = (int32_t)(target - at - 8);
    return (word & (blx ? 0xFE000000u : 0xFF000000u)) | (blx ? (uint32_t)(moved & 2) << 23 : 0) | ((uint32_t)moved >> 2 & 0xFFFFFFu);
}

#include "cpu.h"
extern uint32_t g_text_lo, g_text_hi;   /* main.c: the game's code, as loaded */

/* The first ARM function in the game's code whose words match: words[i] at offs[i] bytes from its start, compared under
   mask[i] (NULL: whole words). Found by its code rather than its address: the SDK's functions are the same in every game
   built with it, wherever they landed. 0 when none (or more than one: `what` names it in the log). */
uint32_t albw_find_code(const char *what, const uint32_t *offs, const uint32_t *words, const uint32_t *mask, int n) {
    uint32_t found = 0; int count = 0;
    if (n <= 0 || g_text_hi <= g_text_lo) return 0;
    const uint32_t m0 = mask ? mask[0] : 0xFFFFFFFFu, w0 = words[0] & m0;
    for (uint32_t a = g_text_lo; a + 4 <= g_text_hi; a += 4) {
        if ((rd32(a + offs[0]) & m0) != w0) continue;
        int ok = 1;
        for (int i = 1; ok && i < n; i++) {
            const uint32_t m = mask ? mask[i] : 0xFFFFFFFFu;
            if (a + offs[i] + 4 > g_text_hi || (rd32(a + offs[i]) & m) != (words[i] & m)) ok = 0;
        }
        if (ok && count++ == 0) found = a;
    }
    if (count != 1) fprintf(stderr, "native: %s: %s in the game's code\n", what, count ? "found more than once" : "not found");
    return count == 1 ? found : 0;
}
