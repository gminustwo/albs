// Online co-op in the game (2026-12-17, the user: "see if we can add online co-op"; its hold on the game rebuilt on 2026-12-18
// from the game's own code). Every player plays his own game. Thirty times a second each copy sends how its Link looks: where
// he stands and faces, the animations his model plays and how far along, what he wears and holds, the transform his model
// ended with, the things he shot, threw or carries, and the sounds he made. In the other copies he is drawn as another model of
// the kind the game makes for its own Link, kept with the very routines the game's update of Link uses each frame, in a heap
// and a block of memory of this file's, in the same area only, in his own tunic's colors. Nothing of his touches the game he is
// drawn in: no collision, no hits; his sounds are only played. The room: coop_net.cpp; progress: coop_share.cpp; enemies:
// coop_foes.cpp; the colors: tunic_colors.cpp.
//
// PWR_COOP_HOST=1, PWR_COOP_JOIN=<code or address>, PWR_COOP_JOIN_FILE=<path with the code>, PWR_COOP_MODE=0|1|2,
// PWR_COOP_NAME=<name>: in a room from the start (tests; PWR_COOP_PUBLIC=1 the room listed, PWR_COOP_ANY=1 any public room joined); PWR_COOP_LOG=1: what is sent and drawn, each second.
#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include "coop.h"
#include "coop_foes.h"
#include "coop_net.h"
#include "coop_share.h"
#include "coop_objects.h"
#include "cpu.h"
#include "release.h"
#include "albw/overlay.h"
#include "albw/presentation.h"

extern "C" {
uint32_t k_region_state(uint32_t addr);
void k_add_region(uint32_t base, uint32_t size, uint32_t perm, uint32_t state);
int k_region_list(uint32_t* base, uint32_t* size, uint32_t* state, int max);
void albw_single_layout(float ww, float wh, float top[4], float panel[4]);
int albw_crossing_now(void);                     // screen.cpp: a fissure's swirl fills the view
int albw_camera_view(float m[12], float* cot);   // screen.cpp: the world camera's axes and place, and its cotangent
}

namespace P = ALBW::Presentation;

namespace {

// ---- the game (North American addresses; release.h finds the European and Japanese ones), as its code has them ----
// Link: the player data's +0x10 (0x1DD484 takes it so). +0x2CC his handle, +0x3D0 his place, +0x3E8 his heading, +0x598 his
// health and +0x599 its most; his items' levels from +0x434 (the sword's; +0x4AC the gloves', +0x4B4 the boots'); +0x600 his
// model; +0x604 his merging (its +0x28 the wall part, 0x3A8608); +0x620 the handle of what he carries (0x1DD134 looks it up);
// +0x630 the holders of what is in his hands, 25 of them (0 the sword, 10 the shield), each with its model at +4: his update
// goes through them at 0x1DCBC8; +0x6BC 1 while he is a painting.
// His update (0x1DC9C8) keeps his model with 0x28C4CC (the tunic: its frame in s0), 0x28C45C (sword: level, shown), 0x4CE9C4
// (shield: shown, level), 0x28C40C (gloves), 0x169A40 (boots), 0x28C068 (scale, heading, place; a fifth word on the stack),
// 0x28C010 and 0x28C02C (shown). Such a model is 0x144 bytes, made by 0x28C954 (its method table 0x6DA424); 0x28C76C makes it
// opaque. Its root model at +0x10 (and another at +0x14); its two animation requests at +0x3C and +0x5C, 0x20 bytes each:
// +5 asked, +6 blended, +8 over how many frames, +0x10 the player, +0x14 the one asked (-2: none), +0x16 the one playing,
// +0x1C a listener for its sounds and effects; 0x28C068 takes the requests (0x28D820) and plays the texture animations at
// +0x18 (the tunic's), +0x1C, +0x20 (the shield's)... on the root (0x168E9C). The players at +0x4C and +0x6C: +0x0C playing,
// +0x14 what plays (its number, +8 its frame, +0xC the frame before, +0x10 its rate, +0x14 its length, +0x26 changed); +0x78
// fade frames, +0x88 the old pose's weight going down, +0x8C its step. The look: +0xCA on, +0xCD turned at once, +0xD0 at
// what, +0x11C how fast, +0x124 his heading (0x1DCB3C).
// A model (method table 0x6EBEF0; 0x6DBB44 and 0x6F7DF0 kinds too): +0x28 which parts show (a bit each), +0x30 listed to be
// drawn, +0x50 its resource (+8, then +0x84 its name), +0x5C its parts, +0x64 their table (each +0x90, +4: its bit),
// +0x74 scale, +0x80 matrix (taken as given with +0x164's 0x40000000, as 0x28C0B4 does), +0x134 opacity. 0x2C2D00 makes one
// from a description (as 0x14DF18 fills it), 0x4CEAF0 places it, 0x4CF478 lists it (the renderer's: count +0x5C, room +0x60,
// table +0x64, free +0x68, 0x1300D4; a node left behind is marked at +4), 0x4CEA18 shows a part, 0x4D0A60 ends it; the scene's
// models hang on a list at the renderer's +0x50.
// Heaps: 0x10C7C makes one (start, size, name, 0), the heaps' 0x10983C makes one the thread's, 0x10BAB4 takes memory from it,
// 0x10CF28 and 0x10CEE0 take and give back; an expanded heap's 16th method (0x58035C) says the largest block left.
// Animations: 0x16A2FC readies a player (count, 0, 1), 0x16A2A4 puts one in it, 0x16A02C binds it, 0x16898C picks one, 0x168E9C
// applies it to a model; the wall part builds its own so (0x2D1D50). The wall part: +0x24 the side shown, from +0x28 each
// side's 0x28 bytes: its flat model, then its three animations (0x2D2694, 0x2D3230).
// Actors: the world's list (0x52FBA0), a kind's profile 0x19B04C (table 0x727C28: +8 its kind, +0x10 its name, +0x1C8 its
// resource groups, each counting its resources at +0xC8 and listing them at +0xD0, 0x5330BC), +0x34C an actor's model.
// Sounds: 0x19A014 starts one (the sound, its name; the sound's +0x38 its actor's handle, +0x14 its place's holder, +0x6C);
// 0x14DBF4 plays one at a place (actor, name, place, 0).
// The scene manager: +0x18 the course, +0x1C the area, +0x48 the course to go to (-1: none, 0x44B674). The task manager's +0x25:
// which kind of task runs, set by each as it is made, 0 by the game's play (0x1E31E8, 0x1E3228; 1 and 3 by others, 0x37B358,
// 0x25E86C), as Link's own code tests it (0x1DB890): the title's demo and the file select have a Link too.
constexpr GameAddr kLinkCalc{0x001DE420u}, kLinkModel{0x001DC9C8u};
constexpr GameAddr kNew{0x0010BAB4u}, kUseHeap{0x0010983Cu}, kHeapMake{0x0010CC7Cu}, kHeapTake{0x0010CF28u}, kHeapGive{0x0010CEE0u};
constexpr GameAddr kBodyNew{0x0028C954u}, kBodyOpaque{0x0028C76Cu}, kBodyTunic{0x0028C4CCu}, kBodyPlace{0x0028C068u}, kBodySword{0x0028C45Cu},
    kBodyShield{0x004CE9C4u}, kBodyGloves{0x0028C40Cu}, kBodyBoots{0x00169A40u}, kBodyCalc{0x0028C010u}, kBodyShow{0x0028C02Cu};
constexpr GameAddr kModelNew{0x002C2D00u}, kModelCalc{0x004CEAF0u}, kModelListed{0x004CF478u}, kModelPart{0x004CEA18u}, kModelEnd{0x004D0A60u};
constexpr GameAddr kAnimApply{0x00168E9Cu}, kAnimReady{0x0016A2FCu}, kAnimPut{0x0016A2A4u}, kAnimBind{0x0016A02Cu}, kAnimPick{0x0016898Cu};
constexpr GameAddr kSoundStart{0x0019A014u}, kSoundPlay{0x0014DBF4u};
constexpr GameAddr kRoutines[] = {kLinkCalc, kLinkModel, kNew, kUseHeap, kHeapMake, kHeapTake, kHeapGive, kBodyNew, kBodyOpaque, kBodyTunic,
    kBodyPlace, kBodySword, kBodyShield, kBodyGloves, kBodyBoots, kBodyCalc, kBodyShow, kModelNew, kModelCalc, kModelListed, kModelPart,
    kModelEnd, kAnimApply, kAnimReady, kAnimPut, kAnimBind, kAnimPick};
constexpr GameAddr kHeaps{0x00715210u}, kScenes{0x00709DF8u}, kTasks{0x00712468u}, kPlayerData{0x0070FB60u}, kRenderer{0x0070B960u}, kWorld{0x00706E20u}, kProfiles{0x00727C28u};
constexpr GameAddr kBodyVt{0x006DA424u}, kModelVt{0x006EBEF0u}, kModelVtB{0x006DBB44u}, kModelVtC{0x006F7DF0u}, kExpHeapVt{0x006F7584u},
    kTextVt{0x006F5988u}, kNoText{0x006C57E0u}, kSwordText{0x00434DB8u}, kShieldText{0x00434DD4u};
constexpr uint32_t kBodySize = 0x144, kActorList = 0x0003DBBCu;
constexpr uint32_t LHandle = 0x2CC, LPlace = 0x3D0, LHeading = 0x3E8, LHealth = 0x598, LSword = 0x434, LGloves = 0x4AC, LBoots = 0x4B4,
                   LModel = 0x600, LMerging = 0x604, LCarry = 0x620, LHands = 0x630, LPainted = 0x6BC;
constexpr int kHands = 25, kHandSword = 0, kHandShield = 10;
constexpr uint32_t AProfile = 0x2D0, AGone = 0x2D7, AModel = 0x34C;
constexpr uint16_t kNotAsked = 0xFFFE, kNoAnim = 0xFFFF, kAnims = 0xB0;

// ---- what a player sends ----
#pragma pack(push, 1)
struct Clip { uint32_t index; float frame, before, rate, length; };   // an animation as its player has it (index ~0: none)
struct InHand { uint8_t which, shown; float matrix[12], scale[3]; };     // his sword (A to D) or shield (A, B) as drawn
enum : uint8_t { InPlay = 1, Painted = 2, Paused = 4, Hidden = 8 };
enum : uint8_t { KindPose = 0, KindThings = 1, KindSounds = 2 };   // (a message's first byte)
struct Pose {
    uint8_t kind;
    uint32_t frame;              // the sender's game frames, counted from its start
    uint8_t flags, course;
    uint32_t stage;
    uint8_t health, health_most; // quarter hearts
    float pos[3];
    uint32_t heading;
    float scale[3], matrix[12];  // his model's (or his painting's) last transform
    uint16_t playing[2];         // each animation playing, kNoAnim none
    uint16_t asked[2];           // asked this frame (kNotAsked: nothing), over this many frames
    uint8_t blend[2];
    uint8_t starts[2];           // counts each time one is asked: a start the receiver must not miss
    Clip clip[2];
    uint8_t tunic, sword, sword_out, shield, shield_out, gloves, boots;
    uint8_t look, look_now;
    float look_at[3], look_speed[2];
    InHand hand[2];
    uint32_t tunic_rgb, cap_rgb;   // his colors (0: the game's own)
    // Painted: his flat model, from the side (0) or the front (1); the parts that show; its three animations: which, and where
    uint8_t side, side_anim[3];
    uint16_t side_parts;
    float side_frame[3], side_rate[3];
};
// The things of his drawn apart from his model: what is in his hands, and what he shot, threw, laid or carries. Each is a model
// the game loaded, named by its resource's name (a hash of it); where it is.
struct Thing {
    uint8_t hand;                // the hand holder it is in (1..24), else 0
    uint16_t kind;               // an actor's kind (0: in his hand)
    uint16_t serial;             // the same thing from one message to the next
    uint32_t name;               // its resource's name, hashed
    uint8_t parts;               // which of its parts show (0: all)
    int16_t turn[9], scale[3];   // its matrix without its place, in 1/2048; its scale, in 1/1024
    float pos[3];
};
constexpr int kThings = 22;
struct Things { uint8_t kind; uint32_t frame; uint8_t course; uint32_t stage; uint8_t count; Thing thing[kThings]; };
constexpr int kThingsHead = 11;
#pragma pack(pop)
static_assert(sizeof(Things) <= CoopNet::kStateMax && offsetof(Things, thing) == kThingsHead, "too many things for a message");
static_assert(sizeof(Pose) <= CoopNet::kStateMax, "a pose too large for a message");

bool Trace() { static const bool on = std::getenv("PWR_COOP_LOG") != nullptr; return on; }
std::atomic<uint32_t> frame_no{0};   // the game's frames (Link's own update counts them)
double Now() {
    using namespace std::chrono;
    return duration<double>(steady_clock::now().time_since_epoch()).count();
}
bool Readable(uint32_t p) { return (p >= 0x1F000000u && p < 0x1F600000u) || (p >= 0x00100000u && k_region_state(p) != 0); }   // (video memory too)
bool Heap(uint32_t p) { return p >= 0x08000000u && p < 0x1F000000u && !(p & 3) && k_region_state(p) != 0; }
float F(uint32_t a) { float v; std::memcpy(&v, g_mem + a, 4); return v; }
void PutF(uint32_t a, float v) { std::memcpy(g_mem + a, &v, 4); }
bool Real(const float* v, int n, float most) {
    for (int i = 0; i < n; i++) if (!std::isfinite(v[i]) || std::fabs(v[i]) > most) return false;
    return true;
}
bool Transform(const float* m, const float* s) {   // a model's matrix and scale that can be drawn
    for (int row = 0; row < 3; row++) if (!Real(m + row * 4, 3, 16.f) || !Real(m + row * 4 + 3, 1, 1e5f)) return false;
    return Real(s, 3, 16.f);
}
// a pose from another copy, before anything of it reaches the game
bool Sound(Pose& s) {
    const auto anim = [](uint16_t a) { return a < kAnims || a == kNoAnim; };
    if (!(s.flags & InPlay)) return true;
    if (s.course > 40 || s.stage > 255 || !Real(s.pos, 3, 1e5f) || !Transform(s.matrix, s.scale)) return false;
    for (int k = 0; k < 2; k++) {
        if (!anim(s.playing[k]) || !(anim(s.asked[k]) || s.asked[k] == kNotAsked)) return false;
        Clip& c = s.clip[k];
        if (c.index != ~0u && (c.index >= kAnims || !Real(&c.frame, 4, 1e4f))) c.index = ~0u;
        s.blend[k] = std::min<uint8_t>(s.blend[k], 60);
        InHand& h = s.hand[k];
        if (h.shown && (h.which >= (k ? 2 : 4) || !Transform(h.matrix, h.scale))) h.shown = 0;
    }
    if (s.tunic > 2 || s.sword > 4 || s.shield > 2 || s.gloves > 3) return false;
    if (s.look && (!Real(s.look_at, 3, 1e5f) || !Real(s.look_speed, 2, 16.f))) s.look = 0;
    if ((s.flags & Painted) && (s.side > 1 || !Real(s.side_frame, 3, 1e4f) || !Real(s.side_rate, 3, 64.f))) s.flags = static_cast<uint8_t>((s.flags & ~Painted) | Hidden);
    s.sword_out = s.sword_out != 0; s.shield_out = s.shield_out != 0; s.boots = s.boots != 0; s.look_now = s.look && s.look_now;
    return true;
}

// ---- calls into the game (from the hook, on its thread) ----
CPU at;   // the hook's registers (the stack to go below)
uint32_t CallS(uint32_t pc, uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3, const float* s0, const uint32_t* fifth) {
    CPU k = at;
    k.r[0] = a0; k.r[1] = a1; k.r[2] = a2; k.r[3] = a3;
    k.r[13] = (at.r[13] - 0x200u) & ~7u;
    if (fifth) { k.r[13] -= 8; wr32(k.r[13], *fifth); }
    if (s0) std::memcpy(&k.s[0], s0, 4);
    k.r[14] = EXIT_MAGIC;
    k.r[15] = pc & ~1u;
    k.thumb = pc & 1;
    rt_run(&k);
    return k.r[0];
}
uint32_t Call(uint32_t pc, uint32_t a0 = 0, uint32_t a1 = 0, uint32_t a2 = 0, uint32_t a3 = 0) { return CallS(pc, a0, a1, a2, a3, nullptr, nullptr); }
uint32_t InHeap(uint32_t heap, uint32_t pc, uint32_t a0 = 0, uint32_t a1 = 0, uint32_t a2 = 0, uint32_t a3 = 0) {   // with that heap the thread's
    const uint32_t heaps = rd32(kHeaps), was = Call(kUseHeap, heaps, heap), r = Call(pc, a0, a1, a2, a3);
    Call(kUseHeap, heaps, was);
    return r;
}

// ---- this file's memory: part of the game's linear memory it never reaches (its 64 MB end at 0x18000000; neighbours.cpp's
// block starts at 0x18800000), where the GPU can read the tunics. Each other player's Link has a heap of his own in it, for
// all his models: the heap Link's own is in had room for one more Link (54 KB left by his house, 36 KB a Link, 2026-12-17) ----
constexpr uint32_t kBlock = 0x18200000u, kBlockSize = 0x00300000u, kMagic = 0x34504F43u;   // "COP4" (each build's layout its own)
constexpr int kSlots = CoopNet::kPlayers - 1;
struct Drawn {                   // a drawn Link, in the block
    uint32_t heap, model, beside, beside_handle, beside_model, shown;   // his heap, his model; the Link of this game's it was made beside
    uint32_t starts[2];                                                 // the starts applied
    uint32_t hand[2], hand_which[2], hand_shown[2];                     // his sword and shield
    uint32_t tunic, tunic_wait;                                         // his tunic made; frames before it is tried again
    uint32_t things_wait;                                               // frames before a thing that could not be made is tried again
    uint32_t wait, fails;                                               // the same for his model
    uint32_t flat[2], flat_anim[2][3], flat_pick[2][3], flat_parts[2];  // his painting, each side: its model, animations, picked, parts shown
    uint32_t flat_dressed[2], flat_wait[2], flat_used;                  // its cloth found and made his; when to look again; the bytes taken
};
constexpr uint32_t kDrawnAt = kBlock + 0x40, kDrawnSize = 0xC0, kWork = kBlock + 0x400, kTunics = kBlock + 0x1000, kTunicSize = 0x54000u,
                   kFlatTunic = 0x21000u, kHeapsAt = kBlock + 0x100000u, kHeapSize = 0x80000u;   // (his tunic's textures, then his painting's)
static_assert(sizeof(Drawn) <= kDrawnSize && kSlots * kDrawnSize + 0x40 <= 0x400 && 0x1000 + kSlots * kTunicSize <= 0x100000 &&
              0x100000 + kSlots * kHeapSize <= kBlockSize, "the block's layout");
struct Piece { uint32_t key, model, resource, shown, parts, count; };   // a model of one of his things (kept and used again)
constexpr int kPieces = kThings + 4;
constexpr uint32_t kPiecesAt = kBlock + 0x600;
static_assert(0x600 + kSlots * kPieces * sizeof(Piece) <= 0x1000, "the block's layout");
Piece GetPiece(int slot, int i) { Piece r; std::memcpy(&r, g_mem + kPiecesAt + (slot * kPieces + i) * sizeof r, sizeof r); return r; }
void SetPiece(int slot, int i, const Piece& r) { std::memcpy(g_mem + kPiecesAt + (slot * kPieces + i) * sizeof r, &r, sizeof r); }
Drawn GetDrawn(int i) { Drawn r; std::memcpy(&r, g_mem + kDrawnAt + i * kDrawnSize, sizeof r); return r; }
void SetDrawn(int i, const Drawn& r) { std::memcpy(g_mem + kDrawnAt + i * kDrawnSize, &r, sizeof r); }
bool BlockThere() { return k_region_state(kBlock) != 0 && rd32(kBlock) == kMagic; }
bool AnyBlock() { return k_region_state(kBlock) != 0 && (rd32(kBlock) & 0xFFFFFFu) == (kMagic & 0xFFFFFFu); }   // (one of an earlier build's, in a save state, too)
size_t Sweep(uint32_t lo, uint32_t hi, uint32_t heap);
bool MakeBlock() {
    static int free_ = -1;
    if (BlockThere()) return true;
    if (AnyBlock()) {   // an earlier build's layout: its models out of the scene first
        const size_t n = Sweep(kBlock, kBlock + kBlockSize, 0);
        std::fprintf(stderr, "[coop] this state was made in co-op by an earlier build: %zu models of it taken down\n", n);
        wr32(kBlock, 0);
        free_ = 1;   // (the memory there is this file's)
    }
    if (free_ < 0) {
        uint32_t base[256], size[256], state[256];
        const int n = k_region_list(base, size, state, 256);
        free_ = 1;
        for (int i = 0; i < n; i++) if (base[i] < kBlock + kBlockSize && base[i] + size[i] > kBlock) free_ = 0;
        if (!free_) std::fprintf(stderr, "[coop] the game has memory where the others' Links would go: they can't be drawn\n");
    }
    if (!free_) return false;
    if (k_region_state(kBlock) == 0) k_add_region(kBlock, kBlockSize, 3, 7);
    else for (uint32_t a = kBlock; a < kBlock + kBlockSize; a += 0x1000) if (k_region_state(a) == 0) { k_add_region(a, kBlock + kBlockSize - a, 3, 7); break; }   // (an earlier build's was smaller)
    std::memset(g_mem + kBlock, 0, 0x1000);
    wr32(kBlock, kMagic);
    return true;
}

// ---- names and models ----
const char* ResourceName(uint32_t res) {   // a model resource's name, "" when it has none
    const uint32_t raw = Heap(res) ? rd32(res + 8) : 0, name = Heap(raw) ? rd32(raw + 0x84) : 0;
    return name >= 0x08000000u && name < 0x1F000000u && k_region_state(name) && k_region_state(name + 31) ? reinterpret_cast<const char*>(g_mem + name) : "";
}
uint32_t Hash(const char* s) {   // (0: no name)
    if (!*s) return 0;
    uint32_t h = 0x811C9DC5u;
    for (int i = 0; s[i] && i < 32; i++) { h ^= static_cast<uint8_t>(s[i]); h *= 0x01000193u; }
    return h ? h : 1;
}
bool AModelOf(uint32_t m) { if (!Heap(m)) return false; const uint32_t v = rd32(m); return v == kModelVt || v == kModelVtB || v == kModelVtC; }
bool PartShows(uint32_t m, uint32_t part) {
    const uint32_t bits = rd32(m + 0x28), count = rd32(m + 0x5C), table = rd32(m + 0x64);
    if (!Heap(bits) || !Heap(table) || part >= std::min(count, 1024u)) return true;
    const uint32_t p = rd32(table + part * 4), d = Heap(p) ? rd32(p + 0x90) : 0;
    if (!Heap(d)) return true;
    const uint32_t bit = rd16(d + 4);
    return g_mem[bits + bit / 8] >> (bit % 8) & 1;
}
int SwordOrShield(int k, uint32_t m, uint32_t* resource) {   // which sword (A..D) or shield (A, B) a model is, by its resource's name
    if (!Heap(m) || rd32(m) != kModelVt) return -1;
    const char* n = ResourceName(rd32(m + 0x50));
    const char* stem = k ? "Shield" : "Sword";
    const size_t len = std::strlen(stem);
    if (std::strncmp(n, stem, len) || n[len] < 'A' || n[len] >= (k ? 'C' : 'E') || n[len + 1]) return -1;
    if (resource) *resource = rd32(m + 0x50);
    return n[len] - 'A';
}
void Unhook(uint32_t model) {   // the renderer's list: nothing left pointing at a model about to go (marked as a node it let go)
    const uint32_t r = rd32(kRenderer);
    if (!Heap(r)) return;
    const uint32_t used = rd32(r + 0x5C), room = rd32(r + 0x60), table = rd32(r + 0x64);
    if (used > room || room > 4096 || !Heap(table)) return;
    for (uint32_t i = 0; i < used; i++) {
        const uint32_t n = rd32(table + i * 4);
        if (Heap(n) && rd32(n) == model) { wr32(n, 0); g_mem[n + 4] = 1; }
    }
}
// The scene's models that lie in a piece of this file's memory, out of it (the scene's own list is gone through, so one that
// went with its scene is never touched). How many there were.
size_t Sweep(uint32_t lo, uint32_t hi, uint32_t heap) {
    std::vector<uint32_t> found;
    const uint32_t scene = rd32(kRenderer);
    if (!Heap(scene)) return 0;
    const uint32_t head = scene + 0x50;
    uint32_t n = rd32(head + 4);
    for (int guard = 0; n && n != head && guard < 100000 && Heap(n); guard++, n = rd32(n + 4))
        if (n - 0x10 >= lo && n - 0x10 < hi && rd32(n - 0x10) == kModelVt) found.push_back(n - 0x10);
    if (found.empty()) return 0;
    const uint32_t heaps = rd32(kHeaps), was = heap ? Call(kUseHeap, heaps, heap) : 0;
    for (const uint32_t m : found) { Call(kModelPart, m, 0, 0); Call(kModelListed, m, 0, 0); }
    for (const uint32_t m : found) { Call(kModelEnd, m); Unhook(m); }
    if (heap) Call(kUseHeap, heaps, was);
    return found.size();
}
uint32_t RoomIn(uint32_t heap) {   // the largest block a heap has left (an expanded heap's 16th method)
    const uint32_t vt = Heap(heap) ? rd32(heap) : 0;
    if (vt < 0x00100000u || vt >= 0x00800000u) return 0;
    const uint32_t f = rd32(vt + 15 * 4);
    return rt_has_code(f) ? Call(f, heap, 4) : 0;
}
// A model of a resource, made the way the game makes an actor's (its description as 0x14DF18 fills it), in a heap; hidden
uint32_t NewModel(uint32_t resource, uint32_t heap, uint32_t name_text) {
    uint32_t need = 0x4000;
    for (uint32_t i = 0; i < 4; i++) { const uint32_t n = rd32(resource + 0x4C + i * 4); if (n > 0x20000) return 0; need += n; }
    const uint32_t r = rd32(kRenderer);
    if (!Heap(r) || rd32(r + 0x60) - rd32(r + 0x5C) < 4 || !rd32(r + 0x68) || RoomIn(heap) < need) return 0;   // (room in the renderer's list, a free node)
    const uint32_t d = kWork + 0x40;
    std::memset(g_mem + d, 0, 64);
    wr32(d, kTextVt); wr32(d + 4, kNoText);
    wr32(d + 8, kTextVt); wr32(d + 0x0C, name_text);
    wr32(d + 0x10, resource);
    wr32(d + 0x18, 1);
    g_mem[d + 0x1C] = g_mem[d + 0x1D] = g_mem[d + 0x38] = 1;
    g_mem[d + 0x39] = 0xC4;
    const uint32_t m = InHeap(heap, kModelNew, d);
    if (!Heap(m) || rd32(m) != kModelVt) return 0;
    Call(kModelListed, m, 0, 0);
    for (uint32_t i = 0; i < std::max(std::min(rd32(m + 0x5C), 16u), 1u); i++) Call(kModelPart, m, 0, i);
    return m;
}
void ShowModel(uint32_t m, uint32_t parts, uint32_t was) {   // which parts show (0: none, and off the list)
    const uint32_t n = std::min(rd32(m + 0x5C), 16u);
    for (uint32_t i = 0; i < n; i++) if ((parts ^ was) >> i & 1 || !was) Call(kModelPart, m, parts >> i & 1, i);
    if (!parts || !was) Call(kModelListed, m, parts != 0, 0);
    if (!parts) wr32(m + 0x134, 0);
}
void PlaceModel(uint32_t m, const float matrix[12], const float scale[3]) {   // as 0x28C0B4 does: the matrix taken as given
    std::memcpy(g_mem + m + 0x80, matrix, 48);
    std::memcpy(g_mem + m + 0x74, scale, 12);
    wr32(m + 0x164, rd32(m + 0x164) | 0x40000000u);
    PutF(m + 0x134, 1.f);
    Call(kModelCalc, m);
}

// ---- this player's Link ----
struct Here_ { bool ok = false; int course = 0; uint32_t stage = 0; bool leaving = false; uint32_t link = 0, model = 0; };
Here_ Here() {   // where he is, and his actor and model while he is in play
    Here_ h;
    const uint32_t sm = k_region_state(kScenes) ? rd32(kScenes) : 0, pd = k_region_state(kPlayerData) ? rd32(kPlayerData) : 0;
    const uint32_t tasks = k_region_state(kTasks) ? rd32(kTasks) : 0;
    if (!Heap(sm) || !Heap(pd) || !Heap(tasks)) return h;
    h.course = g_mem[sm + 0x18];
    h.stage = rd32(sm + 0x1C);
    h.leaving = g_mem[sm + 0x48] != 0xFF;
    h.link = rd32(pd + 0x10);
    if (!Heap(h.link) || !Heap(h.link + 0x6C0)) return h;
    const int most = g_mem[h.link + LHealth + 1];
    h.model = rd32(h.link + LModel);
    h.ok = g_mem[tasks + 0x25] == 0 && most >= 12 && most <= 80 && Heap(h.model) && rd32(h.model) == kBodyVt;
    return h;
}
uint32_t WallPart(uint32_t link) { const uint32_t m = rd32(link + LMerging), w = Heap(m) ? rd32(m + 0x28) : 0; return Heap(w) ? w : 0; }
void TakePainting(uint32_t link, Pose& s) {   // the side of the wall part that shows
    const uint32_t wall = WallPart(link);
    for (uint32_t v = 0; wall && v < 2; v++) {
        const uint32_t m = rd32(wall + 0x28 + v * 0x28);
        if (!Heap(m) || rd32(m) != kModelVt || g_mem[m + 0x30] != 1) continue;
        s.flags = static_cast<uint8_t>((s.flags | Painted) & ~Hidden);
        s.side = static_cast<uint8_t>(v);
        std::memcpy(s.scale, g_mem + m + 0x74, 12);
        std::memcpy(s.matrix, g_mem + m + 0x80, 48);
        s.side_parts = 0;
        for (uint32_t i = 0; i < std::min(rd32(m + 0x5C), 16u); i++) if (PartShows(m, i)) s.side_parts |= static_cast<uint16_t>(1u << i);
        for (uint32_t k = 0; k < 3; k++) {
            const uint32_t a = rd32(wall + 0x2C + v * 0x28 + k * 4), on = Heap(a) && rd32(a + 0x0C) == 1 ? rd32(a + 0x14) : 0;
            s.side_anim[k] = 255;
            s.side_frame[k] = s.side_rate[k] = 0.f;
            if (!Heap(on) || rd32(on) > 15) continue;
            s.side_anim[k] = static_cast<uint8_t>(rd32(on));
            s.side_frame[k] = F(on + 8);
            s.side_rate[k] = F(on + 0x10);
        }
        return;
    }
}
uint8_t starts[2];
bool TakePose(const Here_& h, Pose& s) {
    const uint32_t l = h.link, body = h.model, root = rd32(body + 0x10);
    if (!Heap(root)) return false;
    s.flags = InPlay;
    s.course = static_cast<uint8_t>(h.course);
    s.stage = h.stage;
    s.health = g_mem[l + LHealth];
    s.health_most = g_mem[l + LHealth + 1];
    std::memcpy(s.pos, g_mem + l + LPlace, 12);
    s.heading = rd32(l + LHeading);
    std::memcpy(s.scale, g_mem + root + 0x74, 12);
    std::memcpy(s.matrix, g_mem + root + 0x80, 48);
    if (g_mem[root + 0x30] != 1) s.flags |= Hidden;
    if (g_mem[l + LPainted] == 1) TakePainting(l, s);
    for (uint32_t k = 0; k < 2; k++) {   // what his update is about to take: a request is a start, with the game's own blend
        const uint32_t e = body + 0x3C + k * 0x20, player = rd32(e + 0x10);
        const uint16_t asked = static_cast<uint16_t>(rd16(e + 0x14)), playing = static_cast<uint16_t>(rd16(e + 0x16));
        s.playing[k] = playing < kAnims ? playing : kNoAnim;
        s.asked[k] = asked < kAnims || asked == kNoAnim ? asked : kNotAsked;
        s.blend[k] = static_cast<uint8_t>(std::min<uint32_t>(rd32(e + 8), 60));
        if (s.asked[k] != kNotAsked) {
            starts[k]++;
            if (Trace() && k == 0) std::fprintf(stderr, "[coop] sent animation %u (start %u), over %u frames\n", s.asked[k], starts[k], s.blend[k]);
        }
        s.starts[k] = starts[k];
        Clip& c = s.clip[k];
        c.index = ~0u;
        const uint32_t on = Heap(player) && rd32(player + 0x0C) == 1 ? rd32(player + 0x14) : 0;
        if (Heap(on) && rd32(on) < kAnims) { c.index = rd32(on); std::memcpy(&c.frame, g_mem + on + 8, 16); }
    }
    const uint32_t tunic = rd32(body + 0x18), ts = Heap(tunic) ? rd32(tunic + 0x14) : 0;
    const float worn = Heap(ts) ? F(ts + 8) : 0.f;
    s.tunic = worn >= 0.f && worn < 2.5f ? static_cast<uint8_t>(worn + .5f) : 0;
    const uint32_t sh = rd32(body + 0x20), ss = Heap(sh) ? rd32(sh + 0x14) : 0;
    const float shield = Heap(ss) ? F(ss + 8) : 0.f;
    s.shield = shield >= 0.f && shield < 2.5f ? static_cast<uint8_t>(shield + .5f) : 0;
    s.sword = static_cast<uint8_t>(std::min(rd32(l + LSword), 4u));
    s.gloves = static_cast<uint8_t>(std::min(rd32(l + LGloves), 3u));
    s.boots = rd32(l + LBoots) != 0;
    s.sword_out = PartShows(root, rd32(body + 0xA4));
    s.shield_out = PartShows(root, rd32(body + 0xA8));
    s.look = g_mem[body + 0xCA] == 1;
    s.look_now = g_mem[body + 0xCD] == 1;
    std::memcpy(s.look_at, g_mem + body + 0xD0, 12);
    std::memcpy(s.look_speed, g_mem + body + 0x11C, 8);
    for (int k = 0; k < 2; k++) {
        InHand& h2 = s.hand[k];
        h2.shown = 0;
        const uint32_t holder = rd32(l + LHands + (k ? kHandShield : kHandSword) * 4), m = Heap(holder) ? rd32(holder + 4) : 0;
        const int which = SwordOrShield(k, m, nullptr);
        if (which < 0) continue;
        h2.which = static_cast<uint8_t>(which);
        h2.shown = g_mem[m + 0x30] == 1;
        std::memcpy(h2.matrix, g_mem + m + 0x80, 48);
        std::memcpy(h2.scale, g_mem + m + 0x74, 12);
    }
    s.tunic_rgb = P::tunic_color[s.tunic].load(std::memory_order_relaxed);
    s.cap_rgb = P::cap_color[s.tunic].load(std::memory_order_relaxed);
    return Sound(s);
}

// ---- another player, as he is to be drawn this frame: his poses as they came, shown a little behind so they come evenly ----
struct Remote {
    std::deque<Pose> came;       // the newest last
    double play = 0;             // the sender's frame shown now
    double slack = 4;            // how far behind the newest that is kept: more when they come unevenly
    uint32_t last_came = 0;      // (frame_no when the last came)
    bool running = false;
    Pose now{};
    void Clear() { came.clear(); running = false; }
    static float Lerp(float a, float b, float t) { return a + (b - a) * t; }
    static void On(Clip& c, float frames) {   // a clip played on, up to its end
        if (c.index == ~0u || frames <= 0.f) return;
        c.frame += c.rate * frames;
        if (c.length > 0.f) c.frame = std::clamp(c.frame, 0.f, c.length);
        c.before = c.frame;
    }
    static float Between(const Clip& a, const Clip& b, float t) {   // a frame between two of the same clip, the short way round its loop
        float d = b.frame - a.frame;
        if (a.length > 0.f && std::fabs(d) > a.length * .5f) d += d > 0.f ? -a.length : a.length;
        float f = a.frame + d * t;
        if (a.length > 0.f) { if (f < 0.f) f += a.length; else if (f > a.length) f -= a.length; }
        return f;
    }
    bool Advance() {   // once a game frame; whether there is anything to draw
        if (came.empty()) return false;
        const double newest = came.back().frame;
        if (!running) { play = newest - slack; running = true; }
        else {
            const double off = newest - slack - play;
            if (std::fabs(off) > 45.0 && !(came.back().flags & Paused)) play = newest - slack;
            else play += 1.0 + std::clamp(off * .08, -.25, .25);
        }
        while (came.size() > 2 && came[1].frame <= play) came.pop_front();
        const Pose& a = came.front();
        if (came.size() == 1 || a.frame >= play) {   // nothing newer to go toward: as it was, its clips on a few frames at most
            now = a;
            if (came.size() == 1 && !(a.flags & Paused)) for (Clip& c : now.clip) On(c, static_cast<float>(std::min(play - a.frame, 4.0)));
            return true;
        }
        const Pose& b = came[1];
        now = a;   // (what can't be between two poses: the earlier one's, until the later one's frame)
        if (a.course != b.course || a.stage != b.stage || !(a.flags & InPlay) || !(b.flags & InPlay) || ((a.flags ^ b.flags) & Painted)) return true;
        float d2 = 0;
        for (int i = 0; i < 3; i++) d2 += (b.pos[i] - a.pos[i]) * (b.pos[i] - a.pos[i]);
        if (d2 > 9.f) return true;   // (put elsewhere: never slid across)
        const double span = std::max(1.0, static_cast<double>(b.frame - a.frame));
        const float t = static_cast<float>(std::clamp((play - a.frame) / span, 0.0, 1.0));
        for (int i = 0; i < 3; i++) { now.pos[i] = Lerp(a.pos[i], b.pos[i], t); now.scale[i] = Lerp(a.scale[i], b.scale[i], t); }
        for (int i = 0; i < 12; i++) now.matrix[i] = Lerp(a.matrix[i], b.matrix[i], t);
        now.heading = a.heading + static_cast<uint32_t>(static_cast<int32_t>(static_cast<int32_t>(b.heading - a.heading) * t));
        for (int i = 0; i < 3; i++) now.side_frame[i] = a.side_frame[i] + a.side_rate[i] * t * static_cast<float>(span);
        for (int k = 0; k < 2; k++) {
            const Clip &ca = a.clip[k], &cb = b.clip[k];
            if (ca.index != ~0u && ca.index == cb.index && ca.length == cb.length && a.starts[k] == b.starts[k]) now.clip[k].frame = now.clip[k].before = Between(ca, cb, t);
            else On(now.clip[k], t * static_cast<float>(span));
            const InHand &ha = a.hand[k], &hb = b.hand[k];
            if (ha.shown && hb.shown && ha.which == hb.which) {
                for (int i = 0; i < 12; i++) now.hand[k].matrix[i] = Lerp(ha.matrix[i], hb.matrix[i], t);
                for (int i = 0; i < 3; i++) now.hand[k].scale[i] = Lerp(ha.scale[i], hb.scale[i], t);
            }
        }
        return true;
    }
    void Came(const Pose& s, uint32_t frame_no) {
        if (!came.empty()) {
            const int32_t ahead = static_cast<int32_t>(s.frame - came.back().frame);
            if (ahead < -600 || ahead > 3600) Clear();   // (his copy started again)
            else if (ahead <= 0) {                       // late, out of order; or the same frame said again (paused)
                if (ahead == 0) came.back() = s;
                return;
            } else if (running && !(came.back().flags & Paused)) {
                // the gap since the last one, beyond what its frames take: that much further behind, coming back slowly
                const double gap = static_cast<double>(frame_no - last_came) - ahead;
                if (gap > 0) slack = std::min(14.0, std::max(slack, 3.0 + gap));
                else slack = std::max(4.0, slack - .06);
            }
        }
        last_came = frame_no;
        came.push_back(s);
        while (came.size() > 60) came.pop_front();
    }
};
Remote remotes[CoopNet::kPlayers];

// ---- his models ----
int SlotOf(int player, int self) { return player < self ? player : player - 1; }   // (the others, in order)
void HandShow(Drawn& r, int k, bool on) {
    if (!r.hand[k] || r.hand_shown[k] == (on ? 1u : 0u)) return;
    ShowModel(r.hand[k], on ? 1u : 0u, r.hand_shown[k] == 1);
    r.hand_shown[k] = on;
}
// His models away, all of them, while the scene they are in is there, then the heap with whatever else was in it
void End(int slot, Drawn& r) {
    const uint32_t lo = kHeapsAt + slot * kHeapSize;
    if (r.heap) std::fprintf(stderr, "[coop] a Link taken down (%zu models)\n", Sweep(lo, lo + kHeapSize, r.heap));
    std::memset(g_mem + kPiecesAt + slot * kPieces * sizeof(Piece), 0, kPieces * sizeof(Piece));
    r = Drawn();
}
void HandDraw(Drawn& r, int k, const Here_& h, const InHand& want) {
    // the sword or shield this game has loaded of that one (the holder keeps its four), else the nearest
    const uint32_t holder = rd32(h.link + LHands + (k ? kHandShield : kHandSword) * 4);
    int best = -1;
    uint32_t resource = 0;
    for (uint32_t i = 0; want.shown && Heap(holder) && i < 4; i++) {
        uint32_t res = 0;
        const int v = SwordOrShield(k, rd32(holder + 0x1C + i * 4), &res);
        if (v >= 0 && (best < 0 || std::abs(v - want.which) < std::abs(best - want.which))) { best = v; resource = res; }
    }
    if (best < 0) { HandShow(r, k, false); return; }
    if (r.hand[k] && r.hand_which[k] != static_cast<uint32_t>(best)) {   // (another sword: its memory stays taken until his heap goes)
        HandShow(r, k, false);
        Call(kModelEnd, r.hand[k]);
        Unhook(r.hand[k]);
        r.hand[k] = 0;
    }
    if (!r.hand[k]) {
        if (r.wait) return;
        r.hand[k] = NewModel(resource, r.heap, k ? kShieldText : kSwordText);
        r.hand_which[k] = static_cast<uint32_t>(best);
        r.hand_shown[k] = 0;
        if (!r.hand[k]) {
            r.wait = 120;
            if (r.fails++ < 5) std::fprintf(stderr, "[coop] a %s could not be made (%u KB left)\n", k ? "shield" : "sword", RoomIn(r.heap) / 1024);
            return;
        }
    }
    PlaceModel(r.hand[k], want.matrix, want.scale);
    HandShow(r, k, true);
}

// His tunic in his own colors: his model's tunic animation (+0x18) binds one of three textures (green, blue, red: the frame it
// stands at) through a list of GPU commands each, for the texture units it uses. Those three are copied into this file's block
// with their lists, the lists made to point at the copies, and his model's tunic made to use them; tunic_colors.cpp colors what
// lies there (albw_coop_tunic). The copies are the player's own game's, never stored.
constexpr uint32_t kTextureBytes = 0xAA80u, kTextureSpan = 0xAB00u;   // (a 128 x 256 ETC1A4 texture with its smaller levels)
bool NoTunic(const char* why, uint32_t a = 0, uint32_t b = 0) {   // (said a few times: the Link then wears the game's, in this player's colors)
    static int told;
    if (told++ < 6 || Trace()) std::fprintf(stderr, "[coop] no tunic of his own yet: %s (%08x %08x)\n", why, a, b);
    return false;
}
uint32_t VirtualOf(uint32_t pa) { return pa >= 0x18000000u && pa < 0x18600000u ? pa + 0x07000000u : pa >= 0x20000000u && pa < 0x28000000u ? pa - 0x0C000000u : 0; }
// the GPU's texture unit registers (PICA200): unit 0 at 0x80, unit 1 at 0x90, unit 2 at 0x98; within: +2 its size, +4 its levels,
// +5 its address, and its format: unit 0's at 0x8E, the others' at +6
uint32_t UnitReg(uint32_t unit, int what) { const uint32_t base = unit == 0 ? 0x80u : unit == 1 ? 0x90u : 0x98u; return what < 3 ? base + (what == 0 ? 2u : what == 1 ? 4u : 5u) : unit == 0 ? 0x8Eu : base + 6u; }
bool CommandSets(uint32_t list, uint32_t word, uint32_t reg) { const uint32_t h = rd32(list + word * 4 + 4); return (h & 0xFFFF) == reg && (h >> 16 & 15) != 0; }
bool MakeTunic(int slot, uint32_t tunic) {
    const uint32_t res = rd32(tunic + 4), out = kTunics + slot * kTunicSize, pixels = out + 0x800;
    if (!Heap(res) || rd32(res + 0x0C) != 1 || rd32(res + 0x14) != 3) return NoTunic("the resource", res, Heap(res) ? rd32(res + 0x14) : 0);
    const uint32_t raw = rd32(res), binding = rd32(res + 8), frames = rd32(res + 0x10), name = Heap(raw) ? rd32(raw) : 0;
    if (!Heap(binding) || !Heap(frames) || name < 0x08000000u || !k_region_state(name) || std::memcmp(g_mem + name, "Link_Change", 12)) return NoTunic("its name", raw, name);
    for (uint32_t f = 0; f < 3; f++) {   // each frame: its units' command lists, then its texture
        const uint32_t from = rd32(frames + f * 4), to = out + 0x100 + f * 0x200;
        if (!Heap(from)) return NoTunic("a texture", f, from);
        std::memcpy(g_mem + to, g_mem + from, 32);
        uint32_t pa = 0;
        for (uint32_t u = 0; u < 3; u++) {
            const uint32_t list = rd32(from + u * 8), copy = to + 0x40 + u * 0x40;
            // (size, levels, address, format: a 128 x 256 ETC1A4 texture, the same one for all three units)
            if ((list & 3) || !Readable(list) || !CommandSets(list, 0, UnitReg(u, 0)) || !CommandSets(list, 2, UnitReg(u, 1)) || !CommandSets(list, 4, UnitReg(u, 2)) ||
                rd32(list + 24) != 13 || (pa && pa != rd32(list + 16) << 3)) return NoTunic("its commands", f << 8 | u, list);
            pa = rd32(list + 16) << 3;
            std::memcpy(g_mem + copy, g_mem + list, 48);
            wr32(copy + 16, (pixels + f * kTextureSpan + 0x0C000000u) >> 3);   // (linear memory's physical address)
            wr32(to + u * 8, copy);
        }
        const uint32_t va = VirtualOf(pa);
        if (!va || !Readable(va)) return NoTunic("its place", pa, va);
        if (albw_tunic_texture(g_mem + va, 128, 256, 13) != static_cast<int>(8 + f + 1)) return NoTunic("its pixels", va, f);   // (not there yet: later)
        std::memcpy(g_mem + pixels + f * kTextureSpan, g_mem + va, kTextureBytes);
        wr32(out + 0x40 + f * 4, to);
    }
    std::memcpy(g_mem + out, g_mem + res, 24);   // the resource, with its frames ours
    wr32(out + 8, out + 0x30);
    wr32(out + 0x30, rd32(binding));
    wr32(out + 0x10, out + 0x40);
    wr32(tunic + 4, out);
    g_mem[tunic + 0x26] = 1;
    return true;
}

bool Beside(const Drawn& r, const Here_& h) {   // still the Link, and so the area, he was made beside
    return Heap(r.model) && rd32(r.model) == kBodyVt && r.beside == h.link && r.beside_handle == rd32(h.link + LHandle) && r.beside_model == h.model;
}
void ThingsHide(int slot);
void FlatShow(Drawn& r, uint32_t v, uint32_t parts) {   // parts: which show (0: hidden)
    if (!r.flat[v] || r.flat_parts[v] == parts) return;
    ShowModel(r.flat[v], parts, r.flat_parts[v]);
    r.flat_parts[v] = parts;
}
void BodyHide(Drawn& r) {
    if (r.model && r.shown) {
        Call(kBodyShow, r.model, 0);
        PutF(r.model + 0x100, 0.f);
        for (const uint32_t o : {0x10u, 0x14u}) { const uint32_t m = rd32(r.model + o); if (Heap(m)) wr32(m + 0x134, 0); }
    }
    r.shown = 0;
}
// His painting in his colors. The outline's animation lays one of three pictures of the body and of the cap each time it runs
// (the wobble of its lines) by writing that picture's GPU command list into a material of the model. So after the animations,
// each such list with the cloth on its texture (tunic_colors.cpp knows the cloth) is replaced by one of his: the same commands
// with a copy of the texture, in his part of this file's block. A table there (a save state keeps it) for each side: where in
// the materials such lists go, and each list met with its replacement.
struct Dress { uint32_t places, place[8], lists, of[12], with[12], texture[12], copy[12]; };
constexpr uint32_t kDressSize = 0x200;
static_assert(sizeof(Dress) <= kDressSize);
uint32_t ClothList(uint32_t c, uint32_t* w, uint32_t* h, uint32_t* bytes) {   // the texture a command list binds, when it has cloth on it
    if ((c & 3) || c < 0x08000000u || (c >= kBlock && c < kBlock + kBlockSize) || !Readable(c) || !Readable(c + 47)) return 0;
    const uint32_t reg = rd32(c + 4) & 0xFFFF, fmt = rd32(c + 24) & 15, pa = rd32(c + 16) << 3;
    if ((reg != UnitReg(0, 0) && reg != UnitReg(1, 0) && reg != UnitReg(2, 0)) || (fmt != 13 && fmt != 4)) return 0;
    const uint32_t va = VirtualOf(pa);
    *w = rd32(c) >> 16 & 0x7FF;
    *h = rd32(c) & 0x7FF;
    if (!va || !Readable(va) || !(albw_tunic_texture(g_mem + va, *w, *h, static_cast<int>(fmt)) & 15)) return 0;
    *bytes = 0;
    for (uint32_t l = 0; l <= (rd32(c + 8) >> 16 & 15); l++) *bytes += std::max((*w >> l) * (*h >> l), 64u) * (fmt == 4 ? 2 : 1);
    return va;
}
void FlatDress(int slot, Drawn& r, uint32_t v) {
    const uint32_t room = kTunics + slot * kTunicSize + kFlatTunic, end = kTunics + (slot + 1) * kTunicSize, table = room + v * kDressSize;
    Dress d;
    uint32_t w, h, bytes;
    if (!r.flat_dressed[v]) {   // where the lists go, once (looked for again while the textures are not there)
        if (r.flat_wait[v]) { r.flat_wait[v]--; return; }
        r.flat_wait[v] = 60;
        if (!r.flat_used) r.flat_used = 2 * kDressSize;
        std::memset(&d, 0, sizeof d);
        for (uint32_t a = kHeapsAt + slot * kHeapSize, stop = a + kHeapSize; a < stop && d.places < 8; a += 4)
            if (ClothList(rd32(a), &w, &h, &bytes)) d.place[d.places++] = a;
        if (!d.places) return;
        std::memcpy(g_mem + table, &d, sizeof d);
        r.flat_dressed[v] = 1;
        if (Trace()) std::fprintf(stderr, "[coop] a painting's cloth: %u places\n", d.places);
    }
    std::memcpy(&d, g_mem + table, sizeof d);
    for (uint32_t i = 0; i < std::min(d.places, 8u); i++) {
        const uint32_t c = rd32(d.place[i]);
        if (c >= kBlock && c < kBlock + kBlockSize) continue;   // (his already)
        uint32_t with = 0;
        for (uint32_t k = 0; k < std::min(d.lists, 12u); k++) if (d.of[k] == c) with = d.with[k];
        if (!with && d.lists < 12) {
            const uint32_t va = ClothList(c, &w, &h, &bytes);
            if (!va) continue;
            uint32_t copy = 0, next = room + r.flat_used;
            for (uint32_t k = 0; k < d.lists; k++) if (d.texture[k] == va) copy = d.copy[k];   // (its other units' lists share it)
            if (!copy) {
                copy = (next + 127) & ~127u;
                if (copy + bytes + 64 > end) continue;
                std::memcpy(g_mem + copy, g_mem + va, bytes);
                next = copy + bytes;
            }
            with = (next + 15) & ~15u;
            if (with + 48 > end) continue;
            std::memcpy(g_mem + with, g_mem + c, 48);
            wr32(with + 16, (copy + 0x0C000000u) >> 3);
            r.flat_used = with + 48 - room;
            d.of[d.lists] = c; d.with[d.lists] = with; d.texture[d.lists] = va; d.copy[d.lists] = copy;
            d.lists++;
            std::memcpy(g_mem + table, &d, sizeof d);
            if (Trace()) std::fprintf(stderr, "[coop] a painting's texture is his own: %u x %u (%u KB used)\n", w, h, r.flat_used / 1024);
        }
        if (with) wr32(d.place[i], with);
    }
}
void SetClipFrame(uint32_t player, float frame) {   // where what plays stands (and stood), changed
    const uint32_t on = rd32(player + 0x14);
    PutF(on + 8, frame); PutF(on + 12, frame); PutF(on + 16, 0.f);
    g_mem[on + 0x26] = 1;
}
// His painting: this game's own flat Link again (its resource), made once for each side, its animations put together as the
// wall part puts its own together (0x2D1D50) from the same lists
void DrawFlat(int slot, Drawn& r, const Here_& h, const Pose& s) {
    const uint32_t v = s.side, wall = WallPart(h.link), from = wall ? rd32(wall + 0x28 + v * 0x28) : 0;
    FlatShow(r, v ^ 1, 0);
    if (!Heap(from) || rd32(from) != kModelVt) { FlatShow(r, v, 0); return; }
    if (!r.flat[v] && !r.wait) {
        r.flat[v] = NewModel(rd32(from + 0x50), r.heap, kNoText);
        if (!r.flat[v]) { r.wait = 120; if (r.fails++ < 5) std::fprintf(stderr, "[coop] a painting could not be made (%u KB left)\n", RoomIn(r.heap) / 1024); }
        for (uint32_t k = 0; r.flat[v] && k < 3; k++) {
            const uint32_t own = rd32(wall + 0x2C + v * 0x28 + k * 4), count = Heap(own) ? rd32(own + 4) : 0, list = count ? rd32(own + 8) : 0;
            r.flat_anim[v][k] = 0;
            r.flat_pick[v][k] = ~0u;
            if (!count || count > 16 || !Heap(list)) continue;
            const uint32_t a = InHeap(r.heap, kHeapTake, 0xA8, r.heap, 4);
            if (!Heap(a)) continue;
            std::memset(g_mem + a, 0, 0xA8);
            Call(kAnimReady, a, count, 0, 1);
            for (uint32_t i = 0; i < count; i++) Call(kAnimPut, a, i, rd32(list + i * 4));
            Call(kAnimBind, a, ~0u, ~0u, r.flat[v]);
            r.flat_anim[v][k] = a;
        }
        if (Trace() && r.flat[v]) std::fprintf(stderr, "[coop] a painting made, %s (%u KB left)\n", v ? "from the front" : "from the side", RoomIn(r.heap) / 1024);
    }
    const uint32_t m = r.flat[v];
    if (!m) return;
    for (uint32_t k = 0; k < 3; k++) {
        const uint32_t a = r.flat_anim[v][k];
        if (!a || s.side_anim[k] >= rd32(a + 4)) continue;
        if (r.flat_pick[v][k] != s.side_anim[k]) {   // another of them: from its start, at once (a pick of one, no blend)
            const uint32_t pick = kWork + 0x1A0;
            std::memset(g_mem + pick, 0, 0x5C);
            wr32(pick, 1); wr32(pick + 4, 3); wr32(pick + 8, pick + 12);
            wr32(pick + 12, s.side_anim[k]);
            PutF(pick + 20, 1.f); PutF(pick + 24, -1.f); PutF(pick + 28, 1.f);
            wr32(pick + 32, ~0u);
            Call(kAnimPick, a, pick);
            r.flat_pick[v][k] = s.side_anim[k];
        }
        const uint32_t on = rd32(a + 0x14);
        if (rd32(a + 0x0C) != 1 || !Heap(on)) continue;
        SetClipFrame(a, std::clamp(s.side_frame[k], 0.f, std::max(0.f, F(on + 0x14))));
        Call(kAnimApply, a, m, 0);
    }
    FlatDress(slot, r, v);
    float matrix[12];
    std::memcpy(matrix, s.matrix, 48);
    for (int i = 0; i < 3; i++) matrix[i * 4 + 3] += matrix[i * 4 + 2] * .03f;   // (off the wall, along its normal)
    PlaceModel(m, matrix, s.scale);
    FlatShow(r, v, s.side_parts ? s.side_parts : 0xFFFFu);
}
void Hide(int slot, Drawn& r) {
    for (uint32_t v = 0; v < 2; v++) FlatShow(r, v, 0);
    for (int k = 0; k < 2; k++) HandShow(r, k, false);
    ThingsHide(slot);
    BodyHide(r);
}
void Make(int slot, Drawn& r, const Here_& h) {
    const uint32_t lo = kHeapsAt + slot * kHeapSize;
    const uint32_t fails = r.fails;
    r = Drawn();
    r.fails = fails;
    std::memset(g_mem + lo, 0, kHeapSize);
    wr32(kWork, kTextVt);
    wr32(kWork + 4, kWork + 8);
    std::memcpy(g_mem + kWork + 8, "CoopLink", 9);
    const uint32_t heap = Call(kHeapMake, lo, kHeapSize, kWork, 0);
    if (!Heap(heap) || rd32(heap) != kExpHeapVt) { r.wait = 120; if (r.fails++ < 5) std::fprintf(stderr, "[coop] no heap for a Link\n"); return; }
    const uint32_t before = RoomIn(heap);
    const uint32_t mem = InHeap(heap, kNew, kBodySize), m = Heap(mem) ? InHeap(heap, kBodyNew, mem) : 0;
    r.heap = heap;
    if (!Heap(m) || rd32(m) != kBodyVt) {
        End(slot, r);
        r.wait = 120; r.fails = fails + 1;
        if (fails < 5) std::fprintf(stderr, "[coop] a Link could not be made\n");
        return;
    }
    for (uint32_t k = 0; k < 2; k++) {   // his requests as Link's start, without a listener: his animations' sounds and effects are not this game's
        const uint32_t from = h.model + 0x3C + k * 0x20, to = m + 0x3C + k * 0x20;
        std::memcpy(g_mem + to, g_mem + from, 12);
        wr16(to + 0x14, kNotAsked);
        wr32(to + 0x1C, 0);
    }
    r.model = m;
    r.beside = h.link;
    r.beside_handle = rd32(h.link + LHandle);
    r.beside_model = h.model;
    r.shown = 2;   // (not known: shown or hidden by the first call)
    r.starts[0] = r.starts[1] = ~0u;
    std::fprintf(stderr, "[coop] a Link made (%u KB of his heap's %u)\n", (before - RoomIn(heap)) / 1024, before / 1024);
}
bool Playing(uint32_t player, const Clip& c) {   // a player playing that clip
    if (!Heap(player) || rd32(player + 0x0C) != 1) return false;
    const uint32_t on = rd32(player + 0x14);
    return Heap(on) && rd32(on) == c.index && F(on + 0x14) == c.length;
}
void Pose_(int slot, Drawn& r, const Here_& h, const Pose& s);
void DrawLink(int slot, Drawn& r, const Here_& h, const Pose& s) {
    if (r.wait) r.wait--;
    if (!r.model) { if (!r.wait) Make(slot, r, h); if (!r.model) return; }
    const uint32_t heaps = rd32(kHeaps), was = Call(kUseHeap, heaps, r.heap);   // (what the game makes for him goes in his heap)
    if (s.flags & Painted) {   // a painting: his model and what he holds out of sight
        BodyHide(r);
        for (int k = 0; k < 2; k++) HandShow(r, k, false);
        DrawFlat(slot, r, h, s);
    } else {
        for (uint32_t v = 0; v < 2; v++) FlatShow(r, v, 0);
        if (s.flags & Hidden) { BodyHide(r); for (int k = 0; k < 2; k++) HandShow(r, k, false); }
        else Pose_(slot, r, h, s);
    }
    Call(kUseHeap, heaps, was);
}
void Pose_(int slot, Drawn& r, const Here_& h, const Pose& s) {
    const uint32_t m = r.model;
    // his requests, as his own update made them: one not seen yet is asked again here (from the pose's playing one when
    // the request itself fell between two poses)
    for (uint32_t k = 0; k < 2; k++) {
        const uint32_t e = m + 0x3C + k * 0x20;
        wr32(e + 0x1C, 0);
        wr16(e + 0x14, kNotAsked);
        if (r.starts[k] == s.starts[k]) continue;
        const uint16_t want = s.asked[k] != kNotAsked ? s.asked[k] : s.playing[k];
        r.starts[k] = s.starts[k];
        wr16(e + 0x14, want);
        g_mem[e + 5] = 1;
        g_mem[e + 6] = s.blend[k] != 0;
        wr32(e + 8, s.blend[k]);
        if (Trace() && k == 0) std::fprintf(stderr, "[coop] drawn animation %u (start %u) for slot %d\n", want, s.starts[k], slot);
    }
    Call(kBodyOpaque, m);
    const uint32_t ta = rd32(m + 0x18), ts = Heap(ta) ? rd32(ta + 0x14) : 0;
    if (!r.tunic && Heap(ts)) {
        if (r.tunic_wait) r.tunic_wait--;
        else { r.tunic = MakeTunic(slot, ts); r.tunic_wait = 30; }
    }
    // in the order his update keeps a Link: tunic, sword, shield, gloves, boots, then placed
    const float tunic = s.tunic;
    CallS(kBodyTunic, m, 0, 0, 0, &tunic, nullptr);
    Call(kBodySword, m, s.sword, s.sword_out);
    Call(kBodyShield, m, s.shield_out, s.shield);
    Call(kBodyGloves, m, s.gloves);
    Call(kBodyBoots, m, s.boots);
    g_mem[m + 0xCA] = s.look;   // where he looks
    g_mem[m + 0xCD] = s.look_now;
    if (s.look) {
        std::memcpy(g_mem + m + 0xD0, s.look_at, 12);
        std::memcpy(g_mem + m + 0x11C, s.look_speed, 8);
        wr32(m + 0x124, s.heading);
        g_mem[m + 0xCB] = 1;
    }
    const uint32_t players[2] = {rd32(m + 0x4C), rd32(m + 0x6C)};
    for (int k = 0; k < 2; k++) if (Playing(players[k], s.clip[k])) SetClipFrame(players[k], s.clip[k].frame);   // (the placing plays them from there)
    const uint32_t one = kWork + 0x80, pos = kWork + 0x90, zero = kWork + 0xA0;   // (scale 1, his place, a word at 0)
    for (uint32_t i = 0; i < 3; i++) { PutF(one + i * 4, 1.f); PutF(pos + i * 4, s.pos[i]); }
    wr32(zero, 0);
    CallS(kBodyPlace, m, one, s.heading, pos, nullptr, &zero);
    if (const uint32_t root = rd32(m + 0x10); Heap(root)) {   // the transform his own model ended with, his jumps and falls in it
        std::memcpy(g_mem + root + 0x80, s.matrix, 48);
        std::memcpy(g_mem + root + 0x74, s.scale, 12);
        wr32(root + 0x164, rd32(root + 0x164) | 0x40000000u);
    }
    Call(kBodyCalc, m);
    if (r.shown != 1) { Call(kBodyShow, m, 1); r.shown = 1; }
    for (int k = 0; k < 2; k++) HandDraw(r, k, h, s.hand[k]);
}

// ---- the things in and from his hands ----
// What his items make that flies, falls or stands apart from him, by the game's names for those actors' profiles; and what he
// carries (his +0x620: a pot, a rock, a bush, a cucco...) and threw.
constexpr const char* kMade[] = {"ObjArrow", "ObjFlatLightArrow", "ObjBombS", "ObjBombL", "ObjBombIce", "ObjBoomerang", "ObjBoomerangRental",
    "ObjBoomerangHypha", "ObjHookShot", "ObjTornade", "ObjFireBall", "ObjFirePillar", "ObjSandRod", "ObjSandPillar", "ObjSandNeedle", "ObjIceRod",
    "ObjIceBlock", "ObjIceFloor", "ObjIcicle", "ObjIceFloating", "ObjSwordBeam"};
const char* ProfileName(uint32_t profile) {
    const uint32_t t = rd32(profile + 0x10);
    return t >= 0x00100000u && k_region_state(t) && k_region_state(t + 31) ? reinterpret_cast<const char*>(g_mem + t) : "";
}
bool ProfileOk(uint32_t p) { return p >= 0x00100000u && !(p & 3) && k_region_state(p) != 0; }
int KindOf(uint32_t actor) { const uint32_t p = rd32(actor + AProfile); return ProfileOk(p) ? static_cast<int>(rd32(p + 8) & 0xFFFF) : -1; }
bool Made(uint32_t actor) {   // one of what his items make (the names looked at once for each kind)
    static int8_t known[0x280];
    const int kind = KindOf(actor);
    if (kind < 0 || kind >= 0x280) return false;
    if (!known[kind]) {
        const char* n = ProfileName(rd32(actor + AProfile));
        known[kind] = std::any_of(std::begin(kMade), std::end(kMade), [&](const char* m) { return !std::strcmp(n, m); }) ? 1 : -1;
    }
    return known[kind] > 0;
}
bool Flies(uint32_t actor) {   // (what enemies make too: his only when it started out right at him)
    const char* n = ProfileName(rd32(actor + AProfile));
    return !std::strcmp(n, "ObjArrow") || !std::strncmp(n, "ObjBoomerang", 12) || !std::strcmp(n, "ObjFlatLightArrow") || !std::strncmp(n, "ObjBomb", 7);
}
void TakeTransform(Thing& t, uint32_t m) {
    const float* x = reinterpret_cast<const float*>(g_mem + m + 0x80);
    for (int i = 0, k = 0; i < 12; i++) {
        float v;
        std::memcpy(&v, x + i, 4);
        if (i % 4 == 3) t.pos[i / 4] = v;
        else t.turn[k++] = static_cast<int16_t>(std::lround(std::clamp(v, -15.9f, 15.9f) * 2048.f));
    }
    for (uint32_t i = 0; i < 3; i++) t.scale[i] = static_cast<int16_t>(std::lround(std::clamp(F(m + 0x74 + i * 4), 0.f, 31.f) * 1024.f));
    const uint32_t count = std::clamp(rd32(m + 0x5C), 1u, 8u);
    unsigned on = 0;
    for (uint32_t i = 0; i < count; i++) on |= PartShows(m, i) ? 1u << i : 0u;
    t.parts = on == (1u << count) - 1 ? 0 : static_cast<uint8_t>(on);
}
uint32_t ModelOf(uint32_t actor) {   // its model: where the game's helper keeps it (+0x34C), else the first of its words that is one listed
    const uint32_t m = rd32(actor + AModel);
    if (AModelOf(m)) return m;
    for (uint32_t o = 0x300; o < 0x800; o += 4) { const uint32_t x = rd32(actor + o); if (AModelOf(x) && g_mem[x + 0x30] == 1) return x; }
    return 0;
}
struct Judged { uint32_t actor, handle; uint16_t serial; bool his; uint32_t seen; };   // actors already judged his or not
std::vector<Judged> judged;
std::vector<uint32_t> carried;   // handles he has carried (thrown ones are still his)
uint16_t next_serial;
bool AddThing(Thing* out, int& n, uint32_t m, uint8_t hand, uint16_t kind, uint16_t serial) {
    if (n >= kThings || !AModelOf(m) || g_mem[m + 0x30] != 1) return false;
    Thing t{};
    t.name = Hash(ResourceName(rd32(m + 0x50)));
    if (!t.name) return false;
    t.hand = hand; t.kind = kind; t.serial = serial;
    TakeTransform(t, m);
    out[n++] = t;
    return true;
}
int TakeThings(const Here_& h, Thing* out) {
    static uint32_t scan;
    scan++;
    int n = 0;
    for (uint8_t i = 1; i < kHands && n < 6; i++)   // in his hands (the sword and shield are drawn with him)
        if (i != kHandShield) { const uint32_t holder = rd32(h.link + LHands + i * 4); if (Heap(holder)) AddThing(out, n, rd32(holder + 4), i, 0, 0); }
    const uint32_t world = rd32(kWorld);
    if (!Heap(world)) return n;
    const uint32_t first = rd32(world + kActorList + 4), end = rd32(world + kActorList + 0xC), carry = rd32(h.link + LCarry);
    if (!Heap(first) || end <= first || end - first > 0x4000) return n;
    if (carry && std::find(carried.begin(), carried.end(), carry) == carried.end()) { carried.push_back(carry); if (carried.size() > 8) carried.erase(carried.begin()); }
    float link_at[3];
    std::memcpy(link_at, g_mem + h.link + LPlace, 12);
    uint16_t hook = 0;   // (its kind)
    for (uint32_t slot = first; slot < end && n < kThings; slot += 4) {
        const uint32_t a = rd32(slot);
        if (!Heap(a) || g_mem[a + AGone]) continue;
        const uint32_t handle = rd32(a + LHandle);
        if (!handle) continue;
        const bool held = std::find(carried.begin(), carried.end(), handle) != carried.end();
        if (!held && !Made(a)) continue;
        auto it = std::find_if(judged.begin(), judged.end(), [&](const Judged& j) { return j.actor == a && j.handle == handle; });
        if (it == judged.end()) {   // new: his when it started out near him (enemies shoot and drop bombs elsewhere)
            float from[3];
            std::memcpy(from, g_mem + a + 8, 12);
            const float dx = from[0] - link_at[0], dz = from[2] - link_at[2], d = dx * dx + dz * dz, reach = Flies(a) ? 3.f : 15.f;
            if (!++next_serial) next_serial = 1;
            judged.push_back({a, handle, next_serial, Made(a) && std::isfinite(d) && d < reach * reach, scan});
            it = judged.end() - 1;
        }
        it->seen = scan;
        if (!it->his && !held) continue;
        const int kind = KindOf(a);
        if (AddThing(out, n, ModelOf(a), 0, static_cast<uint16_t>(kind), it->serial) && !std::strcmp(ProfileName(rd32(a + AProfile)), "ObjHookShot")) hook = static_cast<uint16_t>(kind);
    }
    judged.erase(std::remove_if(judged.begin(), judged.end(), [&](const Judged& j) { return scan - j.seen > 30; }), judged.end());
    if (hook) {   // his hookshot's chain: the scene's links of it while its head is out (as the hook's own, by its kind)
        const uint32_t scene = rd32(kRenderer), head = Heap(scene) ? scene + 0x50 : 0;
        uint16_t i = 0;
        for (uint32_t node = head ? rd32(head + 4) : 0, guard = 0; node && node != head && guard < 4000 && Heap(node) && n < kThings; node = rd32(node + 4), guard++)
            if (AModelOf(node - 0x10) && !std::strcmp(ResourceName(rd32(node - 0x10 + 0x50)), "Chain")) AddThing(out, n, node - 0x10, 0, hook, static_cast<uint16_t>(0x8000u | i++));
    }
    return n;
}
void SendThings(const Here_& h, const Pose& s, uint32_t frame) {
    static int empty = 99;   // (nothing more: said a few times, then no more messages)
    Things m;
    m.kind = KindThings;
    m.frame = frame;
    m.course = s.course;
    m.stage = s.stage;
    const int n = s.flags & Painted ? 0 : TakeThings(h, m.thing);
    m.count = static_cast<uint8_t>(n);
    empty = n ? 0 : empty + 1;
    if (empty > 6) return;
    if (Trace()) {
        static std::string last;
        std::string now;
        char t[24];
        for (int i = 0; i < n; i++) { std::snprintf(t, sizeof t, " %08x%s", m.thing[i].name, m.thing[i].kind ? "*" : ""); now += t; }
        if (now != last) std::fprintf(stderr, "[coop] sent things:%s\n", now.empty() ? " none" : now.c_str());
        last = now;
    }
    CoopNet::Send(&m, kThingsHead + n * static_cast<int>(sizeof(Thing)));
}
std::deque<Things> things_came[CoopNet::kPlayers];
void ThingsCame(int p, const std::vector<uint8_t>& raw) {
    Things m{};
    if (raw.size() < static_cast<size_t>(kThingsHead) || raw.size() > sizeof m) return;
    std::memcpy(&m, raw.data(), raw.size());
    if (m.count > kThings || raw.size() != kThingsHead + m.count * sizeof(Thing)) return;
    for (int i = 0; i < m.count; i++) {
        const Thing& t = m.thing[i];
        if (!t.name || t.hand >= kHands || (t.hand && t.kind) || !Real(t.pos, 3, 1e5f)) return;
    }
    auto& q = things_came[p];
    if (!q.empty() && static_cast<int32_t>(m.frame - q.back().frame) <= 0) { if (q.back().frame - m.frame > 600u) q.clear(); else return; }
    q.push_back(m);
    while (q.size() > 60) q.pop_front();
}
// The model resource of that name loaded in this game: where Link's own hands have it, among the resources the game loaded for
// an actor of that kind (its profile's groups, as 0x5330BC looks in them), or one the scene draws (0: none here)
bool Named(uint32_t res, uint32_t name) {
    if (!Heap(res) || Hash(ResourceName(res)) != name) return false;
    const uint32_t raw = rd32(res + 8);
    return g_mem[raw] == 0 || g_mem[raw] == 2;
}
// The models its archive has with a resource (the hookshot's: Shooter, Hook and Chain), seen 2026-12-18: the resource's +4
// leads to the archive's tables, one of them a list (its end at +4, its entries from +0x10) with the resource in it
uint32_t Sibling(uint32_t res, uint32_t name) {
    const uint32_t tables = rd32(res + 4);
    for (uint32_t o = 0; Heap(tables) && o < 0x100; o += 4) {
        const uint32_t list = rd32(tables + o), end = Heap(list) ? rd32(list + 4) : 0;
        if (!Heap(list) || end < list + 0x14 || end > list + 0x10 + 0x80 || (end & 3)) continue;
        bool has = false;
        for (uint32_t e = list + 0x10; e < end; e += 4) has |= rd32(e) == res;
        if (!has) continue;
        for (uint32_t e = list + 0x10; e < end; e += 4) if (Named(rd32(e), name)) return rd32(e);
    }
    return 0;
}
uint32_t InHands(const Here_& h, uint32_t name) {   // what Link's hands hold, and their archives' other models
    uint32_t sibling = 0;
    for (int i = 0; i < kHands; i++) {
        const uint32_t holder = rd32(h.link + LHands + i * 4), m = Heap(holder) ? rd32(holder + 4) : 0;
        if (!Heap(m) || rd32(m) != kModelVt) continue;
        const uint32_t res = rd32(m + 0x50);
        if (Named(res, name)) return res;
        if (!sibling) sibling = Sibling(res, name);
    }
    return sibling;
}
uint32_t InProfile(int kind, uint32_t name) {
    if (kind < 0 || kind >= 0x280) return 0;
    const uint32_t p = rd32(kProfiles + static_cast<uint32_t>(kind) * 4);
    if (!ProfileOk(p) || static_cast<int>(rd32(p + 8) & 0xFFFF) != kind) return 0;
    for (uint32_t g = 0; g < 8; g++) {
        const uint32_t group = rd32(p + 0x1C8 + g * 4);
        if (!Heap(group)) continue;
        const uint32_t count = rd32(group + 0xC8), table = rd32(group + 0xD0);
        if (!Heap(table) || count > 16) continue;
        for (uint32_t i = 0; i < count; i++) if (Named(rd32(table + i * 4), name)) return rd32(table + i * 4);
    }
    return 0;
}
uint32_t InScene(uint32_t name) {
    const uint32_t scene = rd32(kRenderer), head = Heap(scene) ? scene + 0x50 : 0;
    for (uint32_t node = head ? rd32(head + 4) : 0, guard = 0; node && node != head && guard < 4000 && Heap(node); node = rd32(node + 4), guard++)
        if (AModelOf(node - 0x10) && Named(rd32(node - 0x10 + 0x50), name)) return rd32(node - 0x10 + 0x50);
    return 0;
}
uint32_t Resource(const Here_& h, const Thing& t) {
    struct Known { uint32_t link, res, name; int kind; };
    static std::vector<Known> known;   // (found in this area already; checked again each time: Named)
    for (auto it = known.begin(); it != known.end();) {
        if (it->link != h.link) { it = known.erase(it); continue; }
        if (it->name == t.name && it->kind == t.kind) { if (Named(it->res, t.name)) return it->res; it = known.erase(it); continue; }
        ++it;
    }
    uint32_t res = InHands(h, t.name);
    if (!res && t.kind) res = InProfile(t.kind, t.name);
    if (!res) res = InScene(t.name);
    if (res) known.push_back({h.link, res, t.name, t.kind});
    return res;
}
void PieceShow(Piece& r, uint32_t parts) {   // parts: which show (0: hidden)
    if (!r.model || (parts ? r.shown && r.parts == parts : !r.shown)) return;
    ShowModel(r.model, parts, r.shown ? r.parts : 0);
    r.shown = parts != 0;
    r.parts = parts;
}
void ThingsHide(int slot) {
    for (int i = 0; i < kPieces; i++) { Piece r = GetPiece(slot, i); if (r.model && r.shown) { PieceShow(r, 0); SetPiece(slot, i, r); } }
}
void DrawThings(int slot, Drawn& s, const Here_& h, int player, double play) {
    auto& q = things_came[player];
    while (q.size() > 1 && q[1].frame <= play) q.pop_front();
    bool used[kPieces] = {};
    if (s.things_wait) s.things_wait--;
    const Things* a = q.empty() ? nullptr : &q.front();
    if (a && (a->course != h.course || a->stage != h.stage || (a->frame > play + 2 && q.size() == 1) || play - a->frame > 60.0)) a = nullptr;
    const Things* b = a && q.size() > 1 && q[1].course == a->course && q[1].stage == a->stage ? &q[1] : nullptr;
    const float t = b && b->frame > a->frame ? std::clamp(static_cast<float>((play - a->frame) / (b->frame - a->frame)), 0.f, 1.f) : 0.f;
    for (int n = 0; a && n < a->count; n++) {
        const Thing& x = a->thing[n];
        const uint32_t res = Resource(h, x);
        if (!res) {
            static std::vector<uint32_t> told;
            if (std::find(told.begin(), told.end(), x.name) == told.end() && told.size() < 20) { told.push_back(x.name); std::fprintf(stderr, "[coop] a thing (%08x) is not loaded in this area here: another player's is not drawn\n", x.name); }
            continue;
        }
        const uint32_t key = x.name ^ (static_cast<uint32_t>(x.hand) << 24) ^ x.kind;
        int at_ = -1, empty = -1, spare = -1;
        for (int i = 0; i < kPieces && at_ < 0; i++) {
            const Piece r = GetPiece(slot, i);
            if (!r.model) { if (empty < 0) empty = i; }
            else if (!used[i] && r.key == key && r.resource == res) at_ = i;
            else if (!used[i]) spare = i;
        }
        if (at_ < 0) {
            if (s.things_wait) continue;
            if (empty < 0 && spare >= 0) {   // no place left: a model not used now goes
                Piece r = GetPiece(slot, spare);
                PieceShow(r, 0);
                Call(kModelEnd, r.model);
                Unhook(r.model);
                InHeap(s.heap, kHeapGive, s.heap, r.model);
                SetPiece(slot, spare, Piece());
                empty = spare;
            }
            if (empty < 0) continue;
            Piece r{};
            r.model = NewModel(res, s.heap, kNoText);
            if (!r.model) { s.things_wait = 120; if (s.fails++ < 5) std::fprintf(stderr, "[coop] %s could not be made (%u KB left)\n", ResourceName(res), RoomIn(s.heap) / 1024); continue; }
            r.key = key;
            r.resource = res;
            r.count = std::clamp(rd32(r.model + 0x5C), 1u, 8u);
            SetPiece(slot, empty, r);
            at_ = empty;
            if (Trace()) std::fprintf(stderr, "[coop] %s made for slot %d (%u KB left)\n", ResourceName(res), slot, RoomIn(s.heap) / 1024);
        }
        used[at_] = true;
        Piece r = GetPiece(slot, at_);
        const Thing* y = nullptr;   // the same one in the next message: on the way to it
        for (int i = 0; b && i < b->count && !y; i++) {
            const Thing& c = b->thing[i];
            if (c.hand != x.hand || c.name != x.name || c.kind != x.kind || c.serial != x.serial) continue;
            const float dx = c.pos[0] - x.pos[0], dy = c.pos[1] - x.pos[1], dz = c.pos[2] - x.pos[2];
            if (dx * dx + dy * dy + dz * dz < 25.f) y = &c;
        }
        float matrix[12], scale[3];
        for (uint32_t i = 0, k = 0; i < 12; i++) {
            const bool place = i % 4 == 3;
            float v = place ? x.pos[i / 4] : x.turn[k] / 2048.f;
            if (y) v += ((place ? y->pos[i / 4] : y->turn[k] / 2048.f) - v) * t;
            if (!place) k++;
            matrix[i] = v;
        }
        for (uint32_t i = 0; i < 3; i++) scale[i] = x.scale[i] / 1024.f;
        PlaceModel(r.model, matrix, scale);
        PieceShow(r, x.parts ? x.parts & ((1u << r.count) - 1) : (1u << r.count) - 1);
        SetPiece(slot, at_, r);
    }
    for (int i = 0; i < kPieces; i++) { if (used[i]) continue; Piece r = GetPiece(slot, i); if (r.model && r.shown) { PieceShow(r, 0); SetPiece(slot, i, r); } }
}

// ---- the sounds he and his things make ----
// Caught as the game starts one (0x19A014) on his actor or one of his things, told by name, and played in the others' games
// at that place (0x14DBF4) as his pose reaches that frame. Each goes out in a few messages, numbered, so a lost one does not
// lose it. His own are named SE_PL_ (and his voice SE_PV_); what he picks up (..._GET) and his low-health alarm are his alone.
struct Noise { uint16_t id; uint32_t frame; float pos[3]; std::string name; int said = 0; };
std::deque<Noise> noises_mine, noises_came[CoopNet::kPlayers];
uint16_t noise_id, noise_last[CoopNet::kPlayers];
bool noise_known[CoopNet::kPlayers], replaying = false;
bool Plain(const std::string& n) {
    if (n.size() < 4 || n.size() > 48 || n.compare(0, 3, "SE_")) return false;
    for (const char c : n) if (!std::isalnum(static_cast<unsigned char>(c)) && c != '_') return false;
    return true;
}
bool Shared(const std::string& n, bool link) {
    if (!Plain(n) || n.find("_GET") != std::string::npos || n.find("ALERT") != std::string::npos) return false;
    return !link || !n.compare(0, 6, "SE_PL_") || !n.compare(0, 6, "SE_PV_");
}
uint32_t ActorOf(uint32_t handle) {   // as 0x52FBA0 finds it
    const uint32_t world = rd32(kWorld), first = Heap(world) ? rd32(world + kActorList + 4) : 0;
    if (!handle || !Heap(first)) return 0;
    const uint32_t slot = first + (handle >> 22) * 4;
    if (slot >= rd32(world + kActorList + 0xC)) return 0;
    const uint32_t actor = rd32(slot);
    return Heap(actor) && !g_mem[actor + AGone] && rd32(actor + LHandle) == handle ? actor : 0;
}
void SoundHook(CPU* c) {
    if (replaying || !CoopNet::OthersHere()) return;
    const uint32_t sound = c->r[0], str = c->r[1];
    if (!Heap(sound) || (str & 3) || !Readable(str)) return;
    const uint32_t actor = ActorOf(rd32(sound + 0x38)), text = rd32(str + 4);
    const Here_ h = Here();
    if (!actor || !h.ok || !Readable(text) || !Readable(text + 48)) return;
    const bool link = actor == h.link;
    if (!link) {
        const auto it = std::find_if(judged.begin(), judged.end(), [&](const Judged& j) { return j.actor == actor && j.his; });
        if (it == judged.end() && std::find(carried.begin(), carried.end(), rd32(actor + LHandle)) == carried.end()) return;
    }
    const char* t = reinterpret_cast<const char*>(g_mem + text);
    Noise e;
    e.name.assign(t, strnlen(t, 49));
    if (!Shared(e.name, link)) return;
    const uint32_t in = rd32(sound + 0x14);
    std::memcpy(e.pos, g_mem + (Heap(in) ? in + 0x6C : actor + LPlace), 12);
    if (!Real(e.pos, 3, 1e5f)) return;
    e.id = ++noise_id;
    e.frame = frame_no.load(std::memory_order_relaxed);
    if (Trace()) std::fprintf(stderr, "[coop] sent sound %s (%u)\n", e.name.c_str(), e.id);
    noises_mine.push_back(e);
    while (noises_mine.size() > 16) noises_mine.pop_front();
}
void SendNoises(const Here_& h, uint32_t frame) {
    while (!noises_mine.empty() && (noises_mine.front().said >= 4 || frame - noises_mine.front().frame > 60)) noises_mine.pop_front();
    if (noises_mine.empty()) return;
    std::vector<uint8_t> m{KindSounds, static_cast<uint8_t>(h.course), static_cast<uint8_t>(h.stage), 0};
    const auto put = [&](const void* d, size_t n) { const auto* p = static_cast<const uint8_t*>(d); m.insert(m.end(), p, p + n); };
    for (Noise& e : noises_mine) {
        if (m.size() + 19 + e.name.size() > 1000) break;
        put(&e.id, 2); put(&e.frame, 4); put(e.pos, 12);
        m.push_back(static_cast<uint8_t>(e.name.size()));
        put(e.name.data(), e.name.size());
        m[3]++;
        e.said++;
    }
    CoopNet::Send(m.data(), static_cast<int>(m.size()));
}
void NoisesCame(int p, const std::vector<uint8_t>& m) {
    if (m.size() < 4) return;
    size_t o = 4;
    for (int i = 0; i < m[3]; i++) {
        Noise e;
        if (o + 19 > m.size()) return;
        std::memcpy(&e.id, &m[o], 2); std::memcpy(&e.frame, &m[o + 2], 4); std::memcpy(e.pos, &m[o + 6], 12);
        const size_t n = m[o + 18];
        if (o + 19 + n > m.size()) return;
        e.name.assign(reinterpret_cast<const char*>(&m[o + 19]), n);
        o += 19 + n;
        if (noise_known[p] && static_cast<int16_t>(e.id - noise_last[p]) <= 0 && static_cast<int16_t>(e.id - noise_last[p]) > -200) continue;   // (had)
        noise_known[p] = true;
        noise_last[p] = e.id;
        if (!Shared(e.name, false) || !Real(e.pos, 3, 1e5f)) continue;
        e.said = m[1] << 8 | m[2];   // (the area it was in)
        noises_came[p].push_back(e);
        while (noises_came[p].size() > 24) noises_came[p].pop_front();
    }
}
void PlayNoises(const Here_& h, int p, double play) {
    auto& q = noises_came[p];
    for (int n = 0; !q.empty() && n < 6; n++) {
        const Noise& e = q.front();
        if (e.frame > play + .5 && e.frame - play < 60.0) break;
        if (e.said == (h.course << 8 | static_cast<int>(h.stage & 255)) && play - e.frame < 30.0) {
            const uint32_t s = kWork + 0x140, pos = kWork + 0x150, text = kWork + 0x160;
            wr32(s, kTextVt);
            wr32(s + 4, text);
            std::memcpy(g_mem + pos, e.pos, 12);
            std::memcpy(g_mem + text, e.name.c_str(), e.name.size() + 1);
            replaying = true;
            Call(kSoundPlay, h.link, s, pos, 0);
            replaying = false;
            if (Trace()) std::fprintf(stderr, "[coop] played sound %s (%u)\n", e.name.c_str(), e.id);
        }
        q.pop_front();
    }
}

// PWR_COOP_WALL=1 (a look at how the game keeps a merged Link): his place, the merging and its wall part's words as they change
void WallLook(const Here_& h) {
    static const bool on = std::getenv("PWR_COOP_WALL") != nullptr;
    static uint32_t n;
    static const bool always = on && *std::getenv("PWR_COOP_WALL") == '2';
    if (!on || (!always && g_mem[h.link + LPainted] != 1) || n++ % 40) return;
    const uint32_t merging = rd32(h.link + LMerging), wall = WallPart(h.link);
    std::fprintf(stderr, "[wall] link %08x at %.3f %.3f %.3f heading %08x, merging %08x, wall part %08x\n", h.link, F(h.link + LPlace), F(h.link + LPlace + 4), F(h.link + LPlace + 8), rd32(h.link + LHeading), merging, wall);
    const auto dump = [](const char* what, uint32_t a, uint32_t words) {
        for (uint32_t i = 0; i < words; i += 8) {
            std::fprintf(stderr, "[wall] %s +%03x:", what, i * 4);
            for (uint32_t k = i; k < i + 8 && k < words; k++) { const uint32_t v = rd32(a + k * 4); const float f = F(a + k * 4); if (std::isfinite(f) && std::fabs(f) > 1e-4f && std::fabs(f) < 1e5f) std::fprintf(stderr, " %.4f", f); else std::fprintf(stderr, " %08x", v); }
            std::fputc('\n', stderr);
        }
    };
    if (!wall) return;
    dump("wall", wall, 48);
    const uint32_t side = rd32(wall + 0x24), flat = side < 2 ? rd32(wall + 0x28 + side * 0x28) : 0;
    if (AModelOf(flat)) { std::fprintf(stderr, "[wall] flat model %08x: %s, listed %u, %u parts\n", flat, ResourceName(rd32(flat + 0x50)), g_mem[flat + 0x30], rd32(flat + 0x5C)); dump("flat", flat + 0x74, 16); }
}

// ---- for the screen (the overlay's thread) ----
struct Seen { bool here = false, in_play = false, painted = false, paused = false; int course = 0; uint32_t stage = 0; float pos[3]{}; int health = 0, most = 0; unsigned color = 0; };
std::mutex seen_lock;
Seen seen[CoopNet::kPlayers];
Here_ seen_here;                 // this player's, as last drawn

std::atomic<double> hook_at{0.0};   // when the game last updated Link
Pose last_sent{};                   // (sent_lock)
std::mutex sent_lock;
bool installed = false;

unsigned TunicColor(const Pose& s) {   // for his name
    constexpr unsigned own[3] = {0x1F8A1C, 0x1A5FE0, 0xD3203C};
    return s.tunic_rgb ? s.tunic_rgb & 0xFFFFFF : own[s.tunic];
}

void CalcHook(CPU*) { frame_no.fetch_add(1, std::memory_order_relaxed); }
void ModelHook(CPU* c) {
    const bool on = CoopNet::Active();
    if (!on && !AnyBlock() && !Share::On()) return;
    const uint32_t frame = frame_no.load(std::memory_order_relaxed);
    static uint32_t done = ~0u;
    const Here_ h = Here();
    if (done == frame || !h.ok || c->r[0] != h.link) return;   // (once a frame)
    done = frame;
    at = *c;
    hook_at.store(Now(), std::memory_order_relaxed);
    WallLook(h);
    {
        const CoopNet::Status st = CoopNet::GetStatus();
        if (!h.leaving) Share::Frame({h.link, h.course, h.stage}, on && st.phase == CoopNet::InRoom, st.self, frame);
    }
    if (on) {
        Pose s{};
        if (TakePose(h, s)) {
            s.kind = KindPose;
            s.frame = frame;
            std::lock_guard<std::mutex> g(sent_lock);
            const bool asked = s.asked[0] != kNotAsked || s.asked[1] != kNotAsked;
            last_sent = s;
            if ((frame & 1) || asked) {   // (every other frame; a frame with a request always)
                CoopNet::Send(&s, sizeof s);
                SendThings(h, s, frame);
                SendNoises(h, frame);
            }
        }
    }
    if (!MakeBlock()) return;
    const double began = Now();
    static double busy;
    static int frames;
    const CoopNet::Status st = CoopNet::GetStatus();
    const bool room = on && st.phase == CoopNet::InRoom;
    bool used[kSlots] = {};
    Seen now[CoopNet::kPlayers];
    static double told;
    const bool tell = Trace() && Now() - told >= 1.0;
    if (tell) {
        told = Now();
        if (frames) std::fprintf(stderr, "[coop] the others took %.0f us a frame\n", busy / frames * 1e6);
        busy = frames = 0;
    }
    for (int p = 0; p < CoopNet::kPlayers; p++) {
        Remote& o = remotes[p];
        if (!room || p == st.self || !st.players[p].here) { o.Clear(); things_came[p].clear(); noises_came[p].clear(); Share::Gone(p); Foes::Gone(p); Objects::Gone(p); continue; }
        std::vector<uint8_t> raw;
        while (CoopNet::Take(p, raw)) {
            Pose s;
            if (raw.empty()) continue;
            if (raw[0] == KindThings) { ThingsCame(p, raw); continue; }
            if (raw[0] == KindSounds) { NoisesCame(p, raw); continue; }
            if (raw[0] == Objects::KindObjects) { if (Share::With(p) == 1) Objects::Came(p, raw); continue; }
            if (raw[0] >= Foes::KindPoses) { if (Share::With(p) == 1) Foes::Came(p, raw); continue; }
            if (raw[0] >= Share::KindFlags) { Share::Came(p, raw); continue; }
            if (raw[0] != KindPose || raw.size() != sizeof s) continue;
            std::memcpy(&s, raw.data(), sizeof s);
            if (Sound(s)) o.Came(s, frame);
        }
        const bool any = o.Advance();
        now[p].here = true;
        if (!any) continue;
        const Pose& s = o.now;
        now[p].in_play = s.flags & InPlay; now[p].painted = s.flags & Painted; now[p].paused = s.flags & Paused;
        now[p].course = s.course; now[p].stage = s.stage; now[p].health = s.health; now[p].most = s.health_most; now[p].color = TunicColor(s);
        std::memcpy(now[p].pos, s.pos, 12);
        const int i = SlotOf(p, st.self);
        P::coop_tunic[i] = s.tunic_rgb;
        P::coop_cap[i] = s.cap_rgb;
        const bool draw = (s.flags & InPlay) && s.course == h.course && s.stage == h.stage && !h.leaving;
        if (tell) std::fprintf(stderr, "[coop] %s: frame %u (shown %.1f, %.1f behind), area %d/%u, at %.2f %.2f %.2f, animations %u %u, flags %u%s\n", st.players[p].name.c_str(),
                               o.came.back().frame, o.play, o.slack, s.course, s.stage, s.pos[0], s.pos[1], s.pos[2], s.playing[0], s.playing[1], s.flags, draw ? ", drawn" : "");
        if (!draw || i < 0 || i >= kSlots) continue;
        used[i] = true;
        Drawn r = GetDrawn(i);
        if (r.heap && !Beside(r, h)) End(i, r);
        DrawLink(i, r, h, s);
        if (r.heap) {
            const uint32_t heaps = rd32(kHeaps), was = Call(kUseHeap, heaps, r.heap);
            DrawThings(i, r, h, p, o.play);
            Call(kUseHeap, heaps, was);
        }
        PlayNoises(h, p, o.play);
        SetDrawn(i, r);
    }
    for (int i = 0; i < kSlots; i++) {
        if (used[i]) continue;
        Drawn r = GetDrawn(i);
        if (!r.heap) continue;
        if (!room || h.leaving || !Beside(r, h)) End(i, r);   // (nobody to draw him for, or his area is going)
        else Hide(i, r);
        SetDrawn(i, r);
    }
    {   // the enemies, with those in this area who share progress
        Foes::Other near_[CoopNet::kPlayers];
        for (int p = 0; p < CoopNet::kPlayers; p++) {
            near_[p].here = now[p].here && now[p].in_play && !now[p].paused && now[p].course == h.course && now[p].stage == h.stage && Share::With(p) == 1;
            std::memcpy(near_[p].pos, now[p].pos, 12);
        }
        float me[3];
        std::memcpy(me, g_mem + h.link + LPlace, 12);
        if (!h.leaving) Objects::Frame({h.link, h.course, h.stage}, room && Share::On(), st.self, frame);
        if (!h.leaving) Foes::Frame({h.link, h.course, h.stage}, room && Share::On() && P::coop_enemies, st.self, me, g_mem[h.link + LHealth] != 0, near_, frame);
    }
    busy += Now() - began;
    frames++;
    std::lock_guard<std::mutex> g(seen_lock);
    for (int p = 0; p < CoopNet::kPlayers; p++) seen[p] = now[p];
    seen_here = h;
}

}  // namespace

// neighbours.cpp, at the start of each of the game's frames, on its thread: the others' Links go before the area they are drawn in does
// (a scene change under way), or with the Link they were made beside
extern "C" void albw_coop_frame(CPU* c) {
    if (!installed || !BlockThere()) return;
    const Here_ h = Here();
    for (int i = 0; i < kSlots; i++) {
        Drawn r = GetDrawn(i);
        if (!r.heap || (h.ok && !h.leaving && Beside(r, h))) continue;
        at = *c;
        End(i, r);
        SetDrawn(i, r);
    }
}

// main.c, each of its ticks: the room asked for by the test switches; and while the game does not update Link (a menu, a
// loading, the title), what the others are told
extern "C" void albw_coop_tick(void) {
    static bool first = true;
    static double said;
    const double now = Now();
    if (first) {
        first = false;
        const char *host = std::getenv("PWR_COOP_HOST"), *join = std::getenv("PWR_COOP_JOIN"), *file = std::getenv("PWR_COOP_JOIN_FILE");
        if (file && !*file) file = nullptr;
        if (host && !*host) host = nullptr;   // (a test script's empty switch: off)
        if (host || join || file) {
            CoopNet::Settings s;
            if (const char* e = std::getenv("PWR_COOP_MODE")) s.mode = std::atoi(e);
            if (const char* e = std::getenv("PWR_COOP_NAME")) s.name = e;
            char b[64] = "";
            for (int i = 0; file && i < 600 && !b[0]; i++) {   // (written by the copy that hosts)
                if (std::FILE* f = std::fopen(file, "r")) { if (!std::fgets(b, sizeof b, f)) b[0] = 0; std::fclose(f); }
                if (!b[0]) std::this_thread::sleep_for(std::chrono::milliseconds(50));
            }
            if (std::getenv("PWR_COOP_PUBLIC")) s.listed = true;
            if (host) CoopNet::Host(s);
            else if (std::getenv("PWR_COOP_ANY")) CoopNet::JoinAny(s);
            else CoopNet::Join(s, file ? b : join);
        }
    }
    if (!CoopNet::Active() || now - hook_at.load(std::memory_order_relaxed) < .25 || now - said < .5) return;
    said = now;
    const Here_ h = Here();
    std::lock_guard<std::mutex> g(sent_lock);
    Pose s = last_sent;
    s.kind = KindPose;
    if (!s.frame) s.frame = 1;
    s.asked[0] = s.asked[1] = kNotAsked;
    if (h.ok && !h.leaving && (s.flags & InPlay) && s.course == h.course && s.stage == h.stage) s.flags |= Paused;
    else s.flags = 0;
    CoopNet::Send(&s, sizeof s);
}

extern "C" void albw_coop_install(void) {
    for (const uint32_t pc : kRoutines)
        if (!pc || !rt_has_code(pc)) { std::fprintf(stderr, "[coop] the game's code is not where online co-op expects it (%06X): the others' Links can't be drawn\n", pc); return; }
    installed = rt_add_call_hook(kLinkCalc, CalcHook) && rt_add_call_hook(kLinkModel, ModelHook);
    if (installed && rt_has_code(kSoundStart) && rt_has_code(kSoundPlay)) rt_add_call_hook(kSoundStart, SoundHook);
    else std::fprintf(stderr, "[coop] the others' sounds are left out\n");
    if (!installed) std::fprintf(stderr, "[coop] no hook left: the others' Links can't be drawn\n");
    else { Share::Install(); Foes::Install(); Objects::Install(); }
}
extern "C" void albw_coop_stop(void) { CoopNet::Shutdown(); }
uint32_t Coop::CallGame(uint32_t pc, uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3) { return Call(pc, a0, a1, a2, a3); }

// tunic_colors.cpp: whose tunic a texture in this file's block is (1 to 3; 0: not there)
extern "C" int albw_coop_tunic(uint32_t va) {
    return va >= kTunics && va < kTunics + kSlots * kTunicSize ? static_cast<int>((va - kTunics) / kTunicSize) + 1 : 0;
}

// ---- for the overlay ----
namespace Coop {
std::vector<Tag> Tags(float width, float height) {
    std::vector<Tag> out;
    if (!CoopNet::OthersHere() || albw_crossing_now() || Now() - hook_at.load(std::memory_order_relaxed) > 1.0) return out;
    float m[12], cot = 0.f, top[4], panel[4];
    if (!albw_camera_view(m, &cot) || cot <= 0.f) return out;
    albw_single_layout(width, height, top, panel);
    const CoopNet::Status st = CoopNet::GetStatus();
    std::lock_guard<std::mutex> g(seen_lock);
    for (int p = 0; p < CoopNet::kPlayers; p++) {
        const Seen& s = seen[p];
        if (!s.here || !s.in_play || !st.players[p].here || s.course != seen_here.course || s.stage != seen_here.stage || seen_here.leaving) continue;
        const float d[3] = {s.pos[0] - m[3], s.pos[1] + (s.painted ? 2.2f : 1.2f) - m[7], s.pos[2] - (s.painted ? 1.1f : 1.f) - m[11]};   // (past his head up the view: the camera looks down, 20 degrees off straight)
        const float x = d[0] * m[0] + d[1] * m[4] + d[2] * m[8], y = d[0] * m[1] + d[1] * m[5] + d[2] * m[9], z = -(d[0] * m[2] + d[1] * m[6] + d[2] * m[10]);
        Tag t;
        t.name = st.players[p].name;
        t.color = s.color;
        t.paused = s.paused;
        const float fx = cot * x / std::max(std::fabs(z), .01f) / P::NativeAspect * P::ViewScale(), fy = cot * y / std::max(std::fabs(z), .01f) * P::ViewScaleV();
        t.x = top[0] + top[2] * (.5f + .5f * fx);
        t.y = top[1] + top[3] * (.5f - .5f * fy);
        t.on_screen = z > 0.f && std::fabs(fx) < 1.f && fy < .98f && fy > -1.1f;
        if (!t.on_screen) {   // toward him, at the view's edge
            const float sx = z > 0.f ? fx : -fx, sy = z > 0.f ? fy : -fy, k = 1.f / std::max({std::fabs(sx), std::fabs(sy), .01f});
            t.dx = sx; t.dy = -sy;
            t.x = top[0] + top[2] * (.5f + .46f * sx * k);
            t.y = top[1] + top[3] * (.5f - .42f * sy * k);
        }
        out.push_back(t);
    }
    return out;
}
Where WhereIs(int player) {
    Where w;
    if (player < 0 || player >= CoopNet::kPlayers) return w;
    std::lock_guard<std::mutex> g(seen_lock);
    const Seen& s = seen[player];
    w.in_play = s.here && s.in_play;
    w.course = s.course;
    w.stage = static_cast<int>(s.stage);
    w.same_area = w.in_play && s.course == seen_here.course && s.stage == seen_here.stage;
    w.health = s.health;
    w.health_max = s.most;
    return w;
}
}  // namespace Coop
