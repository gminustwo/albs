// Online co-op's connection: see coop_net.h. One thread does all of it (the room service's socket, the WebRTC links'
// events, the UDP port); the game's thread and the menu's leave it requests and take what came, under one lock.
//
// The room service is the gminustwo ports' Cloudflare Worker (3DWorldRecomp's service/relay: room codes, the public
// list, the messages two copies need to connect, the relay's short-lived credentials); play never passes through it.
// The links are netrelay.cpp's (libdatachannel), as in 3DWorldRecomp and recomp-force.
//
// What the copies say to each other is the same on a WebRTC link and over UDP: small messages, each whole and safe to lose
// (what matters is said again every second), [0xAC, protocol, type, player] and then:
//   Hello   (a player to the host, until it is in the roster)  name[17], version[16]
//   Roster  (the host to each, on a change and every second)   yours, then for each player: here, ping (u16), name[17]
//   Refuse  (the host)                                         why[64]
//   State   (a player to the host; the host to the others)     one of the game's messages (albw/coop.cpp's: its first byte its kind)
//   Ping, Pong                                                 the sender's clock (u32, ms)
//   Bye     (either)
// Test switches: PWR_COOP_SERVICE=<ws(s)://...> another room service, PWR_COOP_CODE_FILE=<path> the room's code written
// there, PWR_COOP_DELAY=<ms>[:<jitter ms>[:<loss %>]] on what this copy sends, PWR_COOP_TRACE=1 the service's messages.
#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <iphlpapi.h>
typedef SOCKET Sock;
#define BAD_SOCK INVALID_SOCKET
#define sock_close closesocket
#else
#include <arpa/inet.h>
#include <fcntl.h>
#ifndef __SWITCH__   // (it has neither; the way out's address: OwnAddress)
#include <ifaddrs.h>
#include <net/if.h>
#endif
#include <netdb.h>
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
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <mutex>
#include <thread>
#include "coop_net.h"
#include "netrelay.h"

namespace CoopNet {
namespace {

constexpr const char* kService = "wss://relay.gminustwo.workers.dev";
constexpr const char* kGame = "00040000000ec300";   // A Link Between Worlds: every release meets under the North American id (their areas are the same files)
constexpr const char* kInfo = "QUxCUzE=";            // a room's details: "ALBS1", this port's rooms (the code of another game's room is refused)
constexpr uint8_t kMagic = 0xAC, kProto = 4;
enum Type : uint8_t { Hello = 1, Roster, Refuse, StateMsg, Ping, Pong, Bye };
constexpr double kSilent = 10.0;      // a link unheard for this long is gone
constexpr double kRetryFor = 60.0;    // a player whose link to the host dropped keeps trying this long

double Now() {
    using namespace std::chrono;
    return duration<double>(steady_clock::now().time_since_epoch()).count();
}
void Log(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
void Log(const char* fmt, ...) {
    char b[400];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(b, sizeof b, fmt, ap);
    va_end(ap);
    std::fprintf(stderr, "[coop] %s\n", b);
}

// ---- what the other threads leave and take (lock) ----
std::mutex lock;
enum class Want { None, Host, Join, Leave, Any };   // (Any: into whichever public room has space)
struct { Want want = Want::None; Settings s; std::string where; } request;
Status status;                                   // as the network thread last left it
std::deque<std::vector<uint8_t>> inbox[kPlayers];
std::vector<uint8_t> outbox[kKinds];             // this player's newest message of each kind
std::deque<std::string> notices;
std::vector<Room> rooms;
double rooms_at = 0;                             // when the public list last came
double any_since = 0;                            // Join any public room: since when it looks (0: it doesn't)
double rooms_wanted = -100.0;
std::string own_name = "Player";
std::atomic<bool> active{false}, running{false}, stopping{false};
std::atomic<int> others{0};
std::thread* worker = nullptr;                   // (never destroyed but joined at the end)

Sock wake_rx = BAD_SOCK, wake_tx = BAD_SOCK;
sockaddr_in wake_addr{};
void NonBlocking(Sock s) {
#ifdef _WIN32
    u_long one = 1;
    ioctlsocket(s, FIONBIO, &one);
#else
    fcntl(s, F_SETFL, fcntl(s, F_GETFL, 0) | O_NONBLOCK);
#endif
}
void Wake() {
    const char b = 1;
    if (wake_tx != BAD_SOCK) sendto(wake_tx, &b, 1, 0, reinterpret_cast<sockaddr*>(&wake_addr), sizeof wake_addr);
}

// ---- the network thread's own ----
struct Link {
    bool used = false, up = false;               // up: messages pass
    int pc = 0, seat = 0, open = 0;              // WebRTC: the connection, the service's seat while it connects, its open channels (bits)
    sockaddr_in to{};                            // UDP: where (pc 0)
    int player = -1;                             // whose (the host's side: 1 to 3; a player's side: 0, the host)
    double made = 0, heard = 0, pinged = 0;
    int ping = -1;
    std::string route;
};
constexpr int kLinks = 8;
Link links[kLinks];
Settings set;                                    // this room's
bool hosting = false, joining = false, in_room = false;
int self = -1;
std::string where, code, token;
Player roster[kPlayers];
double links_told = 0;   // (the log's line about the links: 5 s into a room, then every 30 s)
double roster_sent = 0, hello_sent = 0, lost_since = 0, retry_at = 0, join_began = 0;
std::string problem;
Sock udp = BAD_SOCK;
std::string lan_address;
// the service's socket: the room's (a host's while it is open, a player's until its link is up), or the public list's
enum { NoRole, HostRole, JoinRole };
int ws = 0, ws_role = NoRole;
bool ws_open = false, created = false, relay_ready = false;
double ws_made = 0, ws_lost = 0, ws_retry = 0;
int told_players = -1;
NrIce ice[8];
int nice = 0;
int lobby = 0;
bool lobby_open = false;
double lobby_asked = 0, lobby_made = -100.0;

void Publish() {   // the status for the other threads
    std::lock_guard<std::mutex> g(lock);
    status.phase = in_room ? InRoom : (hosting || joining) ? Connecting : Off;
    status.host = hosting;
    status.mode = set.mode;
    status.code = code;
    status.address = hosting && set.mode == Address ? lan_address : std::string();
    status.self = self;
    int n = 0;
    bool changed = false;
    for (int i = 0; i < kPlayers; i++) {
        changed |= status.players[i].here != roster[i].here || status.players[i].name != roster[i].name;
        status.players[i] = roster[i];
        n += roster[i].here && i != self;
    }
    if (changed) status.serial++;
    status.message = problem;
    others.store(in_room ? n : 0, std::memory_order_relaxed);
    active.store(status.phase != Off, std::memory_order_relaxed);
}
void Notice(const std::string& text) {
    Log("%s", text.c_str());
    std::lock_guard<std::mutex> g(lock);
    if (notices.size() < 16) notices.push_back(text);
}

}  // namespace
void Tell(const std::string& text) { Notice(text); }
namespace {

// ---- JSON (the service's messages: flat, ours) ----
bool JStr(const std::string& j, const char* key, std::string& out) {
    const std::string pat = std::string("\"") + key + "\":\"";
    size_t p = j.find(pat);
    out.clear();
    if (p == std::string::npos) return false;
    for (p += pat.size(); p < j.size() && j[p] != '"'; p++) {
        char c = j[p];
        if (c == '\\' && p + 1 < j.size()) {
            c = j[++p];
            if (c == 'n') c = '\n';
            else if (c == 'r') c = '\r';
            else if (c == 't') c = '\t';
            else if (c == 'u' && p + 4 < j.size()) { c = static_cast<char>(std::strtol(j.substr(p + 1, 4).c_str(), nullptr, 16)); p += 4; }
        }
        out.push_back(c);
    }
    return true;
}
long JInt(const std::string& j, const char* key, long def) {
    const std::string pat = std::string("\"") + key + "\":";
    const size_t p = j.find(pat);
    return p == std::string::npos ? def : std::strtol(j.c_str() + p + pat.size(), nullptr, 10);
}
bool JTrue(const std::string& j, const char* key) { return j.find(std::string("\"") + key + "\":true") != std::string::npos; }
std::string JEsc(const std::string& s) {
    std::string o;
    for (const char ch : s) {
        const unsigned char c = static_cast<unsigned char>(ch);
        if (c == '"' || c == '\\') { o += '\\'; o += ch; }
        else if (c == '\n') o += "\\n";
        else if (c == '\r') o += "\\r";
        else if (c < 0x20) { char u[8]; std::snprintf(u, sizeof u, "\\u%04x", c); o += u; }
        else o += ch;
    }
    return o;
}
void JIce(const std::string& j) {   // ice: [{urls: [...], username, credential}, ...]
    nice = 0;
    size_t p = j.find("\"ice\":[");
    if (p == std::string::npos) return;
    const size_t end = j.find("}]", p);
    while (nice < 8) {
        const size_t o = j.find('{', p), e = o == std::string::npos ? o : j.find('}', o);
        if (e == std::string::npos || (end != std::string::npos && o > end)) break;
        const std::string obj = j.substr(o, e - o + 1);
        std::string user, pass;
        JStr(obj, "username", user);
        JStr(obj, "credential", pass);
        const size_t u = obj.find("\"urls\":["), close = u == std::string::npos ? u : obj.find(']', u);
        for (size_t q = u == std::string::npos ? u : u + 8; q != std::string::npos && q < close && nice < 8;) {
            const size_t a = obj.find('"', q), b = a == std::string::npos ? a : obj.find('"', a + 1);
            if (b == std::string::npos || a > close) break;
            const std::string url = obj.substr(a + 1, b - a - 1);
            if (!url.compare(0, 5, "stun:") || !url.compare(0, 5, "turn:")) {
                std::snprintf(ice[nice].url, sizeof ice[nice].url, "%s", url.c_str());
                std::snprintf(ice[nice].user, sizeof ice[nice].user, "%s", user.c_str());
                std::snprintf(ice[nice].pass, sizeof ice[nice].pass, "%s", pass.c_str());
                nice++;
            }
            q = b + 1;
        }
        p = e + 1;
    }
}

const char* Words(const std::string& why) {   // the service's refusals
    if (why == "update") return "This copy is too old for the room service: update it.";
    if (why == "no-room") return "No open room has that code.";
    if (why == "full") return "That room is full.";
    if (why == "closed") return "That room is closed.";
    if (why == "host-closed" || why == "host-left") return "The host closed the room.";
    if (why == "expired") return "The room was open for 6 hours and ended: host a new one.";
    if (why == "game") return "The room service doesn't serve this game yet.";
    if (why == "busy" || why == "limit" || why == "capacity") return "The room service is busy: try again in a minute.";
    return "The room service can't be reached. Check your internet connection.";
}

// ---- sending ----
struct Late { double at; int link; std::vector<uint8_t> data; bool sure; };
std::deque<Late> late;                           // (PWR_COOP_DELAY)
void SendNow(int i, const uint8_t* d, int n, bool sure) {
    Link& l = links[i];
    if (!l.used) return;
    if (l.pc) { if (l.up) nr_pc_send(l.pc, sure ? 0 : 1, d, n); }
    else if (udp != BAD_SOCK) sendto(udp, reinterpret_cast<const char*>(d), n, 0, reinterpret_cast<sockaddr*>(&l.to), sizeof l.to);
}
void SendTo(int i, const std::vector<uint8_t>& m, bool sure) {
    static int delay = -1, jitter = 0, loss = 0;
    if (delay < 0) { delay = 0; if (const char* e = std::getenv("PWR_COOP_DELAY")) std::sscanf(e, "%d:%d:%d", &delay, &jitter, &loss); }
    if (!sure && loss && std::rand() % 100 < loss) return;
    if (delay || jitter) late.push_back({Now() + (delay + (jitter ? std::rand() % jitter : 0)) / 1000.0, i, m, sure});
    else SendNow(i, m.data(), static_cast<int>(m.size()), sure);
}
std::vector<uint8_t> Msg(Type t, int player) { return {kMagic, kProto, t, static_cast<uint8_t>(player)}; }
void PutName(std::vector<uint8_t>& m, const std::string& name) {
    char b[kNameMax + 1] = "";
    std::snprintf(b, sizeof b, "%s", name.c_str());
    m.insert(m.end(), b, b + sizeof b);
}
void Put32(std::vector<uint8_t>& m, uint32_t v) { for (int i = 0; i < 4; i++) m.push_back(static_cast<uint8_t>(v >> (8 * i))); }
uint32_t Clock() { return static_cast<uint32_t>(static_cast<uint64_t>(Now() * 1000.0)); }

void SendRoster() {
    for (int i = 0; i < kLinks; i++) {
        if (!links[i].used || !links[i].up || links[i].player < 1) continue;
        auto m = Msg(Roster, links[i].player);
        for (const Player& p : roster) {
            const int ping = p.ping_ms < 0 ? 0xFFFF : std::min(p.ping_ms, 9999);
            m.push_back(p.here);
            m.push_back(static_cast<uint8_t>(ping));
            m.push_back(static_cast<uint8_t>(ping >> 8));
            PutName(m, p.name);
        }
        SendTo(i, m, true);
    }
    roster_sent = Now();
}

// ---- links ----
int LinkNew() {
    for (int i = 0; i < kLinks; i++)
        if (!links[i].used) { links[i] = Link(); links[i].used = true; links[i].made = links[i].heard = Now(); return i; }
    return -1;
}
int LinkByPc(int pc) { for (int i = 0; i < kLinks; i++) if (pc && links[i].used && links[i].pc == pc) return i; return -1; }
int LinkBySeat(int seat) { for (int i = 0; i < kLinks; i++) if (seat && links[i].used && links[i].seat == seat) return i; return -1; }
int LinkByAddress(const sockaddr_in& a) {
    for (int i = 0; i < kLinks; i++)
        if (links[i].used && !links[i].pc && !links[i].seat && links[i].to.sin_addr.s_addr == a.sin_addr.s_addr && links[i].to.sin_port == a.sin_port) return i;
    return -1;
}
void LinkDrop(int i, const char* why) {
    Link& l = links[i];
    if (!l.used) return;
    const int p = l.player;
    if (l.pc) nr_pc_close(l.pc);
    l = Link();
    late.erase(std::remove_if(late.begin(), late.end(), [&](const Late& x) { return x.link == i; }), late.end());
    if (hosting && p > 0 && roster[p].here) {
        Notice(roster[p].name + " left" + (*why ? std::string(" (") + why + ")" : std::string()));
        roster[p] = Player();
        { std::lock_guard<std::mutex> g(lock); inbox[p].clear(); }
        SendRoster();
    }
}

// ---- the room service's socket ----
void ServiceOpen(int role, const std::string& path) {
    if (ws) nr_ws_close(ws);
    const char* other = std::getenv("PWR_COOP_SERVICE");
    ws_role = role;
    ws_open = false;
    ws_made = Now();
    ws = nr_ws_open(((other && *other ? std::string(other) : std::string(kService)) + path).c_str());
}
void ServiceSend(const std::string& json) { if (ws && ws_open) nr_ws_send(ws, json.c_str()); }
void ServiceClose() {
    if (ws) { if (ws_role == HostRole && created) ServiceSend("{\"t\":\"close\"}"); nr_ws_close(ws); }
    ws = 0; ws_role = NoRole; ws_open = created = false; ws_lost = ws_retry = 0; token.clear(); told_players = -1;
}
int PlayersHere() { int n = 0; for (const Player& p : roster) n += p.here; return n; }

// ---- starting and ending ----
void End(const std::string& why) {   // out of the room
    const auto bye = Msg(Bye, self < 0 ? 0 : self);
    for (int i = 0; i < kLinks; i++) if (links[i].used) { if (links[i].up) SendNow(i, bye.data(), static_cast<int>(bye.size()), true); }
    if (hosting || joining) Log("left the room%s%s", why.empty() ? "" : ": ", why.c_str());
    hosting = joining = in_room = false;
    for (int i = 0; i < kLinks; i++) LinkDrop(i, "");
    ServiceClose();
    if (udp != BAD_SOCK) sock_close(udp);
    udp = BAD_SOCK;
    self = -1; code.clear(); where.clear(); lan_address.clear(); lost_since = retry_at = links_told = 0;
    for (Player& p : roster) p = Player();
    late.clear();
    problem = why;
    std::lock_guard<std::mutex> g(lock);
    for (auto& q : inbox) q.clear();
    for (auto& m : outbox) m.clear();
}

bool OpenUdp(int port) {
    udp = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (udp == BAD_SOCK) return false;
    NonBlocking(udp);
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_ANY);
    a.sin_port = htons(static_cast<uint16_t>(port));
    if (bind(udp, reinterpret_cast<sockaddr*>(&a), sizeof a) == 0) return true;
    sock_close(udp);
    udp = BAD_SOCK;
    return false;
}
// This computer's address on its own network, from its network cards: a VPN's (NordVPN's 10.5.0.2, 2026-12-17) is the way out to the
// internet, but nobody on the network can reach it. "" when no card has one.
std::string CardAddress() {
    std::string best;
    int best_rank = 0;
    const auto offer = [&](uint32_t host, int rank) {   // (192.168 first, then the other private ones)
        const bool home = host >> 16 == 0xC0A8, other = host >> 24 == 10 || host >> 20 == 0xAC1;
        rank += home ? 2 : other ? 1 : -10;
        if (rank <= best_rank) return;
        best_rank = rank;
        char b[16];
        std::snprintf(b, sizeof b, "%u.%u.%u.%u", host >> 24, host >> 16 & 255, host >> 8 & 255, host & 255);
        best = b;
    };
#ifdef _WIN32
    ULONG size = 32768;
    std::vector<uint8_t> room(size);
    auto* a = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(room.data());
    const ULONG flags = GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER | GAA_FLAG_INCLUDE_GATEWAYS;
    ULONG r = GetAdaptersAddresses(AF_INET, flags, nullptr, a, &size);
    if (r == ERROR_BUFFER_OVERFLOW) { room.resize(size); a = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(room.data()); r = GetAdaptersAddresses(AF_INET, flags, nullptr, a, &size); }
    if (r != NO_ERROR) return "";
    for (; a; a = a->Next) {
        if (a->OperStatus != IfOperStatusUp || (a->IfType != IF_TYPE_ETHERNET_CSMACD && a->IfType != IF_TYPE_IEEE80211)) continue;
        for (auto* u = a->FirstUnicastAddress; u; u = u->Next)   // (a card with a way out, before a virtual one without)
            offer(ntohl(reinterpret_cast<sockaddr_in*>(u->Address.lpSockaddr)->sin_addr.s_addr), a->FirstGatewayAddress ? 4 : 1);
    }
#elif !defined(__SWITCH__)
    ifaddrs* list = nullptr;
    if (getifaddrs(&list) != 0) return "";
    for (ifaddrs* i = list; i; i = i->ifa_next) {
        if (!i->ifa_addr || i->ifa_addr->sa_family != AF_INET || !(i->ifa_flags & IFF_UP) || (i->ifa_flags & (IFF_LOOPBACK | IFF_POINTOPOINT))) continue;
        offer(ntohl(reinterpret_cast<sockaddr_in*>(i->ifa_addr)->sin_addr.s_addr), i->ifa_name[0] == 'e' || i->ifa_name[0] == 'w' ? 4 : 1);
    }
    freeifaddrs(list);
#endif
    return best;
}
std::string OwnAddress() {   // ...or else the way out's (a UDP socket only picks it: nothing is sent)
    if (const std::string card = CardAddress(); !card.empty()) return card;
    Sock s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == BAD_SOCK) return "";
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons(9);
    inet_pton(AF_INET, "192.0.2.1", &a.sin_addr);
    std::string out;
    if (connect(s, reinterpret_cast<sockaddr*>(&a), sizeof a) == 0) {
        socklen_t n = sizeof a;
        char b[INET_ADDRSTRLEN] = "";
        if (getsockname(s, reinterpret_cast<sockaddr*>(&a), &n) == 0 && inet_ntop(AF_INET, &a.sin_addr, b, sizeof b) && std::strcmp(b, "0.0.0.0")) out = b;
    }
    sock_close(s);
    return out;
}
bool Resolve(const std::string& text, sockaddr_in& out) {   // "host" or "host:port"
    std::string host = text;
    int port = kPort;
    const size_t colon = host.rfind(':');
    if (colon != std::string::npos) { port = std::atoi(host.c_str() + colon + 1); host.resize(colon); }
    while (!host.empty() && host.back() == ' ') host.pop_back();
    while (!host.empty() && host.front() == ' ') host.erase(host.begin());
    if (host.empty() || port <= 0 || port > 65535) return false;
    addrinfo hint{}, *r = nullptr;
    hint.ai_family = AF_INET;
    hint.ai_socktype = SOCK_DGRAM;
    if (getaddrinfo(host.c_str(), nullptr, &hint, &r) != 0 || !r) return false;
    out = *reinterpret_cast<sockaddr_in*>(r->ai_addr);
    out.sin_port = htons(static_cast<uint16_t>(port));
    freeaddrinfo(r);
    return true;
}
void SayHello() {
    auto m = Msg(Hello, 0);
    { std::lock_guard<std::mutex> g(lock); PutName(m, own_name); }
    char v[16] = ALBW_NATIVE_VERSION;
    m.insert(m.end(), v, v + sizeof v);
    for (int i = 0; i < kLinks; i++) if (links[i].used && links[i].up) SendTo(i, m, true);
    hello_sent = Now();
}

void StartHost() {
    hosting = true;
    self = 0;
    { std::lock_guard<std::mutex> g(lock); roster[0].here = true; roster[0].name = own_name; }
    if (set.mode == Address) {
        if (!OpenUdp(kPort)) { End("Port " + std::to_string(kPort) + " is in use on this computer: is another copy hosting?"); return; }
        const std::string own = OwnAddress();
        lan_address = own.empty() ? "" : own + ":" + std::to_string(kPort);
        in_room = true;
        Log("hosting on UDP port %d", kPort);
        return;
    }
    if (!nr_available()) { End("This build has no online rooms: use LAN or address."); return; }
    Log("opening a room (%s%s)", set.mode == Relay ? "private relay" : "direct when possible", set.listed ? ", in the public list" : "");
    ServiceOpen(HostRole, std::string("/v1/host?game=") + kGame + "&proto=1");
}
void StartJoin() {
    joining = true;
    join_began = Now();
    if (set.mode == Address) {
        sockaddr_in a{};
        if (!OpenUdp(0) || !Resolve(where, a)) { End("That address can't be used: type the host's address, like 192.168.1.20."); return; }
        const int i = LinkNew();
        links[i].to = a;
        links[i].up = true;
        links[i].player = 0;
        Log("joining by address");
        SayHello();
        return;
    }
    if (!nr_available()) { End("This build has no online rooms: use LAN or address."); return; }
    code = where;
    Log("joining room %.2s.... (%s)", code.c_str(), set.mode == Relay ? "private relay" : "direct when possible");
    ServiceOpen(JoinRole, "/v1/join/" + code + "?proto=1");
}
void Rejoin() {   // the link to the host dropped: from the start again, the same room
    for (int i = 0; i < kLinks; i++) LinkDrop(i, "");
    ServiceClose();
    if (udp != BAD_SOCK) { sock_close(udp); udp = BAD_SOCK; }
    in_room = false;
    self = -1;
    StartJoin();
}
void LostHost(const char* why) {
    if (!joining) return;
    if (!lost_since) {
        lost_since = Now();
        Notice(std::string("Connection to the host lost: trying again"));
        Log("the link to the host is gone (%s)", why);
        std::lock_guard<std::mutex> g(lock);
        for (auto& q : inbox) q.clear();
    }
    for (int i = 0; i < kLinks; i++) LinkDrop(i, "");
    in_room = false;
    for (Player& p : roster) p = Player();
    retry_at = Now() + 3.0;
}

// ---- messages from another copy ----
void PlayerCame(int i, const uint8_t* d, int n) {   // the host: a hello
    Link& l = links[i];
    if (n < 4 + kNameMax + 1) return;
    char b[kNameMax + 1];
    std::memcpy(b, d + 4, sizeof b);
    b[kNameMax] = 0;
    const std::string name = CleanName(b);
    if (l.player < 0) {
        int p = 1;
        while (p < kPlayers && roster[p].here) p++;
        if (p == kPlayers) {
            auto m = Msg(Refuse, 0);
            char why[64] = "That room is full.";
            m.insert(m.end(), why, why + sizeof why);
            SendTo(i, m, true);
            return;
        }
        l.player = p;
        roster[p] = Player();
        roster[p].here = true;
        roster[p].name = name;
        { std::lock_guard<std::mutex> g(lock); inbox[p].clear(); }
        Notice(name + " joined");
        SendRoster();
    } else if (roster[l.player].name != name) { roster[l.player].name = name; SendRoster(); }
}
void RosterCame(int i, const uint8_t* d, int n) {   // a player: the host's roster
    constexpr int kEach = 3 + kNameMax + 1;
    if (n < 4 + kPlayers * kEach || d[3] < 1 || d[3] >= kPlayers) return;
    Player now[kPlayers];
    for (int p = 0; p < kPlayers; p++) {
        const uint8_t* e = d + 4 + p * kEach;
        char b[kNameMax + 1];
        std::memcpy(b, e + 3, sizeof b);
        b[kNameMax] = 0;
        now[p].here = e[0] != 0;
        const int ping = e[1] | e[2] << 8;
        now[p].ping_ms = ping == 0xFFFF ? -1 : ping;
        if (now[p].here) now[p].name = CleanName(b);
    }
    const bool first = !in_room;
    self = d[3];
    now[0].route = links[i].route;
    now[0].ping_ms = links[i].ping;
    for (int p = 0; p < kPlayers; p++) {
        if (p == self) continue;
        if (now[p].here && !roster[p].here && !first) Notice(now[p].name + " joined");
        if (!now[p].here && roster[p].here) { Notice(roster[p].name + " left"); std::lock_guard<std::mutex> g(lock); inbox[p].clear(); }
    }
    for (int p = 0; p < kPlayers; p++) roster[p] = now[p];
    if (first) {
        in_room = true;
        Notice(lost_since ? "Back in " + now[0].name + "'s game" : "Joined " + now[0].name + "'s game");
        lost_since = 0;
        problem.clear();
        if (ws_role == JoinRole) ServiceClose();   // (the link is up: the service isn't needed any more)
    }
}
void Keep(int player, const uint8_t* d, int n) {
    if (player < 0 || player >= kPlayers || player == self || n <= 0 || n > kStateMax) return;
    std::lock_guard<std::mutex> g(lock);
    auto& q = inbox[player];
    q.emplace_back(d, d + n);
    while (q.size() > 160) q.pop_front();
}
void Came(int i, const uint8_t* d, int n) {
    if (n < 4 || d[0] != kMagic) return;
    Link& l = links[i];
    if (d[1] != kProto) {
        if (hosting && d[2] == Hello) {
            auto m = Msg(Refuse, 0);
            char why[64] = "Both players need the same version: update both copies.";
            m.insert(m.end(), why, why + sizeof why);
            SendTo(i, m, true);
        } else if (joining && !in_room) End("Both players need the same version: update both copies.");
        return;
    }
    l.heard = Now();
    switch (d[2]) {
    case Hello: if (hosting) PlayerCame(i, d, n); break;
    case Roster: if (joining) RosterCame(i, d, n); break;
    case Refuse:
        if (joining && n >= 4 + 64) { char why[65]; std::memcpy(why, d + 4, 64); why[64] = 0; for (char& c : why) if (c && (c < 32 || c > 126)) c = '?'; End(why); }
        break;
    case StateMsg:
        if (n > 4 + kStateMax) break;
        if (hosting) {
            if (l.player < 1) break;   // (its own number only, whatever it says)
            Keep(l.player, d + 4, n - 4);
            std::vector<uint8_t> m(d, d + n);
            m[3] = static_cast<uint8_t>(l.player);
            for (int k = 0; k < kLinks; k++) if (k != i && links[k].used && links[k].up && links[k].player > 0) SendTo(k, m, false);
        } else if (in_room && d[3] < kPlayers && roster[d[3]].here) Keep(d[3], d + 4, n - 4);
        break;
    case Ping: { std::vector<uint8_t> m(d, d + std::min(n, 8)); m[2] = Pong; SendTo(i, m, false); break; }
    case Pong:
        if (n >= 8) {
            const uint32_t sent = d[4] | d[5] << 8 | d[6] << 16 | static_cast<uint32_t>(d[7]) << 24;
            const int ms = static_cast<int>(Clock() - sent);
            if (ms >= 0 && ms < 10000) l.ping = l.ping < 0 ? ms : (l.ping * 3 + ms) / 4;
            if (l.player >= 0) { roster[l.player].ping_ms = l.ping; roster[l.player].route = l.route; }
        }
        break;
    case Bye:
        if (hosting) LinkDrop(i, "");
        else if (joining) { const std::string who = roster[0].name; End(who.empty() ? "The host closed the room." : who + " closed the room."); Notice("The host closed the room"); }
        break;
    default: break;
    }
}

// ---- the room service's messages ----
void Signal(int i, bool description, const std::string& text) {   // a link's own description or candidate, to the other side
    const size_t nl = text.find('\n');
    if (nl == std::string::npos) return;
    const std::string a = JEsc(text.substr(0, nl)), b = JEsc(text.substr(nl + 1));
    const std::string to = hosting ? "\"to\":" + std::to_string(links[i].seat) + "," : "";
    ServiceSend("{\"t\":\"signal\"," + to + "\"data\":{" +
                (description ? "\"type\":\"" + a + "\",\"sdp\":\"" + b + "\"" : "\"mid\":\"" + a + "\",\"cand\":\"" + b + "\"") + "}}");
}
void SignalCame(const std::string& j) {
    const int i = hosting ? LinkBySeat(static_cast<int>(JInt(j, "from", 0))) : 0;
    if (i < 0 || (!hosting && !links[0].used)) return;
    Link& l = links[i];
    std::string a, b;
    if (JStr(j, "cand", b)) { JStr(j, "mid", a); if (l.pc) nr_pc_candidate(l.pc, a.c_str(), b.c_str()); }
    else if (JStr(j, "type", a) && JStr(j, "sdp", b)) {
        if (a == "offer" && hosting && !l.pc) {
            if (set.mode == Relay && !relay_ready) { Log("a player can't connect: the relay isn't available"); return; }
            l.pc = nr_pc_new(ice, nice, set.mode == Relay, false);
            if (l.pc) nr_pc_remote(l.pc, "offer", b.c_str());
        } else if (a == "answer" && joining && l.pc) nr_pc_remote(l.pc, "answer", b.c_str());
    }
}
void TellService() {   // the host: how many play, and whether more may come
    const int n = PlayersHere();
    if (!created || n == told_players) return;
    told_players = n;
    ServiceSend(std::string("{\"t\":\"info\",\"info\":\"") + kInfo + "\",\"players\":" + std::to_string(n) + ",\"open\":" + (n < kPlayers ? "true" : "false") + "}");
}
void ServiceMessage(const std::string& j) {
    std::string t, why;
    if (!JStr(j, "t", t)) return;
    static const bool trace = std::getenv("PWR_COOP_TRACE") != nullptr;
    if (trace) Log("the room service: %s (%zu bytes)", t.c_str(), j.size());
    if (t == "hello") {
        JStr(j, "code", code);
        ServiceSend("{\"t\":\"create\",\"scene\":0,\"max\":" + std::to_string(kPlayers) + ",\"name\":\"" + JEsc(roster[0].name) +
                    "\",\"public\":" + (set.listed ? "true" : "false") + ",\"info\":\"" + kInfo + "\"}");
    } else if (t == "created") {
        JStr(j, "code", code);
        JStr(j, "token", token);
        JIce(j);
        relay_ready = JTrue(j, "relay");
        JStr(j, "why", why);
        if (set.mode == Relay && !relay_ready) {
            Log("the relay isn't available (%s)", why.c_str());
            End("The private relay isn't available right now. Try Direct when possible.");
            return;
        }
        created = in_room = true;
        told_players = 1;
        Log("room %.2s.... open after %.0f ms%s; relay %s", code.c_str(), 1000 * (Now() - ws_made), set.listed ? ", in the public list" : "", relay_ready ? "ready" : why.c_str());
        if (const char* f = std::getenv("PWR_COOP_CODE_FILE"))
            if (FILE* o = std::fopen(f, "w")) { std::fprintf(o, "%s\n", code.c_str()); std::fclose(o); }
    } else if (t == "resumed") {
        Log("back on the room service after %.0f s", Now() - ws_lost);
        ws_lost = 0;
        told_players = -1;
    } else if (t == "member") {
        const int seat = static_cast<int>(JInt(j, "id", 0));
        if (seat > 0 && LinkBySeat(seat) < 0) { const int i = LinkNew(); if (i >= 0) links[i].seat = seat; }
    } else if (t == "left") {   // (a player's service socket closed: before its link was up, it gave up)
        const int i = LinkBySeat(static_cast<int>(JInt(j, "id", 0)));
        if (i >= 0 && !links[i].up) LinkDrop(i, "");
    } else if (t == "signal") SignalCame(j);
    else if (t == "room") {
        std::string info;
        JStr(j, "info", info);
        if (info != kInfo) { End("That code is for another game's room."); return; }
        if (joining && !links[0].used) ServiceSend("{\"t\":\"join\"}");
    } else if (t == "joined") {   // a seat: this side makes the connection
        JIce(j);
        relay_ready = JTrue(j, "relay");
        if (set.mode == Relay && !relay_ready) { End("The private relay isn't available right now. Try Direct when possible."); return; }
        for (int i = 0; i < kLinks; i++) LinkDrop(i, "");
        const int i = LinkNew();   // (0)
        links[i].player = 0;
        links[i].pc = nr_pc_new(ice, nice, set.mode == Relay, true);
        if (!links[i].pc) End("The connection couldn't be made.");
    } else if (t == "error" || t == "closed") {
        JStr(j, "why", why);
        Log("the room service: %s", why.c_str());
        if (joining && links[0].used && links[0].up) return;   // (already connected: the link decides)
        if (joining && lost_since && Now() - lost_since < kRetryFor && why != "host-closed" && why != "expired") { ServiceClose(); retry_at = Now() + 3.0; return; }
        End(Words(why));
    }
}
void ServiceGone(const std::string& why) {
    nr_ws_close(ws);
    ws = 0;
    ws_open = false;
    if (hosting && created) {   // (the room waits a minute for its host; those connected play on)
        if (!ws_lost) { ws_lost = Now(); Log("the room service's connection dropped: reconnecting"); }
        ws_retry = Now() + 3.0;
        return;
    }
    if (joining && links[0].used) return;   // (connecting or connected already)
    Log("the room service can't be reached%s%s", why.empty() ? "" : ": ", why.c_str());
    if (joining && lost_since) { ws_role = NoRole; retry_at = Now() + 3.0; return; }
    if (hosting || joining) End(Words("unreachable"));
}

void Events() {
    nr_wake_drain();
    NrEvent e;
    while (nr_next(&e)) {
        const std::string text = e.text ? e.text : "";
        if (e.id && e.id == ws) {
            if (e.kind == NR_WS_OPEN) ws_open = true;
            else if (e.kind == NR_WS_TEXT) { ws_open = true; ServiceMessage(text); }
            else if (e.kind == NR_WS_CLOSED) ServiceGone(text);
        } else if (e.id && e.id == lobby) {
            if (e.kind == NR_WS_OPEN) { lobby_open = true; lobby_asked = 0; }
            else if (e.kind == NR_WS_CLOSED) { nr_ws_close(lobby); lobby = 0; lobby_open = false; }
            else if (e.kind == NR_WS_TEXT && text.find("\"rooms\":[") != std::string::npos) {
                std::vector<Room> found;
                for (size_t p = text.find("\"rooms\":[") + 8; found.size() < 50;) {
                    const size_t o = text.find('{', p), x = o == std::string::npos ? o : text.find('}', o);
                    if (x == std::string::npos) break;
                    const std::string obj = text.substr(o, x - o + 1);
                    Room r;
                    std::string info;
                    JStr(obj, "info", info);
                    if (JStr(obj, "code", r.code) && JStr(obj, "name", r.name) && info == kInfo) {
                        r.code = CleanCode(r.code);
                        r.name = CleanName(r.name);
                        r.players = static_cast<int>(JInt(obj, "players", 0));
                        r.max = static_cast<int>(JInt(obj, "max", 0));
                        if (!r.code.empty()) found.push_back(r);
                    }
                    p = x + 1;
                }
                std::lock_guard<std::mutex> g(lock);
                rooms = std::move(found);
                rooms_at = Now();
            }
        } else if (const int i = LinkByPc(e.id); i >= 0) {
            Link& l = links[i];
            if (e.kind == NR_PC_DESC) Signal(i, true, text);
            else if (e.kind == NR_PC_CAND) Signal(i, false, text);
            else if (e.kind == NR_CH_OPEN) {
                l.open |= 1 << e.value;
                if (l.open == 3 && !l.up) {
                    l.up = true;
                    l.seat = 0;   // (the service gives the seat to the next one)
                    l.heard = Now();
                    char r[16] = "";
                    int rtt = -1;
                    nr_pc_route(l.pc, r, sizeof r, &rtt);
                    l.route = r;
                    Log("a link is up after %.0f ms (%s)", 1000 * (Now() - l.made), r);
                    if (joining) SayHello();
                }
            } else if (e.kind == NR_CH_MSG) Came(i, e.data, e.len);
            else if (e.kind == NR_CH_CLOSED || (e.kind == NR_PC_STATE && e.value >= 4)) {
                if (hosting) LinkDrop(i, "connection lost");
                else LostHost("closed");
            }
        }
        std::free(e.text);
        std::free(e.data);
    }
}

void Tick(double now) {
    if (hosting || joining) {
        for (int i = 0; i < kLinks; i++) {
            Link& l = links[i];
            if (!l.used) continue;
            if (!l.up) {   // (a connection that never came up)
                if (now - l.made > 25.0) {
                    if (hosting) LinkDrop(i, "");
                    else if (lost_since) LostHost("no connection");
                    else { End(set.mode == Direct ? "The connection couldn't be made. Try the private relay." : "The connection couldn't be made."); return; }
                }
                continue;
            }
            if (now - l.heard > kSilent && (hosting || in_room)) {
                if (hosting) LinkDrop(i, "no answer");
                else LostHost("no answer");
                continue;
            }
            if (now - l.pinged > 1.0) {
                auto m = Msg(Ping, 0);
                Put32(m, Clock());
                SendTo(i, m, false);
                l.pinged = now;
                if (l.pc) { char r[16] = ""; int rtt = -1; nr_pc_route(l.pc, r, sizeof r, &rtt); if (*r) l.route = r; }
                else l.route = "direct";
            }
        }
    }
    if (hosting) {
        { std::lock_guard<std::mutex> g(lock); roster[0].name = own_name; }
        if (now - roster_sent > 1.0) SendRoster();
        TellService();
        if (ws_retry && now >= ws_retry && !ws) {
            if (now - ws_lost > 70.0) { ws_retry = 0; created = false; Log("the room service stayed out of reach: no new players can join by the code"); problem = "The room service is out of reach: new players can't join until you host again."; }
            else { ws_retry = 0; ServiceOpen(HostRole, "/v1/host/" + code + "?token=" + token + "&proto=1"); created = true; }
        }
        if (!created && set.mode != Address && !ws_lost && now - ws_made > 20.0) End(Words("unreachable"));
    }
    if (joining) {
        if (lost_since && now - lost_since > kRetryFor) { End("The connection to the host was lost."); Notice("The connection to the host was lost"); return; }
        if (retry_at && now >= retry_at) { retry_at = 0; Rejoin(); return; }
        if (!in_room && links[0].used && links[0].up && now - hello_sent > 1.0) SayHello();
        if (in_room && now - hello_sent > 5.0) SayHello();   // (a name changed)
        if (!in_room && !lost_since && now - join_began > (set.mode == Address ? 12.0 : 40.0))
            End(set.mode == Address ? "No answer from that address. Is the host's room open, and the port reachable?" : "The host didn't answer.");
    }
    if (in_room && PlayersHere() > 1) {
        if (!links_told) links_told = now - 25.0;
        if (now - links_told >= 30.0) {
            links_told = now;
            std::string line;
            for (const Link& l : links) {
                if (!l.used || !l.up || l.player < 0) continue;
                line += (line.empty() ? "" : "; ") + roster[l.player].name + " " + (l.ping < 0 ? std::string("no answer yet") : std::to_string(l.ping) + " ms") +
                        (l.route.empty() ? "" : " (" + l.route + ")") + (now - l.heard > 2.0 ? ", silent for " + std::to_string(static_cast<int>(now - l.heard)) + " s" : "");
            }
            Log("%d players; %s", PlayersHere(), line.c_str());
        }
    }
    while (!late.empty()) {   // (PWR_COOP_DELAY: in order of their times)
        auto it = std::min_element(late.begin(), late.end(), [](const Late& a, const Late& b) { return a.at < b.at; });
        if (it->at > now) break;
        const Late m = *it;
        late.erase(it);
        SendNow(m.link, m.data.data(), static_cast<int>(m.data.size()), m.sure);
    }
    // the public list, while the menu shows it
    double wanted;
    { std::lock_guard<std::mutex> g(lock); wanted = any_since > 0 ? now : rooms_wanted; }
    if (any_since > 0) {   // Join any public room: the first list since it was asked for decides
        Room best;
        bool came;
        { std::lock_guard<std::mutex> g(lock); came = rooms_at > any_since; for (const Room& r : rooms) if ((r.max <= 0 || r.players < r.max) && r.players > best.players) best = r; }
        if (!best.code.empty()) {
            any_since = 0;
            where = best.code;
            Log("joining any public room: %s's (%d of %d players)", best.name.c_str(), best.players, best.max);
            StartJoin();
        } else if (came || now - any_since > 8.0 || !nr_available()) {
            Log("joining any public room: %s", came ? "none has space" : nr_available() ? "the room service did not answer in 8 s" : "no room codes in this build");
            any_since = 0;
            End(nr_available() ? "No public rooms right now: host one, or try again." : "This build has no online rooms: use LAN or address.");
        }
    }
    if (now - wanted < 4.0 && nr_available()) {
        if (!lobby && now - lobby_made > 5.0) {
            const char* other = std::getenv("PWR_COOP_SERVICE");
            lobby_made = now;
            lobby = nr_ws_open(((other && *other ? std::string(other) : std::string(kService)) + "/v1/lobby?game=" + kGame + "&proto=1").c_str());
        }
        if (lobby && lobby_open && now - lobby_asked > 4.0) { nr_ws_send(lobby, "{\"t\":\"list\"}"); lobby_asked = now; }
    } else if (lobby) { nr_ws_close(lobby); lobby = 0; lobby_open = false; }
}

void Requests() {
    Want want;
    { std::lock_guard<std::mutex> g(lock); want = request.want; request.want = Want::None; if (want == Want::None) return; }
    any_since = 0;
    End("");
    if (want == Want::Leave) return;
    { std::lock_guard<std::mutex> g(lock); set = request.s; where = request.where; own_name = CleanName(request.s.name); }
    if (want == Want::Any) {   // the public list asked for at once; Run() joins from it
        std::lock_guard<std::mutex> g(lock);
        any_since = Now();
        lobby_asked = 0;
        status.phase = Connecting;
        status.message = "Looking for a public room...";
        active.store(true);
        return;
    }
    if (want == Want::Host) StartHost();
    else StartJoin();
}
void SendOwn() {
    for (auto& box : outbox) {
        std::vector<uint8_t> state;
        { std::lock_guard<std::mutex> g(lock); state.swap(box); }
        if (state.empty() || !in_room) continue;
        auto m = Msg(StateMsg, self);
        m.insert(m.end(), state.begin(), state.end());
        for (int i = 0; i < kLinks; i++) if (links[i].used && links[i].up && links[i].player >= 0) SendTo(i, m, false);
    }
}

void Run() {
    while (!stopping.load()) {
        fd_set r;
        FD_ZERO(&r);
        Sock most = 0;
        const auto add = [&](Sock s) { if (s != BAD_SOCK) { FD_SET(s, &r); most = std::max(most, s); } };
        add(wake_rx);
        const intptr_t lib = nr_wake_socket();
        if (lib != -1) add(static_cast<Sock>(lib));
        add(udp);
        timeval tv{0, hosting || joining || lobby ? (late.empty() ? 100000 : 2000) : 500000};
        select(static_cast<int>(most) + 1, &r, nullptr, nullptr, &tv);
        char b[256];
        while (recv(wake_rx, b, sizeof b, 0) > 0) {}
        Requests();
        Events();
        for (int k = 0; udp != BAD_SOCK && k < 256; k++) {
            uint8_t d[kStateMax + 64];
            sockaddr_in from{};
            socklen_t fl = sizeof from;
            const int n = static_cast<int>(recvfrom(udp, reinterpret_cast<char*>(d), sizeof d, 0, reinterpret_cast<sockaddr*>(&from), &fl));
            if (n < 0) {
#ifdef _WIN32
                if (WSAGetLastError() == WSAECONNRESET) continue;   // (an earlier message reached a closed port)
#endif
                break;
            }
            int i = LinkByAddress(from);
            if (i < 0) {   // someone new: only a hello to a host makes a link
                if (!hosting || n < 4 || d[0] != kMagic || d[2] != Hello) continue;
                i = LinkNew();
                if (i < 0) continue;
                links[i].to = from;
                links[i].up = true;
            }
            Came(i, d, n);
        }
        SendOwn();
        Tick(Now());
        Publish();
    }
    End("");
    if (lobby) nr_ws_close(lobby);
    Publish();
}

void Start() {   // (any thread) the network thread, at the first need
    if (running.exchange(true)) return;
#ifdef _WIN32
    WSADATA w;
    WSAStartup(MAKEWORD(2, 2), &w);
#endif
    wake_rx = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    wake_tx = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    wake_addr.sin_family = AF_INET;
    wake_addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    bind(wake_rx, reinterpret_cast<sockaddr*>(&wake_addr), sizeof wake_addr);
    socklen_t n = sizeof wake_addr;
    getsockname(wake_rx, reinterpret_cast<sockaddr*>(&wake_addr), &n);
    NonBlocking(wake_rx);
    NonBlocking(wake_tx);
    worker = new std::thread(Run);
}
void Ask(Want want, const Settings& s, const std::string& to) {
    {
        std::lock_guard<std::mutex> g(lock);
        request.want = want;
        request.s = s;
        request.where = to;
        status.message.clear();
        if (want != Want::Leave) { status.phase = Connecting; active.store(true); }
    }
    Start();
    Wake();
}

}  // namespace

bool RoomsAvailable() { return nr_available(); }
std::string CleanName(const std::string& name) {
    std::string o;
    for (const char c : name) if (c >= 32 && c < 127 && o.size() < static_cast<size_t>(kNameMax)) o += c;
    while (!o.empty() && o.back() == ' ') o.pop_back();
    while (!o.empty() && o.front() == ' ') o.erase(o.begin());
    return o.empty() ? "Player" : o;
}
std::string CleanCode(const std::string& c) {
    std::string o;
    for (char ch : c) {
        if (ch >= 'a' && ch <= 'z') ch = static_cast<char>(ch - 32);
        if ((ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9')) o += ch;
    }
    return o.size() == 6 ? o : "";
}
void Host(const Settings& s) { Ask(Want::Host, s, ""); }
void Join(const Settings& s, const std::string& to) {
    const std::string at = s.mode == Address ? to : CleanCode(to);
    if (at.empty()) { std::lock_guard<std::mutex> g(lock); status.message = s.mode == Address ? "Type the host's address first." : "A room code is six letters and numbers."; return; }
    Ask(Want::Join, s, at);
}
void JoinAny(const Settings& s) { Ask(Want::Any, s, ""); }
void Leave() { if (running.load()) Ask(Want::Leave, Settings(), ""); }
void SetName(const std::string& name) {
    std::lock_guard<std::mutex> g(lock);
    own_name = CleanName(name);
}
Status GetStatus() { std::lock_guard<std::mutex> g(lock); return status; }
bool Active() { return active.load(std::memory_order_relaxed); }
int OthersHere() { return others.load(std::memory_order_relaxed); }
std::vector<Room> PublicRooms() {
    { std::lock_guard<std::mutex> g(lock); rooms_wanted = Now(); }
    Start();
    std::lock_guard<std::mutex> g(lock);
    return rooms;
}
void Send(const void* state, int size) {
    const auto* p = static_cast<const uint8_t*>(state);
    if (size <= 0 || size > kStateMax || p[0] >= kKinds) return;
    { std::lock_guard<std::mutex> g(lock); outbox[p[0]].assign(p, p + size); }
    Wake();
}
bool Take(int player, std::vector<uint8_t>& state) {
    if (player < 0 || player >= kPlayers) return false;
    std::lock_guard<std::mutex> g(lock);
    auto& q = inbox[player];
    if (q.empty()) return false;
    state = std::move(q.front());
    q.pop_front();
    return true;
}
std::string TakeNotice() {
    std::lock_guard<std::mutex> g(lock);
    if (notices.empty()) return "";
    std::string s = std::move(notices.front());
    notices.pop_front();
    return s;
}
void Shutdown() {
    if (running.load() && worker) {
        stopping.store(true);
        Wake();
        worker->join();
    }
    nr_shutdown();
}

}  // namespace CoopNet
