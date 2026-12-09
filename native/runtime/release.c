/* The game's addresses in the running release (release.h). Only the North American game (revision 1) is supported:
   its addresses are the ones the port names, so both functions give them back unchanged. */
#include "release.h"

uint32_t albw_addr(uint32_t usa) { return usa; }

uint32_t albw_word(uint32_t usa, uint32_t word) { (void)usa; return word; }
