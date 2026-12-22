// Online co-op's shared progress (2026-12-17): the players of a room who play their co-op save (launcher.cpp, main.c: a save
// of its own, apart from the normal one) have the same story, opened chests and doors, items, keys and hearts.
//
// Each copy compares what its game remembers, each of the game's frames, with how it was the frame before: what changed, this
// player did. Nothing is asked of the game's code for that, so it makes no difference how it came to be. What is shared:
//   - flags: the story's (EventMgr, 1024 bits), each course's saved ones (chests, doors, switches: 256 bits for each of 32),
//     and, for players in the same course and room, the ones it keeps until they leave (pressed switches, opened shutters).
//     Each has a count of its changes in this session: the higher count wins; with none on either side (what the saves
//     brought), set wins. Every copy sends all it knows again and again, so a lost message or a late player needs nothing more;
//   - items: each place of the inventory has its level and a count of changes too. A rented item that goes back to the shop
//     (its level from 1 to 0) leaves only that player's game;
//   - counts (pieces of heart, Maiamais, keys, rupees out of chests): the host keeps the total. The others send what they found
//     or used as numbered changes, tagged with the saved flag set just before (the chest's, the door's): a change tagged with a
//     flag the host has counted already is counted once only.
//
// PWR_COOP_DO=<s>:<command>|... (tests, from the state's load with PWR_TEST_FROM_LOAD): give <item>, flag <kind> <index> <0|1>,
// slot <place> <level>, key <change>, chest <flag> <item>, door <flag>, fall, dump; numbers in hex.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <deque>
#include <filesystem>
#include <set>
#include <string>
#include <tuple>
#include <vector>
#include "coop.h"
#include "coop_net.h"
#include "coop_objects.h"
#include "coop_share.h"
#include "cpu.h"
#include "ini.h"
#include "release.h"

extern "C" {
uint32_t k_region_state(uint32_t addr);
unsigned albw_state_loads(void);   // state.c
double albw_test_clock(double);    // (input.c: the test switches' clock)
}

namespace Share {
namespace {

// ---- the game (North American addresses; release.h finds the European and Japanese ones) ----
//   0x4CDF40  the story's flags: (event manager, flag, value). The flag is first made a bit (0x120B44, by the table at 0x69BC52,
//             two bytes a flag), kept at the event manager's +0x48; 0x584B94 reads one
//   0x4AD9E8  every other flag: (course manager, index, kind, value), kind 4 the story's, 3 a course's saved ones, 2 those of
//             the course in play kept until it is left, 1 the room's; the course manager keeps a block for each course (+0x44,
//             0x16C bytes: its saved flags at +0x11C) and the one in play at +0x40 (its flags at +0x13C, its room's at
//             +0x10, flags at +0x1C)
//   0x344834  gives Link an item: (item, Link); its rupees go to the wallet through 0x255AC4 (inventory, amount), which nothing
//             else calls. A chest or a find in Link's hands calls it from 0x28EDF0 (the item at its +0x74)
//   0x51B874  shows an item's new level on the HUD: (HUD, place); its routine (0x478EB0) has a case for places 0, 2 to 0x16
//             and 0x27
//   0x2D3B28  makes the stamina gauge longer (gauge, 1)
//   0x4C3A70  loads the game's save; 0x1DD48C heals Link (Link, quarter hearts, 1): tests
//   Link (+0x40C his inventory: +0x24 small keys and +0x25 the big key of the course he is in, +0x28 the levels of 45 places
//   four bytes each, +0xF0 the wallet, +0xFC Maiamais found and +0xFD in hand, +0x10C and +0x14C the keys of each course
//   when he is elsewhere); +0x598 his health, +0x599 its most, +0x59A pieces of heart; +0x5F8 the stamina gauge
constexpr GameAddr kEventMgr{0x0070B728u}, kCourseMgr{0x0070C8E0u}, kHud{0x007142C8u}, kEventBits{0x0069BC52u};
constexpr GameAddr kSetFlag{0x004AD9E8u}, kGive{0x00344834u}, kAddRupees{0x00255AC4u}, kHudItem{0x0051B874u}, kStaminaUp{0x002D3B28u}, kLoad{0x004C3A70u}, kHeal{0x001DD48Cu};
constexpr GameAddr kFromPickup{0x0028EDF4u};   // (the return from the pickup's call)
constexpr int kScenes = 8;   // the course of the story's scenes (Demo1...)
constexpr uint32_t kCourses = 32, kCourseSize = 0x16C, kCourseAt = 0x44, kRoomFlags = 0x1C, kLiveFlags = 0x13C, kSavedFlags = 0x11C;
constexpr uint32_t PInv = 0x40C, PNow = 0x598, PMost = 0x599, PPieces = 0x59A, PStamina = 0x5F8;
constexpr uint32_t ISmall = 0x24, IBoss = 0x25, ISlots = 0x28, IRupees = 0xF0, IFound = 0xFC, IHand = 0xFD, ISmalls = 0x10C, IBosses = 0x14C;

// the flags, one number each: the story's, the course's and the room's kept until left, the courses' saved ones
constexpr uint32_t kEvents = 0, kLive = 1024, kRoom = kLive + 256, kSaved = kRoom + 32, kFlags = kSaved + kCourses * 256, kWords = kFlags / 32;
// Story flags that belong to one player's game, as the game's code shows (2026-12-18), never shared:
//   894, 964  set and cleared again by the game's own code (0x31D884/0x31D15C, 0x3A8B04/0x3A8630)
//   901       set when this player's Link comes within 5 of a spot (0x4C66D8)
//   109, 899, 900  set by the states of one object (its method table at 0x6A5390: 0x4797BC, 0x478930, 0x4789B0), which reads
//             899 back itself (0x4237DC, 0x423D44): its own bookkeeping, in whichever game runs it
constexpr uint32_t kOwnStory[] = {109, 894, 899, 900, 901, 964};
constexpr int kPlaces = 45;
constexpr int kHearts = 0, kFound = 1, kSpent = 2, kGift = 3, kSmall = 4, kBoss = kSmall + kCourses, kCounts = kBoss + kCourses;

bool Heap(uint32_t p) { return p >= 0x08000000u && p < 0x1F000000u && !(p & 3) && k_region_state(p) != 0; }
bool Trace() { static const bool on = std::getenv("PWR_COOP_LOG") != nullptr; return on; }
double Now() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

// ---- what is shared ----
uint32_t seen[kWords], want[kWords];       // each flag in this game, and as it should be
uint16_t ver[kFlags];                      // its changes in this session
std::deque<uint16_t> recent;               // the flags changed in this session, the newest first
uint8_t lvl[kPlaces], lvl_want[kPlaces], lvl_ver[kPlaces];
bool lvl_take[kPlaces];                    // came from another player and is not in this game yet
int lvl_from[kPlaces];
int count[kCounts], total[kCounts];        // in this game; the host's totals
int total_from[kCounts];
bool own_count[kCounts];                  // this player changed it last: what the host makes of that is no news
int own_rupees = 0;                       // what the last rupees out of a chest added to the wallet (it holds 9999)
struct Op { uint16_t id; uint8_t which; int16_t change; uint32_t source; };
std::deque<Op> ops;                        // this player's changes the host has not counted yet
uint16_t op_id = 0, load_id = 1;
bool totals = false, based = false, reload = true;
uint16_t host_seen[CoopNet::kPlayers], host_load[CoopNet::kPlayers];    // (the host's: each player's last change counted, and the load it knows)
std::set<std::tuple<int, uint32_t>> counted;                            // (the host's: what came with which flag)
int base_course = -1; uint32_t base_stage = ~0u;
double sent[3];                            // when each kind of message last went
bool changed[3];
int self = -1, caught_up = 0;
bool host = false, applying = false, pretend = false;
double caught_at = 0;
struct Last { uint32_t source = 0, frame = 0; } last_flag;   // the flag the game set last (again, too)
uint32_t frame_now = 0;
std::atomic<int> others[CoopNet::kPlayers];                  // (the menu's: 0 unknown, 1 shares, 2 another seed)
std::atomic<bool> running{false};

const std::string& Name(int p) { static std::string n; n = CoopNet::GetStatus().players[p].name; return n; }

const char* World() { const char* w = std::getenv("ALBW_COOP_SAVE"); return w ? w : ""; }
uint32_t WorldId() {   // (the co-op save's randomizer seed, if any: other items in the chests)
    static const uint32_t id = [] { uint32_t h = 2166136261u; for (const char* c = World(); *c; c++) h = (h ^ static_cast<uint8_t>(*c)) * 16777619u; return h; }();
    return id;
}

bool Get(const uint32_t* w, uint32_t i) { return w[i >> 5] >> (i & 31) & 1; }
void Put(uint32_t* w, uint32_t i, bool v) { if (v) w[i >> 5] |= 1u << (i & 31); else w[i >> 5] &= ~(1u << (i & 31)); }
uint32_t Own(uint32_t word) {   // the bits of a word of flags that are each player's own
    uint32_t m = word == 0 ? 1u : 0;   // (bit 0 is no flag's)
    for (const uint32_t f : kOwnStory) { const uint32_t b = rd16(kEventBits + f * 2); if (b && b < kLive && b >> 5 == word) m |= 1u << (b & 31); }
    return m;
}
bool RoomWord(uint32_t w) { return w >= kLive / 32 && w < kSaved / 32; }

// where a word of flags is in the game's memory (0: not there now)
uint32_t WordAt(uint32_t w) {
    if (w < kLive / 32) { const uint32_t e = rd32(kEventMgr); return Heap(e) ? e + 0x48 + w * 4 : 0; }
    const uint32_t m = rd32(kCourseMgr);
    if (!Heap(m)) return 0;
    if (w >= kSaved / 32) return m + kCourseAt + (w - kSaved / 32) / 8 * kCourseSize + kSavedFlags + (w - kSaved / 32) % 8 * 4;
    const uint32_t c = rd32(m + 0x40);
    if (!Heap(c)) return 0;
    if (w < kRoom / 32) return c + kLiveFlags + (w - kLive / 32) * 4;
    const uint32_t s = rd32(c + 0x10);
    return Heap(s) ? s + kRoomFlags : 0;
}
uint32_t ReadWord(uint32_t w, uint32_t otherwise) { const uint32_t a = WordAt(w); return a ? rd32(a) & ~Own(w) : otherwise; }

int ReadCount(uint32_t player, int course, int c) {
    const uint32_t inv = player + PInv;
    if (c == kHearts) return g_mem[player + PMost] + g_mem[player + PPieces];
    if (c == kFound) return g_mem[inv + IFound];
    if (c == kSpent) return std::max(0, g_mem[inv + IFound] - g_mem[inv + IHand]);
    if (c == kGift) return count[kGift];
    const bool boss = c >= kBoss;
    const int at = c - (boss ? kBoss : kSmall);
    return at == course ? g_mem[inv + (boss ? IBoss : ISmall)] : g_mem[inv + (boss ? IBosses : ISmalls) + at];
}
int Clamp(int c, int v) { return std::clamp(v, c == kHearts ? 12 : 0, c == kHearts ? 80 : c <= kSpent ? 100 : c == kGift ? 1000000 : c < kBoss ? 8 : 1); }
void WriteCount(uint32_t player, int course, int c, int v) {
    const uint32_t inv = player + PInv;
    v = Clamp(c, v);
    if (c == kHearts) {
        const int most = v & ~3, was = g_mem[player + PMost];
        g_mem[player + PMost] = static_cast<uint8_t>(most);
        g_mem[player + PPieces] = static_cast<uint8_t>(v & 3);
        if (g_mem[player + PNow]) g_mem[player + PNow] = static_cast<uint8_t>(most > was ? most : std::min<int>(g_mem[player + PNow], most));   // (with a new container: full, as in the game)
    } else if (c == kFound) {
        const int spent = std::max(0, g_mem[inv + IFound] - g_mem[inv + IHand]);
        g_mem[inv + IFound] = static_cast<uint8_t>(v);
        g_mem[inv + IHand] = static_cast<uint8_t>(std::max(0, v - spent));
    } else if (c == kSpent) {
        g_mem[inv + IHand] = static_cast<uint8_t>(std::max(0, g_mem[inv + IFound] - v));
    } else if (c == kGift) {
        int d = v - count[kGift];
        if (d < 0) d = -std::min(-d, own_rupees), own_rupees = 0;   // (a chest another player had opened first)
        wr16(inv + IRupees, static_cast<uint16_t>(std::clamp<int>(rd16(inv + IRupees) + d, 0, 9999)));
    } else {
        const bool boss = c >= kBoss;
        const int at = c - (boss ? kBoss : kSmall);
        g_mem[at == course ? inv + (boss ? IBoss : ISmall) : inv + (boss ? IBosses : ISmalls) + at] = static_cast<uint8_t>(v);
    }
}

// ---- names, for the notices ----
bool Rental(int place) { return place >= 2 && place <= 11 && place != 5; }   // (Ravio's shop: Bombs to the Hookshot, not the Bow of Light)
bool HudShows(int place) { return place == 0 || (place >= 2 && place <= 0x16) || place == 0x27; }   // (0x478EB0's cases)
std::string ItemName(int place, int level) {
    static constexpr const char* items[kPlaces] = {nullptr, nullptr, "Bombs", "Boomerang", "Bow", "Bow of Light", "Hammer", "Sand Rod", "Fire Rod", "Ice Rod",
        "Tornado Rod", "Hookshot", "Lamp", "Net", "Hint Glasses", "Bell", nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, "Bracelet",
        "Pendant of Wisdom", "Pendant of Power", "Pendant of Courage", "Charm", "Flippers", "Smooth Gem", nullptr, nullptr, "Pegasus Boots", "Bee Badge",
        nullptr, nullptr, "Captain's Sword", nullptr, "Stamina Scroll", "Pouch", nullptr, nullptr, nullptr, nullptr, nullptr};
    if (place == 0) return level >= 5 ? "the Master Sword Lv3" : level == 4 ? "the Master Sword Lv2" : level == 3 ? "the Master Sword" : "a sword";
    if (place == 1) return level >= 3 ? "the Hylian Shield" : "a shield";
    if (place >= 0x12 && place <= 0x16) return "a bottle";
    if (place == 0x1E) return level >= 3 ? "the Titan's Mitt" : "the Power Glove";
    if (place == 0x1F) return level >= 4 ? "the Red Mail" : "the Blue Mail";
    if (place >= 0x28 && place <= 0x2B) return "Master Ore";
    if (place == 0x2C) return level >= 3 ? "the Great Spin" : "";
    if (!items[place]) return "";
    return std::string("the ") + (level >= 3 ? Rental(place) ? "Nice " : place == 12 || place == 13 ? "Super " : "" : "") + items[place];
}

// ---- what this player did ----
void Recent(uint32_t i) {
    const auto at = std::find(recent.begin(), recent.end(), static_cast<uint16_t>(i));
    if (at != recent.end()) recent.erase(at);
    recent.push_front(static_cast<uint16_t>(i));
}
uint32_t Source(int course, uint32_t within) { return last_flag.source && frame_now - last_flag.frame <= within ? last_flag.source | static_cast<uint32_t>(course) << 24 : 0; }
bool Once(int which, int change, uint32_t source) {   // (the host) whether it counts: not what came with a flag counted already
    return !source || counted.insert({which * 2 + (change < 0), source}).second;
}
void Did(int which, int change, uint32_t source) {
    own_count[which] = true;
    if (host) {
        if (Once(which, change, source)) total[which] = std::max(0, total[which] + change);
        total_from[which] = self;
    } else {
        if (++op_id == 0) op_id = 1;
        ops.push_back({op_id, static_cast<uint8_t>(which), static_cast<int16_t>(change), source});
        while (ops.size() > 60) ops.pop_front();
    }
    changed[2] = true;
    if (Trace()) std::fprintf(stderr, "[coop] progress: this player's count %d by %+d (with flag %08x)\n", which, change, source);
}

void RoomBase(bool course_too) {   // another room: what it keeps until left, as it is
    for (uint32_t w = (course_too ? kLive : kRoom) / 32; w < kSaved / 32; w++) {
        seen[w] = want[w] = ReadWord(w, 0);
        for (uint32_t i = w * 32; i < w * 32 + 32; i++) ver[i] = 0;
    }
    recent.erase(std::remove_if(recent.begin(), recent.end(), [&](uint16_t i) { return i >= (course_too ? kLive : kRoom) && i < kSaved; }), recent.end());
}
void Base(const Spot& h) {   // a file or a state loaded, or a room joined: as this game has it
    for (uint32_t w = 0; w < kWords; w++) seen[w] = want[w] = ReadWord(w, 0);
    std::memset(ver, 0, sizeof ver);
    recent.clear();
    for (int i = 0; i < kPlaces; i++) { lvl[i] = lvl_want[i] = static_cast<uint8_t>(rd32(h.player + PInv + ISlots + i * 4)); lvl_ver[i] = 0; lvl_take[i] = false; }
    const int gifts = count[kGift];
    for (int c = 0; c < kCounts; c++) count[c] = ReadCount(h.player, h.course, c);
    ops.clear();
    if (++load_id == 0) load_id = 1;
    if (host) {
        std::memcpy(total, count, sizeof total);
        total[kGift] = gifts;
        counted.clear();
        std::memset(host_load, 0, sizeof host_load);
    }
    totals = host;
    based = true;
    base_course = h.course; base_stage = h.stage;
    caught_up = 0;
    for (bool& c : changed) c = true;
    std::fprintf(stderr, "[coop] progress shared from here on: %s\n", host ? "this player's is the room's" : "the host's is added to this player's");
}

void Look(const Spot& h) {   // what changed in this game since the last frame
    if (h.course != base_course || h.stage != base_stage) { RoomBase(h.course != base_course); base_course = h.course; base_stage = h.stage; }
    for (uint32_t w = 0; w < kWords; w++) {
        const uint32_t now = ReadWord(w, seen[w]);
        uint32_t d = now ^ seen[w];
        if (!d) continue;
        seen[w] = now;
        for (; d; d &= d - 1) {
            const uint32_t i = w * 32 + static_cast<uint32_t>(__builtin_ctz(d));
            Put(want, i, Get(seen, i));
            if (ver[i] < 0x7FFF) ver[i]++;
            Recent(i);
            if (Trace()) std::fprintf(stderr, "[coop] progress: this player's flag %u is %d\n", i, Get(seen, i));
        }
        changed[0] = true;
    }
    for (int i = 0; i < kPlaces; i++) {
        const uint32_t raw = rd32(h.player + PInv + ISlots + i * 4);
        const uint8_t now = static_cast<uint8_t>(std::min(raw, 255u));
        if (now == lvl[i]) continue;
        const bool lost = Rental(i) && now == 0 && lvl[i] == 1;
        if (Trace()) std::fprintf(stderr, "[coop] progress: this player's item %d from level %d to %d%s\n", i, lvl[i], now, lost ? " (back to the shop)" : "");
        lvl[i] = now;
        lvl_take[i] = false;
        if (lost) continue;
        lvl_want[i] = now;
        if (lvl_ver[i] < 255) lvl_ver[i]++;
        changed[0] = true;
    }
    for (int c = 0; c < kCounts; c++) {
        const int now = ReadCount(h.player, h.course, c);
        if (now == count[c]) continue;
        const int d = now - count[c];
        count[c] = now;
        Did(c, d, Source(h.course, d < 0 ? 2 : 240));
    }
}

// ---- what came, put in this game ----
void Tell(int from, const std::string& what) {
    if (from < 0 || what.empty()) return;
    CoopNet::Tell(Name(from) + " got " + what);
}
uint32_t FlagOfBit(uint32_t bit) {   // the story flag a bit is (the setter's number: 0x69BC52 turned around)
    static std::vector<uint16_t> of;
    if (of.empty()) {
        of.assign(1024, 0);
        for (uint32_t f = 1; f <= 1016; f++) { const uint32_t b = rd16(kEventBits + f * 2); if (b && b < 1024) of[b] = static_cast<uint16_t>(f); }
    }
    return of[bit];
}
void Apply(const Spot& h) {
    const uint32_t events = rd32(kEventMgr), m = rd32(kCourseMgr);
    if (!Heap(events) || !Heap(m) || rd32(events + 0x44) != 0) return;   // (an event runs: when it is over)
    int told = 0, quiet = 0;
    applying = true;
    constexpr int kCalls = 6;   // (the game's setter at most this often in a frame: the rest in the next)
    for (uint32_t w = 0; w < kWords && told < kCalls; w++) {
        for (uint32_t d = want[w] ^ seen[w]; d && told < kCalls; d &= d - 1) {
            const uint32_t i = w * 32 + static_cast<uint32_t>(__builtin_ctz(d));
            const bool v = Get(want, i);
            const uint32_t a = WordAt(w);
            if (!a) break;
            uint32_t kind = 0, index = i & 255;
            if (i < kLive) { kind = ver[i] ? 4 : 0; index = FlagOfBit(i); }          // (one set in this session through the setter, so
            else if (i < kRoom) kind = 2;                                             // the area sees it; what the saves had, just written)
            else if (i < kSaved) kind = 1, index = i - kRoom;
            else if ((i - kSaved) / 256 == static_cast<uint32_t>(h.course)) kind = 3, index = (i - kSaved) & 255;
            if (kind && index) { Coop::CallGame(kSetFlag, m, index, kind, v); told++; if (v) Objects::FlagCame(kind, index); }
            if (((rd32(a) >> (i & 31)) & 1) != v) wr32(a, v ? rd32(a) | 1u << (i & 31) : rd32(a) & ~(1u << (i & 31)));
            Put(seen, i, v);
            quiet++;
            if (Trace() && ver[i]) std::fprintf(stderr, "[coop] progress: flag %u set to %d here\n", i, v);
        }
        seen[w] = ReadWord(w, seen[w]);   // (what the game did on top is not this player's)
        if (!told && !(want[w] ^ seen[w])) continue;
        for (uint32_t d = want[w] ^ seen[w]; d; d &= d - 1) {
            const uint32_t i = w * 32 + static_cast<uint32_t>(__builtin_ctz(d));
            if (told < kCalls) Put(want, i, Get(seen, i));   // (one the game does not let be)
        }
    }
    for (int i = 0; i < kPlaces; i++) {
        if (!lvl_take[i]) continue;
        lvl_take[i] = false;
        if (lvl_want[i] == lvl[i]) continue;
        const bool more = lvl_want[i] > lvl[i];
        wr32(h.player + PInv + ISlots + i * 4, lvl_want[i]);
        if (i == 0x26 && more && Heap(rd32(h.player + PStamina))) Coop::CallGame(kStaminaUp, rd32(h.player + PStamina), 1, 0, 0);
        if (HudShows(i) && Heap(rd32(kHud))) Coop::CallGame(kHudItem, rd32(kHud), static_cast<uint32_t>(i), 0, 0);
        lvl[i] = lvl_want[i];
        quiet++;
        if (Trace()) std::fprintf(stderr, "[coop] progress: item %d is level %d here\n", i, lvl[i]);
        if (more && lvl_ver[i]) Tell(lvl_from[i], ItemName(i, lvl[i]));
    }
    if (totals) {
        bool waits[kCounts] = {};   // (until the host has said whether this player's own counts, it stays as it is)
        for (const Op& o : ops) waits[o.which] = true;
        for (int c = 0; c < kCounts; c++) {
            const int v = Clamp(c, total[c]);
            if (waits[c]) continue;
            const bool own = own_count[c];
            own_count[c] = false;
            if (v == count[c]) continue;
            const int was = count[c];
            WriteCount(h.player, h.course, c, v);
            count[c] = c == kGift ? v : ReadCount(h.player, h.course, c);
            quiet++;
            if (Trace()) std::fprintf(stderr, "[coop] progress: count %d from %d to %d here\n", c, was, count[c]);
            if (v > was && !own && total_from[c] >= 0 && total_from[c] != self) {
                char gift[32];
                std::snprintf(gift, sizeof gift, "%d rupees", v - was);
                if (c == kGift) CoopNet::Tell(Name(total_from[c]) + " found " + gift + ": everyone gets them");
                else Tell(total_from[c], c == kHearts ? (v - was >= 4 ? "a Heart Container" : "a Piece of Heart") : c >= kBoss ? "a Big Key" : c >= kSmall ? "a Small Key" : c == kFound ? "a Maiamai" : "");
            }
            total_from[c] = -1;
        }
        // (found is written before spent, so what is in hand comes out right whichever came first)
    }
    applying = false;
    if (caught_at == 0 && quiet > 12) { caught_at = Now(); CoopNet::Tell("Your progress and the room's are one now"); }
}

// ---- messages ----
#pragma pack(push, 1)
struct Head { uint8_t kind, version; uint32_t world; uint16_t load; };
struct FlagsMsg { Head head; uint8_t course; uint32_t stage; uint32_t words[kSaved / 32]; uint8_t level[kPlaces], changes[kPlaces]; uint16_t n; struct { uint16_t i, v; } of[200]; };
struct CoursesMsg { Head head; uint8_t n; struct { uint8_t course; uint32_t words[8]; } of[kCourses]; };
struct CountsMsg { Head head; uint16_t last; int16_t base[kGift]; uint8_t keys[kCourses]; uint8_t hosts; int32_t total[kGift + 1]; uint8_t total_keys[kCourses]; int8_t from[kCounts]; uint16_t seen[CoopNet::kPlayers], loads[CoopNet::kPlayers];
                   uint8_t n; struct { uint16_t id; uint8_t which; int16_t change; uint32_t source; } of[60]; };
#pragma pack(pop)
constexpr uint8_t kVersion = 1;
static_assert(sizeof(FlagsMsg) <= CoopNet::kStateMax && sizeof(CoursesMsg) <= CoopNet::kStateMax && sizeof(CountsMsg) <= CoopNet::kStateMax, "too long for a message");

Head MakeHead(uint8_t kind) { return {kind, kVersion, WorldId(), load_id}; }
void SendAll(const Spot& h) {
    const double now = Now();
    const auto due = [&](int k, double every) { const bool d = now - sent[k] >= (changed[k] ? .05 : every); if (d) { sent[k] = now; changed[k] = false; } return d; };
    if (due(0, .5)) {
        FlagsMsg m{};
        m.head = MakeHead(KindFlags);
        m.course = static_cast<uint8_t>(h.course);
        m.stage = h.stage;
        std::memcpy(m.words, want, sizeof m.words);
        for (int i = 0; i < kPlaces; i++) m.level[i] = lvl_want[i], m.changes[i] = lvl_ver[i];
        static size_t turn;   // the newest 120 each time, then the older ones in turns
        const size_t all = recent.size(), first = std::min<size_t>(all, 120), rest = all - first;
        const auto add = [&](uint16_t i) { m.of[m.n].i = i; m.of[m.n].v = static_cast<uint16_t>(ver[i] << 1 | Get(want, i)); m.n++; };
        for (size_t k = 0; k < first; k++) add(recent[k]);
        for (size_t k = 0; k < std::min<size_t>(rest, 80); k++) add(recent[first + (turn + k) % rest]);
        if (rest) turn = (turn + 80) % rest;
        CoopNet::Send(&m, static_cast<int>(offsetof(FlagsMsg, of) + m.n * sizeof m.of[0]));
    }
    if (due(1, 1.)) {
        CoursesMsg m{};
        m.head = MakeHead(KindCourses);
        for (uint32_t c = 0; c < kCourses; c++) {
            uint32_t any = 0;
            for (uint32_t w = 0; w < 8; w++) any |= want[kSaved / 32 + c * 8 + w];
            if (!any) continue;
            m.of[m.n].course = static_cast<uint8_t>(c);
            std::memcpy(m.of[m.n].words, want + kSaved / 32 + c * 8, 32);
            m.n++;
        }
        CoopNet::Send(&m, static_cast<int>(offsetof(CoursesMsg, of) + m.n * sizeof m.of[0]));
    }
    if (due(2, .5)) {
        CountsMsg m{};
        m.head = MakeHead(KindCounts);
        m.last = op_id;
        for (int c = 0; c < kGift; c++) m.base[c] = static_cast<int16_t>(count[c]);
        for (uint32_t c = 0; c < kCourses; c++) m.keys[c] = static_cast<uint8_t>(count[kSmall + c] | count[kBoss + c] << 4);
        m.hosts = host && totals;
        if (m.hosts) {
            for (int c = 0; c <= kGift; c++) m.total[c] = total[c];
            for (uint32_t c = 0; c < kCourses; c++) m.total_keys[c] = static_cast<uint8_t>(Clamp(kSmall, total[kSmall + c]) | Clamp(kBoss, total[kBoss + c]) << 4);
            for (int c = 0; c < kCounts; c++) m.from[c] = static_cast<int8_t>(total_from[c]);
            std::memcpy(m.seen, host_seen, sizeof m.seen);
            std::memcpy(m.loads, host_load, sizeof m.loads);
        }
        for (const Op& o : ops) { m.of[m.n].id = o.id; m.of[m.n].which = o.which; m.of[m.n].change = o.change; m.of[m.n].source = o.source; m.n++; }
        CoopNet::Send(&m, static_cast<int>(offsetof(CountsMsg, of) + m.n * sizeof m.of[0]));
    }
}

void Merge(uint32_t i, uint16_t v, bool on) {
    if (i >= kFlags || (Own(i >> 5) >> (i & 31) & 1)) return;
    if (v < ver[i] || (v == ver[i] && (!on || Get(want, i)))) return;
    if (v) { if (v != ver[i]) Recent(i); }
    else caught_up++;
    ver[i] = v;
    Put(want, i, on);
}
void CameFlags(int p, const std::vector<uint8_t>& raw) {
    FlagsMsg m{};
    if (raw.size() < offsetof(FlagsMsg, of) || raw.size() > sizeof m) return;
    std::memcpy(&m, raw.data(), raw.size());
    if (m.n > 200 || raw.size() != offsetof(FlagsMsg, of) + m.n * sizeof m.of[0]) return;
    const bool course = m.course == base_course, room = course && m.stage == base_stage;
    for (uint32_t k = 0; k < m.n; k++) {   // (those with changes first: they decide)
        const uint32_t i = m.of[k].i;
        if ((i >= kLive && i < kRoom && !course) || (i >= kRoom && i < kSaved && !room)) continue;
        Merge(i, m.of[k].v >> 1, m.of[k].v & 1);
    }
    for (uint32_t w = 0; w < kSaved / 32; w++) {
        if ((w >= kLive / 32 && w < kRoom / 32 && !course) || (w >= kRoom / 32 && !room)) continue;
        for (uint32_t d = m.words[w] & ~want[w]; d; d &= d - 1) Merge(w * 32 + static_cast<uint32_t>(__builtin_ctz(d)), 0, true);
    }
    for (int i = 0; i < kPlaces; i++) {
        const uint8_t l = m.level[i], v = m.changes[i];
        if (l > 5 || v < lvl_ver[i] || (v == lvl_ver[i] && l <= lvl_want[i])) continue;
        lvl_ver[i] = v;
        lvl_want[i] = l;
        lvl_take[i] = true;
        lvl_from[i] = p;
    }
}
void CameCourses(const std::vector<uint8_t>& raw) {
    CoursesMsg m{};
    if (raw.size() < offsetof(CoursesMsg, of) || raw.size() > sizeof m) return;
    std::memcpy(&m, raw.data(), raw.size());
    if (m.n > kCourses || raw.size() != offsetof(CoursesMsg, of) + m.n * sizeof m.of[0]) return;
    for (uint32_t k = 0; k < m.n; k++) {
        if (m.of[k].course >= kCourses) continue;
        const uint32_t first = kSaved + m.of[k].course * 256u;
        for (uint32_t w = 0; w < 8; w++)
            for (uint32_t d = m.of[k].words[w] & ~want[first / 32 + w]; d; d &= d - 1) Merge(first + w * 32 + static_cast<uint32_t>(__builtin_ctz(d)), 0, true);
    }
}
void CameCounts(int p, const std::vector<uint8_t>& raw) {
    CountsMsg m{};
    if (raw.size() < offsetof(CountsMsg, of) || raw.size() > sizeof m) return;
    std::memcpy(&m, raw.data(), raw.size());
    if (m.n > 60 || raw.size() != offsetof(CountsMsg, of) + m.n * sizeof m.of[0]) return;
    if (host) {
        if (host_load[p] != m.head.load) {   // his counts as his game had them: the larger of each
            for (int c = 0; c < kGift; c++) total[c] = std::max(total[c], Clamp(c, m.base[c]));
            for (uint32_t c = 0; c < kCourses; c++) {
                total[kSmall + c] = std::max(total[kSmall + c], Clamp(kSmall, m.keys[c] & 15));
                total[kBoss + c] = std::max(total[kBoss + c], Clamp(kBoss, m.keys[c] >> 4));
            }
            host_load[p] = m.head.load;
            host_seen[p] = m.last;
            changed[2] = true;
            return;
        }
        for (uint32_t k = 0; k < m.n; k++) {
            const auto& o = m.of[k];
            if (static_cast<int16_t>(o.id - host_seen[p]) <= 0 || o.which >= kCounts || std::abs(o.change) > 999) continue;
            host_seen[p] = o.id;
            const bool counts = Once(o.which, o.change, o.source);
            if (counts) { total[o.which] = std::max(0, total[o.which] + o.change); total_from[o.which] = p; }
            changed[2] = true;
            if (Trace()) std::fprintf(stderr, "[coop] progress: player %d's count %d by %+d %s: %d\n", p, o.which, o.change, counts ? "counted" : "was counted already", total[o.which]);
        }
        return;
    }
    if (p != 0 || !m.hosts || m.loads[self] != load_id) { if (p == 0) totals = false; return; }
    while (!ops.empty() && static_cast<int16_t>(ops.front().id - m.seen[self]) <= 0) ops.pop_front();
    for (int c = 0; c < kCounts; c++) {
        const int v = Clamp(c, c <= kGift ? m.total[c] : c < kBoss ? m.total_keys[c - kSmall] & 15 : m.total_keys[c - kBoss] >> 4);
        if (v != total[c]) total_from[c] = m.from[c] >= 0 && m.from[c] < CoopNet::kPlayers ? m.from[c] : -1;   // (news: who it is from)
        total[c] = v;
    }
    if (!totals) {   // (the first since this game's load: no rupees for what was found before)
        totals = true;
        count[kGift] = total[kGift];
        for (int& f : total_from) f = -1;
    }
}

// ---- the game's own calls seen on the way ----
void FlagHook(CPU* c) {   // a flag set: what is found or used next came with it
    if (applying || !running.load(std::memory_order_relaxed) || !c->r[1] || (c->r[2] != 3 && c->r[2] != 4) || !c->r[3]) return;
    last_flag.source = 1u << 20 | c->r[2] << 16 | (c->r[1] & 0xFFFF);
    last_flag.frame = frame_now;
}
bool picked = false;   // an item out of a chest or found is being given
void GiveHook(CPU* c) {   // an item given: from a chest or a find, its rupees are for everyone
    if (applying || !running.load(std::memory_order_relaxed) || !based) return;
    if (Trace()) std::fprintf(stderr, "[coop] progress: item %02x given (from %06x)\n", c->r[0], c->r[14]);
    picked = (c->r[14] & ~1u) == kFromPickup || pretend;
}
void RupeesHook(CPU* c) {   // the game puts rupees in the wallet (only ever while it gives an item)
    if (!picked || applying || !running.load(std::memory_order_relaxed) || !based) return;
    picked = false;
    const int n = static_cast<int>(c->r[1]);
    if (n <= 0 || n > 9999 || !Heap(c->r[0])) return;
    count[kGift] += n;
    own_rupees = std::min<int>(n, 9999 - static_cast<int>(rd16(c->r[0] + IRupees)));
    Did(kGift, n, Source(base_course, 240));
}
void LoadHook(CPU*) { reload = true; }

// ---- tests ----
void Tests(const Spot& h) {
    static const char* script = std::getenv("PWR_COOP_DO");
    if (!script || !*script) return;
    char* end;
    const double when = std::strtod(script, &end);
    if (*end != ':' || albw_test_clock(0) < when) return;
    const char* stop = std::strchr(end, '|');
    const std::string line(end + 1, stop ? static_cast<size_t>(stop - end - 1) : std::strlen(end + 1));
    script = stop ? stop + 1 : "";
    unsigned a = 0, b = 0, c = 0;
    const uint32_t inv = h.player + PInv;
    static std::vector<uint8_t> before;
    const std::vector<uint8_t> now(g_mem + h.player + 0x400, g_mem + h.player + 0x620);
    std::fprintf(stderr, "[coop] test: %s\n", line.c_str());
    if (std::sscanf(line.c_str(), "give %x", &a) == 1) Coop::CallGame(kGive, a, h.player, 0, 0);
    else if (std::sscanf(line.c_str(), "flag %x %x %x", &a, &b, &c) == 3) Coop::CallGame(kSetFlag, rd32(kCourseMgr), b, a, c);
    else if (std::sscanf(line.c_str(), "slot %x %x", &a, &b) == 2 && a < static_cast<unsigned>(kPlaces)) wr32(inv + ISlots + a * 4, b);
    else if (std::sscanf(line.c_str(), "key %x", &a) == 1) g_mem[inv + ISmall] = static_cast<uint8_t>(g_mem[inv + ISmall] + static_cast<int8_t>(a));
    else if (std::sscanf(line.c_str(), "chest %x %x", &a, &b) == 2) {
        Coop::CallGame(kSetFlag, rd32(kCourseMgr), a, 3, 1);
        pretend = true;
        Coop::CallGame(kGive, b, h.player, 0, 0);
        pretend = false;
    } else if (std::sscanf(line.c_str(), "door %x", &a) == 1) {
        Coop::CallGame(kSetFlag, rd32(kCourseMgr), a, 3, 1);
        if (g_mem[inv + ISmall]) g_mem[inv + ISmall]--;
    } else if (line == "fall") Coop::CallGame(kHeal, h.player, static_cast<uint32_t>(-80), 1, 0);
    else if (line == "dump") {
        std::string s;
        char t[32];
        for (int i = 0; i < kPlaces; i++) { std::snprintf(t, sizeof t, "%u", rd32(inv + ISlots + i * 4)); s += t; }
        uint32_t ev = 0, sv = 0;
        for (uint32_t w = 0; w < kLive / 32; w++) ev += static_cast<uint32_t>(__builtin_popcount(ReadWord(w, 0)));
        for (uint32_t w = kSaved / 32; w < kWords; w++) sv += static_cast<uint32_t>(__builtin_popcount(ReadWord(w, 0)));
        std::fprintf(stderr, "[coop] test: items %s; %u story flags, %u saved flags; hearts %d, Maiamais %d (%d used), small keys %d, big key %d, rupees %u\n", s.c_str(), ev, sv,
                     ReadCount(h.player, h.course, kHearts), ReadCount(h.player, h.course, kFound), ReadCount(h.player, h.course, kSpent), g_mem[inv + ISmall], g_mem[inv + IBoss], rd16(inv + IRupees));
    }
    const std::vector<uint8_t> after(g_mem + h.player + 0x400, g_mem + h.player + 0x620);
    for (size_t i = 0; i < now.size(); i++) if (now[i] != after[i]) std::fprintf(stderr, "[coop] test: player+%zx from %d to %d\n", i + 0x400, now[i], after[i]);
}

void SetEnv(const char* name, const std::string& value) {
#ifdef _WIN32
    _putenv_s(name, value.c_str());
#else
    setenv(name, value.c_str(), 1);
#endif
}
// The co-op save as it is before this game, in backups/ beside it, the newest ten kept: rooms add others' progress to it
void Backup(const std::filesystem::path& own) {
    namespace fs = std::filesystem;
    std::error_code e;
    if (!fs::exists(own / "savedata" / "Save_0.bin", e)) return;
    const std::time_t t = std::time(nullptr);
    char name[32];
    std::strftime(name, sizeof name, "%Y-%m-%d_%H-%M-%S", std::localtime(&t));
    const fs::path all = own / "backups";
    fs::create_directories(all, e);
    fs::copy(own / "savedata", all / name, fs::copy_options::recursive, e);
    if (e) { std::fprintf(stderr, "[coop] the co-op save could not be backed up: %s\n", e.message().c_str()); return; }
    std::vector<fs::path> kept;
    for (fs::directory_iterator it(all, e), end; !e && it != end; it.increment(e)) if (it->path().filename().string().size() == 19) kept.push_back(it->path());
    std::sort(kept.begin(), kept.end());
    for (size_t i = 0; i + 10 < kept.size(); i++) fs::remove_all(kept[i], e);
}

}  // namespace

bool On() { static const bool on = std::getenv("ALBW_COOP_SAVE") != nullptr; return on; }

void Frame(const Spot& h, bool in_room, int self_, uint32_t frame) {
    frame_now = frame;
    static unsigned loads;
    if (loads != albw_state_loads()) { loads = albw_state_loads(); reload = true; }
    const bool now = On() && in_room;
    if (now != running.load(std::memory_order_relaxed)) {
        running.store(now, std::memory_order_relaxed);
        reload = true;
        caught_at = 0;
        count[kGift] = 0;
        std::memset(host_load, 0, sizeof host_load);
        for (auto& o : others) o.store(0, std::memory_order_relaxed);
    }
    if (h.course == kScenes) return;   // (the story told in scenes of its own; left alone, the title plays one with a Link who has everything)
    Tests(h);
    if (!now) return;
    if (self != self_) { self = self_; reload = true; }
    host = self == 0;
    const double began = Now();
    if (reload) { reload = false; Base(h); }
    Look(h);
    Apply(h);
    SendAll(h);
    if (Trace()) {
        static double busy, worst;
        static int frames;
        const double took = Now() - began;
        busy += took;
        worst = std::max(worst, took);
        if (++frames == 600) { std::fprintf(stderr, "[coop] progress took %.0f us a frame (%.0f at most)\n", busy / frames * 1e6, worst * 1e6); busy = worst = 0; frames = 0; }
    }
}

void Came(int player, const std::vector<uint8_t>& m) {
    if (!running.load(std::memory_order_relaxed) || !based || reload || m.size() < sizeof(Head) || player == self) return;
    Head h;
    std::memcpy(&h, m.data(), sizeof h);
    const int how = h.version == kVersion && h.world == WorldId() ? 1 : 2;
    if (others[player].exchange(how, std::memory_order_relaxed) != how && how == 2)
        CoopNet::Tell(Name(player) + " plays another randomizer seed: progress is not shared with them");
    if (how != 1) return;
    if (h.kind == KindFlags) CameFlags(player, m);
    else if (h.kind == KindCourses) CameCourses(m);
    else if (h.kind == KindCounts) CameCounts(player, m);
}
void Gone(int player) { host_load[player] = 0; others[player].store(0, std::memory_order_relaxed); }
int With(int player) { return player >= 0 && player < CoopNet::kPlayers ? others[player].load(std::memory_order_relaxed) : 0; }

void Install() {
    if (!On()) return;
    for (const uint32_t pc : {static_cast<uint32_t>(kSetFlag), static_cast<uint32_t>(kGive), static_cast<uint32_t>(kAddRupees), static_cast<uint32_t>(kLoad), static_cast<uint32_t>(kHudItem), static_cast<uint32_t>(kStaminaUp)})
        if (!rt_has_code(pc)) { std::fprintf(stderr, "[coop] the game's code is not where shared progress expects it (%06X)\n", pc); return; }
    if (!rt_add_call_hook(kSetFlag, FlagHook) || !rt_add_call_hook(kGive, GiveHook) || !rt_add_call_hook(kAddRupees, RupeesHook) || !rt_add_call_hook(kLoad, LoadHook))
        std::fprintf(stderr, "[coop] no hook left for shared progress\n");
    std::fprintf(stderr, "[coop] this is the co-op save%s%s: progress is shared with the room's other co-op saves\n", *World() && std::strcmp(World(), "1") ? " of the randomizer's " : "", *World() && std::strcmp(World(), "1") ? World() : "");
}

}  // namespace Share

// main.c, before the saves are looked at: with the player's setting (CO-OP: Co-op save), the game plays a save of its own, beside
// it its save states; save sync keeps to the normal one. A randomizer seed's (ALBW_SEED, launcher.cpp) is in that seed's folder.
extern "C" void albw_coop_save_start(const char* settings) {
    const char *seed = std::getenv("ALBW_SEED"), *dir = std::getenv("PWR_SAVE_DIR");
    if (!std::getenv("ALBW_COOP_SAVE")) {
        if (!AlbwIni::File(settings ? settings : "").Bool("General", "online_save", false)) return;
        if (dir && *dir && !(seed && *seed)) return;   // (a save folder somebody chose)
        Share::SetEnv("ALBW_COOP_SAVE", seed && *seed ? seed : "1");
    } else if (dir && *dir) return;
    const std::string own = seed && *seed && dir && *dir ? std::string(dir) + "/coop" : "user/albw/coop";
    std::error_code e;
    std::filesystem::create_directories(own + "/states", e);
    Share::SetEnv("PWR_SAVE_DIR", own);
    Share::SetEnv("ALBW_STATE_DIR", own + "/states");
    Share::SetEnv("RECOMP_SAVES_OFF", "1");
    Share::Backup(own);
    std::fprintf(stderr, "[coop] the co-op save, in %s\n", own.c_str());
}
