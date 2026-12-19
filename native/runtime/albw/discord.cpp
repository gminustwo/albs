// Discord Rich Presence: what the player is doing, on their Discord profile ("Exploring Hyrule, near Kakariko Village"),
// through the Discord app's local connection (its IPC: \\.\pipe\discord-ipc-N on Windows, the discord-ipc-N
// socket in the runtime or temporary folder elsewhere, Flatpak's and Snap's included). No library: the protocol is a
// frame of an opcode, a length and JSON (0 handshake, 1 a command, 2 close, 3 ping, 4 pong). Nothing goes anywhere but
// the Discord app on this computer, and only while the player's "Discord Rich Presence" setting is on.
//   - the launcher: "In the launcher"; it lets go while the game runs (albw_discord_hold), whose own connection shows it;
//   - the game: the title, the file select, or where Link is (screen.cpp albw_presence: the area the game holds itself),
//     with the time since the game started.
// The name and the picture shown are the application's own, as set on Discord's developer portal.
// A connection lost or not there (Discord closed, not installed) is looked for again every 20 s. The log says when it
// connects, what it shows and why it stopped; never the Discord account's name. The Android app has none of it.
// Tests: ALBW_NO_DISCORD=1 leaves Discord alone; ALBW_DISCORD_PIPE=<name> connects to that pipe (a path elsewhere) and to
// no other: a stand-in for the Discord app.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#ifdef _WIN32
#include <windows.h>
#elif !defined(__ANDROID__) && !defined(__SWITCH__)
#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#endif
#include "albw.h"
#include "albw/overlay.h"

#ifndef ALBW_UPDATE_REPO
#define ALBW_UPDATE_REPO "gminustwo/albs"
#endif
#ifndef ALBW_DISCORD_APP_ID
#define ALBW_DISCORD_APP_ID ""
#endif
#ifndef ALBW_DISCORD_INVITE
#define ALBW_DISCORD_INVITE ""
#endif

namespace {

#if !defined(__ANDROID__) && !defined(__SWITCH__)

std::string Json(const std::string& s) {
    std::string out = "\"";
    for (unsigned char c : s) {
        if (c == '"' || c == '\\') { out += '\\'; out += static_cast<char>(c); }
        else if (c < 0x20) { char b[8]; std::snprintf(b, sizeof b, "\\u%04x", c); out += b; }
        else out += static_cast<char>(c);
    }
    return out + "\"";
}

// ---- the connection to the Discord app ----
enum Op : uint32_t { Handshake = 0, Frame = 1, Close = 2, Ping = 3, Pong = 4 };

struct Connection {
#ifdef _WIN32
    HANDLE pipe = INVALID_HANDLE_VALUE;
    bool Open() const { return pipe != INVALID_HANDLE_VALUE; }
#else
    int fd = -1;
    bool Open() const { return fd >= 0; }
#endif
    std::string in;   // bytes read, not yet a whole frame

    void Shut() {
#ifdef _WIN32
        if (pipe != INVALID_HANDLE_VALUE) CloseHandle(pipe);
        pipe = INVALID_HANDLE_VALUE;
#else
        if (fd >= 0) close(fd);
        fd = -1;
#endif
        in.clear();
    }

    bool Connect() {
        const char* test = std::getenv("ALBW_DISCORD_PIPE");   // (a stand-in for the Discord app: that one only)
#ifdef _WIN32
        if (test) {
            pipe = CreateFileA((std::string("\\\\.\\pipe\\") + test).c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
            return Open();
        }
        for (int i = 0; i < 10; ++i) {
            wchar_t name[64];
            std::swprintf(name, 64, L"\\\\.\\pipe\\discord-ipc-%d", i);
            pipe = CreateFileW(name, GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
            if (pipe != INVALID_HANDLE_VALUE) return true;
        }
        return false;
#else
        // the runtime folder, else the temporary ones; the app there, or as Flatpak (Discord, Vesktop) or Snap runs it
        std::vector<std::string> bases;
        for (const char* var : {"XDG_RUNTIME_DIR", "TMPDIR", "TMP", "TEMP"})
            if (const char* v = std::getenv(var); v && *v) bases.emplace_back(v);
        bases.emplace_back("/tmp");
        static constexpr const char* Subfolders[] = {"", "app/com.discordapp.Discord/", "app/dev.vencord.Vesktop/",
                                                     "snap.discord/", ".flatpak/com.discordapp.Discord/xdg-run/",
                                                     "app/com.discordapp.DiscordCanary/", "snap.discord-canary/"};
        for (const auto& base : bases)
            for (const char* sub : Subfolders)
                for (int i = 0; i < 10; ++i) {
                    std::string path = base;
                    if (path.back() != '/') path += '/';
                    path += std::string(sub) + "discord-ipc-" + std::to_string(i);
                    if (test) path = test;
                    sockaddr_un address{};
                    address.sun_family = AF_UNIX;
                    if (path.size() >= sizeof address.sun_path) continue;
                    std::memcpy(address.sun_path, path.c_str(), path.size() + 1);
                    const int s = socket(AF_UNIX, SOCK_STREAM, 0);
                    if (s < 0) return false;
#ifdef __APPLE__
                    const int one = 1;
                    setsockopt(s, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one);
#endif
                    if (connect(s, reinterpret_cast<sockaddr*>(&address), sizeof address) == 0) {
                        fd = s;
                        return true;
                    }
                    close(s);
                }
        return false;
#endif
    }

    bool Send(uint32_t op, const std::string& json) {
        std::string frame(8, '\0');
        const uint32_t length = static_cast<uint32_t>(json.size());
        std::memcpy(&frame[0], &op, 4);   // (little-endian: every platform here)
        std::memcpy(&frame[4], &length, 4);
        frame += json;
        std::size_t done = 0;
        while (done < frame.size()) {
#ifdef _WIN32
            DWORD n = 0;
            if (!WriteFile(pipe, frame.data() + done, static_cast<DWORD>(frame.size() - done), &n, nullptr) || !n) {
                Shut();
                return false;
            }
#else
#ifdef MSG_NOSIGNAL
            const ssize_t n = send(fd, frame.data() + done, frame.size() - done, MSG_NOSIGNAL);
#else
            const ssize_t n = send(fd, frame.data() + done, frame.size() - done, 0);
#endif
            if (n <= 0) {
                Shut();
                return false;
            }
#endif
            done += static_cast<std::size_t>(n);
        }
        return true;
    }

    // What has come in, without waiting (up to `wait_ms` for the first byte); false once the connection is gone
    bool Read(int wait_ms) {
        char buf[4096];
        for (int waited = 0;;) {
#ifdef _WIN32
            DWORD available = 0;   // (only this thread uses the pipe: no read of its own is pending behind this)
            if (!PeekNamedPipe(pipe, nullptr, 0, nullptr, &available, nullptr)) { Shut(); return false; }
            if (available) {
                DWORD n = 0;
                if (!ReadFile(pipe, buf, std::min<DWORD>(available, sizeof buf), &n, nullptr) || !n) { Shut(); return false; }
                in.append(buf, n);
                continue;
            }
#else
            pollfd p{fd, POLLIN, 0};
            const int ready = poll(&p, 1, 0);
            if (ready > 0) {
                const ssize_t n = recv(fd, buf, sizeof buf, 0);
                if (n <= 0) { Shut(); return false; }
                in.append(buf, static_cast<std::size_t>(n));
                continue;
            }
            if (ready < 0) { Shut(); return false; }
#endif
            if (waited >= wait_ms) return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
            waited += 20;
        }
    }

    // The next whole frame read, if one is there
    bool Next(uint32_t& op, std::string& json) {
        if (in.size() < 8) return false;
        uint32_t length;
        std::memcpy(&op, in.data(), 4);
        std::memcpy(&length, in.data() + 4, 4);
        if (length > (1u << 20)) { Shut(); return false; }   // not Discord's
        if (in.size() < 8 + length) return false;
        json = in.substr(8, length);
        in.erase(0, 8 + length);
        return true;
    }
};

// "key":"value" in a frame's JSON (the first one), for the log; "" when not there
std::string Field(const std::string& json, const char* key) {
    const std::string k = std::string("\"") + key + "\"";
    const auto at = json.find(k);
    if (at == std::string::npos) return {};
    auto v = json.find_first_not_of(" :", at + k.size());
    if (v == std::string::npos) return {};
    if (json[v] == '"') {
        const auto end = json.find('"', v + 1);
        return end == std::string::npos ? std::string{} : json.substr(v + 1, end - v - 1);
    }
    const auto end = json.find_first_of(",}", v);
    return json.substr(v, end == std::string::npos ? std::string::npos : end - v);
}

// ---- what is shown ----
struct Wanted {
    bool launcher = false;
    bool held = false;
    std::string details, state;   // the game's two lines (albw_presence); the second may be empty
};

std::mutex lock;
std::condition_variable wake;
Wanted wanted;
bool started = false, stopping = false;
std::thread worker;
std::int64_t start_time = 0;   // the program's start, for "elapsed"

bool Enabled() {
    return ALBW::GetOverlay().GetPlayerSettings().discord_presence;
}

// The activity's JSON and its words for the log, from what is wanted
std::string Activity(const Wanted& w, std::string& said) {
    const std::string details = w.launcher ? "In the launcher" : w.details.empty() ? "On the title screen" : w.details;
    const std::string state = w.launcher ? std::string{} : w.state;
    said = details + (state.empty() ? "" : ", " + state);
    std::string a = "{\"details\":" + Json(details);
    if (!state.empty()) a += ",\"state\":" + Json(state);
    if (!w.launcher && start_time) a += ",\"timestamps\":{\"start\":" + std::to_string(start_time) + "}";
    a += ",\"buttons\":[{\"label\":\"Get A Link Between Screens\",\"url\":" + Json("https://github.com/" ALBW_UPDATE_REPO) + "}";
    if (*ALBW_DISCORD_INVITE) a += ",{\"label\":\"Join the Discord\",\"url\":" + Json(ALBW_DISCORD_INVITE) + "}";
    a += "]}";
    return a;
}

std::string Command(const std::string& activity) {   // SET_ACTIVITY; no activity clears it
    static unsigned nonce = 0;
#ifdef _WIN32
    const unsigned long pid = GetCurrentProcessId();
#else
    const unsigned long pid = static_cast<unsigned long>(getpid());
#endif
    std::string args = "{\"pid\":" + std::to_string(pid);
    if (!activity.empty()) args += ",\"activity\":" + activity;
    return "{\"cmd\":\"SET_ACTIVITY\",\"args\":" + args + "},\"nonce\":\"" + std::to_string(++nonce) + "\"}";
}

void Work() {
    using Clock = std::chrono::steady_clock;
    Connection c;
    Clock::time_point next_try{}, last_sent{};
    std::string shown;          // the activity sent last ("" none)
    bool told_missing = false, told_off = false, told_taken = false;
    int failures = 0;           // handshakes refused in a row (a wrong application ID: looked for less often)
    for (;;) {
        Wanted w;
        {
            std::unique_lock hold{lock};
            wake.wait_for(hold, std::chrono::seconds(1));
            if (stopping) break;
            w = wanted;
        }
        const auto now = Clock::now();
        const bool enabled = Enabled() && !w.held;
        if (!enabled) {
            if (c.Open()) {
                c.Send(Frame, Command(""));
                c.Shut();
                std::fprintf(stderr, "discord: %s\n", w.held ? "the game shows its own Rich Presence: the launcher's cleared"
                                                             : "Rich Presence turned off: cleared");
            } else if (!told_off && !w.held) {
                std::fprintf(stderr, "discord: Rich Presence is off (the Game tab's Discord Rich Presence)\n");
            }
            told_off = !w.held;
            shown.clear();
            continue;
        }
        told_off = false;
        if (!c.Open()) {
            if (now < next_try) continue;
            next_try = now + std::chrono::seconds(failures >= 3 ? 120 : 20);
            if (!c.Connect()) {
                if (!told_missing) std::fprintf(stderr, "discord: no Discord app running on this computer (looked for every 20 s)\n");
                told_missing = true;
                continue;
            }
            // the handshake, then READY (or a close that says why not)
            bool ready = false;
            std::string why;
            if (c.Send(Handshake, "{\"v\":1,\"client_id\":" + Json(ALBW_DISCORD_APP_ID) + "}")) {
                for (int waited = 0; waited < 5000 && c.Open() && !ready && why.empty(); waited += 100) {
                    c.Read(100);
                    uint32_t op;
                    std::string json;
                    while (c.Next(op, json)) {
                        if (op == Frame && Field(json, "evt") == "READY") ready = true;
                        else if (op == Close || Field(json, "evt") == "ERROR") why = Field(json, "message") + " (" + Field(json, "code") + ")";
                    }
                }
            }
            if (!ready) {
                c.Shut();
                failures++;
                std::fprintf(stderr, "discord: the Discord app did not take the connection%s%s\n", why.empty() ? "" : ": ", why.c_str());
                continue;
            }
            failures = 0;
            told_missing = false;
            told_taken = false;
            shown.clear();
            std::fprintf(stderr, "discord: connected to the Discord app: Rich Presence on\n");
        }
        // what came in: pings answered, a close or an error said once
        if (!c.Read(0)) {
            std::fprintf(stderr, "discord: the Discord app closed the connection (looked for again in 20 s)\n");
            next_try = now + std::chrono::seconds(20);
            continue;
        }
        uint32_t op;
        std::string json;
        while (c.Next(op, json)) {
            if (op == Ping) c.Send(Pong, json);
            else if (op == Close) {
                std::fprintf(stderr, "discord: the Discord app closed the connection: %s\n", Field(json, "message").c_str());
                c.Shut();
            } else if (Field(json, "evt") == "ERROR") {
                static int told = 0;
                if (told++ < 5) std::fprintf(stderr, "discord: the Discord app refused the presence: %s (%s)\n",
                                             Field(json, "message").c_str(), Field(json, "code").c_str());
            } else if (Field(json, "cmd") == "SET_ACTIVITY" && !told_taken && !shown.empty()) {
                told_taken = true;   // (once a connection)
                std::fprintf(stderr, "discord: the Discord app shows it\n");
            }
        }
        if (!c.Open()) { next_try = now + std::chrono::seconds(20); continue; }
        std::string said;
        const std::string activity = Activity(w, said);
        // Discord takes 5 updates in 20 s: one every 4 s at most, the latest
        if (activity != shown && now - last_sent >= std::chrono::seconds(4)) {
            if (c.Send(Frame, Command(activity))) {
                shown = activity;
                last_sent = now;
                std::fprintf(stderr, "discord: showing \"%s\"\n", said.c_str());
            }
        }
    }
    if (c.Open()) {   // the end: the presence cleared (Discord also clears it when the connection closes)
        c.Send(Frame, Command(""));
        c.Read(200);
        c.Shut();
    }
}

void Change(const std::function<void(Wanted&)>& edit) {
    std::scoped_lock hold{lock};
    edit(wanted);
    wake.notify_one();
}

#endif // !__ANDROID__ && !__SWITCH__

} // namespace

#if defined(__ANDROID__) || defined(__SWITCH__)
extern "C" void albw_discord_start(int) {}
extern "C" void albw_discord_hold(int) {}
extern "C" void albw_discord_tick(void) {}
extern "C" void albw_discord_stop(void) {}
#else

extern "C" void albw_discord_start(int launcher) {
    if (!*ALBW_DISCORD_APP_ID || std::getenv("ALBW_NO_DISCORD")) return;   // (a build without an application; tests)
    std::scoped_lock hold{lock};
    if (started) return;
    started = true;
    wanted.launcher = launcher != 0;
    start_time = static_cast<std::int64_t>(std::time(nullptr));
    worker = std::thread(Work);
}

extern "C" void albw_discord_hold(int held) {
    Change([held](Wanted& w) { w.held = held != 0; });
}

extern "C" void albw_discord_tick(void) {
    {
        std::scoped_lock hold{lock};
        if (!started || wanted.launcher) return;
    }
    char details[128], state[128];
    albw_presence(details, sizeof details, state, sizeof state);
    std::scoped_lock hold{lock};
    if (wanted.details == details && wanted.state == state) return;
    wanted.details = details;
    wanted.state = state;
    wake.notify_one();
}

extern "C" void albw_discord_stop(void) {
    {
        std::scoped_lock hold{lock};
        if (!started) return;
        stopping = true;
        wake.notify_one();
    }
    if (worker.joinable()) worker.join();
}
#endif
