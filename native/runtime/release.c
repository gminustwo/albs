/* The game's addresses in the running release (release.h). Only the North American game (revision 1) is supported:
   its addresses are the ones the port names, so both functions give them back unchanged. */
#include "release.h"

uint32_t albw_addr(uint32_t usa) { return usa; }

uint32_t albw_word(uint32_t usa, uint32_t word) { (void)usa; return word; }

#include <stdio.h>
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
