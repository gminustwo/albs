// Archipelago multiworlds (discussion #24): the game's side of the A Link Between Worlds add-on for Archipelago
// (github.com/randomsalience/albw-archipelago). Its own client, on this computer, does all the talking to the multiworld:
// it reads the game's flags to see what was found and writes the number of an item somebody sent, which the patched game
// then gives to Link. It reaches a game as it reaches the Azahar emulator, over that emulator's remote interface on UDP port
// 45987, so this answers the same few requests: what runs here, read memory, write memory.
//
// Only while the game played is an Archipelago one (the patch leaves "ARCH" and its numbers in the game's data: kHeader),
// only to this computer (127.0.0.1), and only inside the memory the game was given, its code left out of the writes.
//
// A request, and its answer: version (1 or 2), a number the answer repeats, the kind, the size of what follows (u32 each).
//   Read     address, size        the bytes (what isn't there reads as 0, as in the emulator)
//   Write    address, size, data  nothing
//   List     first, how many      how many, then for each: number (u32), title (u64), name[8]
//   Process  0, 0 | 1, number     the number chosen | nothing
//   Ping     nothing              nothing (the client's on a 3DS)
//
// Loading a save state swaps the game's memory between two of the client's many reads: it could take an address from
// before and flags from after, and tell the multiworld of items never found, which nothing takes back. So a program is
// answered only once it has begun a connection, and a load ends them all: the client then reads everything anew. The port
// is closed for a moment so that it notices at once.
// Test switch: PWR_ARCHIPELAGO_PORT=<port> another port (0: none).
#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
typedef SOCKET Sock;
#define BAD_SOCK INVALID_SOCKET
#define sock_close closesocket
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
typedef int Sock;
#define BAD_SOCK (-1)
#define sock_close close
#endif
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <mutex>
#include <string>
#include <thread>
#include "cpu.h"
#include "dump.h"
extern "C" {
#include "kernel.h"
}
#include "coop_net.h"
#include "archipelago.h"

namespace {

constexpr std::uint32_t kHeader = 0x006FE5F8;   // "ARCH", the data's version, the seed, the address of the four words below, name[64]
constexpr std::uint32_t kMagic = 0x48435241;    // "ARCH"
constexpr std::uint64_t kTitle = 0x00040000000EC300ull;   // (the client asks for the USA game: the patch is for that one)
constexpr std::uint32_t kProcess = 1;
constexpr int kPort = 45987;
constexpr std::size_t kHead = 16, kMost = 1024;
constexpr double kSilent = 10.0;   // the client asks several times a second while it follows the game
enum Kind : std::uint32_t { Ping = 0, Read = 1, Write = 2, List = 3, Process = 4 };

std::mutex lock;             // held while a request is answered: a save state is loaded between two of them
bool loading = false;        // (lock) a save state is being loaded
std::uint64_t begun[8];      // (lock) who has begun a connection since the last load: address and port, the newest first
int connections = 0;         // (lock)
std::atomic<double> closed_until{0.0};
std::atomic<bool> on{false}, heard{false};
int port = kPort;

double Now() {
    using namespace std::chrono;
    return duration<double>(steady_clock::now().time_since_epoch()).count();
}
std::uint32_t U32(const std::uint8_t* p) { std::uint32_t v; std::memcpy(&v, p, 4); return v; }

// The part of the game's memory at `at` that one region holds, at most `size` bytes: 0 when nothing is there (or, to
// write, when it is code)
std::uint32_t Held(std::uint32_t at, std::uint32_t size, bool write) {
    static std::uint32_t base[256], length[256], state[256];
    static int regions = 0;
    regions = k_region_list(base, length, state, 256);
    for (int i = 0; i < regions; ++i) {
        if (at < base[i] || at - base[i] >= length[i]) continue;
        if (write && state[i] == 4) return 0;   // (4: the program's code and its constants)
        return std::min(size, length[i] - (at - base[i]));
    }
    return 0;
}

// The answer to one request from `who`, its size; 0: none
std::size_t Answer(std::uint64_t who, const std::uint8_t* in, std::size_t n, std::uint8_t* out) {
    if (n < kHead) return 0;
    const std::uint32_t version = U32(in), kind = U32(in + 8), given = U32(in + 12);
    if ((version != 1 && version != 2) || given != n - kHead) return 0;
    const std::uint8_t* data = in + kHead;
    std::uint8_t* reply = out + kHead;
    std::size_t size = 0;
    std::scoped_lock hold{lock};
    if (loading) return 0;
    std::uint64_t* const end = begun + connections;
    if (std::find(begun, end, who) == end) {
        if (kind != Ping && !(kind == Process && given >= 8 && U32(data) == 0)) return 0;   // (how the client begins)
        connections = std::min(connections + 1, static_cast<int>(std::size(begun)));
        std::copy_backward(begun, begun + connections - 1, begun + connections);
        begun[0] = who;
        std::fprintf(stderr, "[archipelago] a connection begins\n");
    }
    switch (kind) {
    case Ping: break;
    case Read: {
        if (given < 8) return 0;
        std::uint32_t at = U32(data), left = U32(data + 4);
        if (left > kMost || at + left < at) return 0;
        std::memset(reply, 0, left);
        size = left;
        for (std::uint8_t* to = reply; left;) {
            const std::uint32_t here = Held(at, left, false);
            if (!here) break;
            std::memcpy(to, g_mem + at, here);
            to += here; at += here; left -= here;
        }
        break;
    }
    case Write: {
        if (given < 8) return 0;
        const std::uint32_t at = U32(data), bytes = U32(data + 4);
        if (bytes > given - 8 || at + bytes < at) return 0;
        if (Held(at, bytes, true) == bytes) std::memcpy(g_mem + at, data + 8, bytes);
        else std::fprintf(stderr, "[archipelago] a write outside the game's data refused: %u bytes at %08x\n", bytes, at);
        break;
    }
    case List: {
        if (given < 8) return 0;
        const std::uint32_t count = U32(data) == 0 && U32(data + 4) > 0 ? 1 : 0;
        std::memcpy(reply, &count, 4);
        size = 4;
        if (count) {
            std::memcpy(reply + 4, &kProcess, 4);
            std::memcpy(reply + 8, &kTitle, 8);
            std::memcpy(reply + 16, "albw\0\0\0\0", 8);
            size += 20;
        }
        break;
    }
    case Process:
        if (given < 8) return 0;
        if (U32(data) == 0) { std::memcpy(reply, &kProcess, 4); size = 4; }
        break;
    default: return 0;
    }
    std::memcpy(out, in, 12);
    const std::uint32_t bytes = static_cast<std::uint32_t>(size);
    std::memcpy(out + 12, &bytes, 4);
    return kHead + size;
}

Sock Open() {
    const Sock s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == BAD_SOCK) return BAD_SOCK;
#ifdef _WIN32
    const BOOL alone = TRUE;   // (Windows would let another program share the port, and take its requests)
    setsockopt(s, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char*>(&alone), sizeof alone);
#endif
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    a.sin_port = htons(static_cast<std::uint16_t>(port));
    if (bind(s, reinterpret_cast<const sockaddr*>(&a), sizeof a) == 0) return s;
    sock_close(s);
    return BAD_SOCK;
}

void Serve() {
    Sock s = BAD_SOCK;
    double told = 0;   // when the player last heard that the port is taken (again each minute: the first time is at the start)
    double last = 0;   // when the client last asked something
    for (;;) {
        if (s != BAD_SOCK && Now() < closed_until.load()) { sock_close(s); s = BAD_SOCK; }
        if (s == BAD_SOCK) {
            if (Now() < closed_until.load()) { std::this_thread::sleep_for(std::chrono::milliseconds(20)); continue; }
            s = Open();
            if (s == BAD_SOCK) {
                if (told == 0 || Now() - told > 60) {
                    CoopNet::Tell("Archipelago: another program (an emulator?) uses the client's port. Close it to connect");
                    told = Now();
                }
                std::this_thread::sleep_for(std::chrono::seconds(3));
                continue;
            }
            if (told != 0) std::fprintf(stderr, "[archipelago] port %d is free now\n", port);
            told = 0;
        }
        fd_set set;
        FD_ZERO(&set);
        FD_SET(s, &set);
        timeval wait{0, 50000};
        const int ready = select(static_cast<int>(s) + 1, &set, nullptr, nullptr, &wait);
        if (heard.load() && Now() - last > kSilent) {
            heard = false;
            CoopNet::Tell("Archipelago: the client is gone. What you find is sent once it is back");
        }
        if (ready <= 0) continue;
        std::uint8_t in[kHead + 8 + kMost], out[kHead + kMost];
        sockaddr_in from{};
        socklen_t size = sizeof from;
        const auto n = recvfrom(s, reinterpret_cast<char*>(in), sizeof in, 0, reinterpret_cast<sockaddr*>(&from), &size);
        if (n <= 0) continue;   // (Windows: also what an answer to a client that left comes back as)
        const std::uint64_t who = std::uint64_t{from.sin_addr.s_addr} << 16 | from.sin_port;
        const std::size_t answer = Answer(who, in, static_cast<std::size_t>(n), out);
        if (!answer) continue;
        sendto(s, reinterpret_cast<const char*>(out), static_cast<int>(answer), 0, reinterpret_cast<const sockaddr*>(&from), size);
        last = Now();
        if (!heard.exchange(true)) CoopNet::Tell("Archipelago: the client is connected");
    }
}

}   // namespace

namespace Archipelago {
bool On() { return on.load(std::memory_order_relaxed); }
bool Connected() { return heard.load(std::memory_order_relaxed); }
}   // namespace Archipelago

// main.c, once the game's code is in its memory and before it runs
extern "C" void albw_archipelago_start(void) {
    if (g_release != ALBW_USA || rd32(kHeader) != kMagic) return;
    char name[65] = {};
    std::memcpy(name, g_mem + kHeader + 0x10, 64);
    std::fprintf(stderr, "[archipelago] an Archipelago game: %s, seed %u, data version %u, its words at %08x\n", name, rd32(kHeader + 8), rd32(kHeader + 4),
                 rd32(kHeader + 12));
    on = true;
    if (const char* p = std::getenv("PWR_ARCHIPELAGO_PORT"); p && *p) port = std::atoi(p);
    if (port <= 0 || port > 65535) return;
#ifdef _WIN32
    WSADATA data;
    if (WSAStartup(MAKEWORD(2, 2), &data)) { std::fprintf(stderr, "[archipelago] no network here\n"); return; }
#endif
    std::fprintf(stderr, "[archipelago] waiting for its client on port %d of this computer\n", port);
    std::thread(Serve).detach();   // (to the end of the program, which leaves with _exit)
}

// state.c, around the loading of a save state
extern "C" void albw_archipelago_state(int begins) {
    if (!on.load()) return;
    closed_until = Now() + (begins ? 30.0 : .6);
    std::scoped_lock hold{lock};
    loading = begins != 0;
    connections = 0;
}
