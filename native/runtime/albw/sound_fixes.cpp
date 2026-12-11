// aLinkBetweenScreens: the sound library's streams kept whole when their channels drift apart.
//
// A stream (the music) plays each channel on its own voice from a ring of wave buffers ("slots", one per channel each).
// Its update (0x41A2DC, the stream player in r0; entered from its vtable through 0x41A2D4, r0 + 0x44) refills a slot once channel 0's buffer there is done, for every
// channel at once: on the 3DS the DSP keeps the channels together. Here they can come a few audio frames apart (the
// game's threads late, as it saved at the weathervane: channel 1 seen seven frames behind), and the slot refilled was
// still playing on the late channel: that buffer, queued again on its voice while still in its list, looped the list
// and the game stopped (about every other save there).
// So the slot waits (channel 0's buffer shown as still playing) until every channel is done with it, one sound frame
// (~5 ms) at most behind. PWR_ALBW_NO_STREAM_HOLD=1: as before.
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <vector>
#include "cpu.h"
#include "release.h"

namespace {

constexpr GameAddr kStreamUpdate{0x41A2DC}, kStreamUpdateEntry{0x41A2D4};   // (the running release's: release.h)
constexpr uint32_t kEntryAdjust = 0x44;
// the stream player: its slots' count at +0x68, the slot it plays at +0x70, its channels' count at +0xFC; channel n's
// slot k's buffer at +0x138 + n * 0x340 + k * 0x18 (status byte +0x11: 1 queued, 2 playing, 3 done; id +0x12)
constexpr uint32_t kSlots = 0x68, kPlaying = 0x70, kChannels = 0xFC, kBuffers = 0x138, kChannel = 0x340, kBuffer = 0x18;

struct Held { uint32_t player, slot; uint16_t id0, id1; };
std::vector<Held> held;   // (guest threads only, one at a time)

uint32_t Buf(uint32_t p, uint32_t ch, uint32_t slot) { return p + kBuffers + ch * kChannel + slot * kBuffer; }
uint8_t Status(uint32_t p, uint32_t ch, uint32_t slot) { return g_mem[Buf(p, ch, slot) + 0x11]; }
uint16_t Id(uint32_t p, uint32_t ch, uint32_t slot) { return static_cast<uint16_t>(rd32(Buf(p, ch, slot) + 0x10) >> 16); }
bool OthersDone(uint32_t p, uint32_t nch, uint32_t slot) {
    for (uint32_t ch = 1; ch < nch; ch++) {
        const uint8_t s = Status(p, ch, slot);
        if (s == 1 || s == 2) return false;
    }
    return true;
}

void StreamUpdate(CPU* c) {
    const uint32_t p = c->r[0] - kEntryAdjust;
    if (p < 0x00100000u || p >= 0x20000000u - 0x2000u) return;
    const uint32_t nch = rd32(p + kChannels), nslot = rd32(p + kSlots);
    if (nch < 2 || nch > 8 || !nslot || nslot > 16) return;   // (one channel: nothing to keep together)
    // the slots held: done on every channel now, back to done (the same buffers still: their ids), and refilled now
    for (size_t i = 0; i < held.size();) {
        Held& h = held[i];
        if (h.player != p) { i++; continue; }
        const bool same = h.slot < nslot && Status(p, 0, h.slot) == 2 && Id(p, 0, h.slot) == h.id0 && Id(p, 1, h.slot) == h.id1;
        if (same && !OthersDone(p, nch, h.slot)) { i++; continue; }
        if (same) g_mem[Buf(p, 0, h.slot) + 0x11] = 3;
        held.erase(held.begin() + static_cast<long>(i));
    }
    // the slots the update would refill, from the one it plays: the first not done on every channel is held
    const uint32_t first = rd32(p + kPlaying);
    if (first >= nslot) return;
    for (uint32_t k = 0; k < nslot; k++) {
        const uint32_t slot = (first + k) % nslot;
        if (Status(p, 0, slot) != 3) break;
        if (OthersDone(p, nch, slot)) continue;
        g_mem[Buf(p, 0, slot) + 0x11] = 2;
        held.push_back({p, slot, Id(p, 0, slot), Id(p, 1, slot)});
        static int told;
        if (told < 5 && ++told)
            std::fprintf(stderr, "albw: a sound stream's channels drifted apart (channel 0 done with buffer %u, another still on it): "
                                 "its slot waits for them all%s\n", Id(p, 0, slot), told == 5 ? " (no more of these)" : "");
        break;
    }
}

}  // namespace

extern "C" void albw_sound_fixes_install(void) {
    if (std::getenv("PWR_ALBW_NO_STREAM_HOLD")) return;
    // (this program's stream update: its first word, and its reading of channel 0's slot status, compared with 3)
    if (!kStreamUpdate || !kStreamUpdateEntry || rd32(kStreamUpdateEntry) != 0xE2400044u || rd32(kStreamUpdate) != 0xE92D43F0u || rd32(kStreamUpdate + 0x54) != 0xE5D01149u || rd32(kStreamUpdate + 0x58) != 0xE3510003u) {
        std::fprintf(stderr, "albw: the sound library's stream update is not where expected: its channels are not kept together\n");
        return;
    }
    rt_add_call_hook(kStreamUpdateEntry, StreamUpdate);
}
