// alinkbetweenscreens's launcher: what the program shows when it is started on its own (no options). It is the settings menu
// (src/albw/overlay.cpp, the same as in play) with Play, the game file and the native code on its Game tab:
//   - the game file: the player's decrypted A Link Between Worlds dump (USA, Europe or Japan), typed in or chosen with the system's file dialog,
//     kept in user/albw/game-path.txt;
//   - the native code: the game's code recompiled from that dump (tools/albw/recomp/build_module.py, shipped in recomp/),
//     built once into user/albw/recomp/. The build tools (Python on Windows, or on Linux when the system has none; Zig;
//     capstone) are downloaded on the first build with curl, pinned by SHA-256, into user/albw/recomp-kit/, as the
//     emulator-based build's launcher does (its albw_recomp.cpp);
//   - Play: this program again, with --play and the display settings (settings.ini [native]), in the same folder; the
//     launcher hides until it ends and starts it again when its menu's Restart asks (exit code 75);
//   - updates: a newer release on GitHub, offered when the launcher starts and put in place of this installation's own
//     files (the updates section below);
//   - the direct start: once the native code is built, albs-direct.exe beside the program (alinkbetweenscreens-direct.sh
//     beside the AppImage, alinkbetweenscreens-direct.app beside alinkbetweenscreens.app) starts the game without the launcher (the
//     direct start section below); Skip the launcher (under Play) plays so when the program itself is started, and the
//     game's menu has Quit to the launcher there (PlayWithoutLauncher; --launcher opens the launcher all the same);
//   - saves: Import saves... brings the player's saves from a 3DS backup or another emulator's folder, in place of the
//     ones here (the saves section below).
// The user folder: beside the program (Windows and Linux, a portable folder, on Linux beside the AppImage; macOS when a
// user/ folder is beside alinkbetweenscreens.app), else, where that cannot be written, the system's (%LOCALAPPDATA%\alinkbetweenscreens,
// ~/.local/share/alinkbetweenscreens, ~/Library/Application Support/alinkbetweenscreens); ALBW_NATIVE_HOME overrides it.
// RecompLauncher (recomplauncher.com; recomplauncher.json at the top of the repository and of each release): it installs
// and updates aLinkBetweenScreens itself, so started by it (RECOMPLAUNCHER) the program never looks for releases and writes no
// direct start beside itself, and the user folder goes in the data folder it gives (RECOMPLAUNCHER_DATA: user/ in it).
// Its setup step is --prepare (the prepare section below), its Play --direct --game=<dump>.
// macOS (Apple Silicon): the program is alinkbetweenscreens.app (tools/package/macos.sh), the recompiler in its
// Contents/Resources/recomp/; the build tools are downloaded as on Linux, Python always (the system's python3 may be
// only the stub that asks to install Apple's developer tools).
// The Android app (native/android): the user folder is the app's on the shared storage (Android/data/<app>/files/user),
// which a PC reaches over USB. Nothing is built there: the PC's launcher builds the Android native code (Build for
// Android: build_module.py --target android-arm64, into user/albw/recomp-android/), which the player copies into the
// same folder of the app's, with the game file (found in the user folder). Play starts the app again as the game
// (android.c); there are no file dialogs, folders to open, updates or direct start there. On an Adreno GPU it has a GPU
// driver for the game (the GPU driver section below).
#include <algorithm>
#include <atomic>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <string_view>
#include <thread>
#include <vector>
#include <SDL.h>
#ifdef _WIN32
#include <windows.h>
#include <commdlg.h>
#include <shellapi.h>
#include <shobjidl.h>
#include <SDL_syswm.h>
#else
#include <fcntl.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#endif
#ifdef __APPLE__
#include <mach-o/dyld.h>
#endif
#ifdef __ANDROID__
#include <jni.h>
#include "android.h"
#include "user_move.h"
#endif
#ifdef __SWITCH__
#include "nx.h"
#endif
#include "dump.h"
#include "ini.h"
#include "mods.h"
#include "archipelago.h"
#include "randomizer_host.h"
#include "albw.h"
#include "albw/overlay.h"
#include "recomp_saves/recomp_saves_c.h"
#ifdef ALBW_HAVE_ZLIB
#include <zlib.h>   // (the randomizer's zip)
#endif

#ifndef ALBW_NATIVE_VERSION
#define ALBW_NATIVE_VERSION "dev"
#endif
#ifndef ALBW_UPDATE_REPO
#define ALBW_UPDATE_REPO "gminustwo/albs"
#endif
#ifndef ALBW_REPORT_CLIENT_ID
#define ALBW_REPORT_CLIENT_ID ""
#endif
#ifndef ALBW_DISCORD_INVITE
#define ALBW_DISCORD_INVITE ""
#endif

extern "C" {
int video_init(int scale);
void video_explain(const char* log);
int video_frame(void);
void video_shutdown(void);
void video_show(int on);
SDL_Window* video_window(void);
int video_option(const char* name, const char* value);
void albw_overlay_start(int fullscreen, int resolution, int vsync, int volume, int aniso, int fsr, int power_saving);
void albw_overlay_launcher(int on);
#ifdef __SWITCH__
void albw_overlay_launcher_done(void);
void video_keep_open(void);
#endif
void albw_overlay_reload(void);
void albw_mods_init(const char* user, const char* settings, const char* exe);
void video_keep_crashed_log(const char* log);
unsigned video_gpu_vendor(void);
const char* log_path(void);   // (log.c: this session's log in the game, "" in the launcher)
const char* stage_set(int who, const char* what);   // (main.c: the watchdog's stages; 0 the main thread, NULL idle)
#ifdef __ANDROID__
int video_game_ended_opening(void);
void video_forget_ended_opening(void);
#endif
}

namespace {

namespace fs = std::filesystem;
using Snapshot = ALBW::LauncherSnapshot;
using Code = Snapshot::Code;

#ifdef _WIN32
constexpr const char* Library = "albw_aot.dll";
#elif defined(__APPLE__)
constexpr const char* Library = "libalbw_aot.dylib";
#else
constexpr const char* Library = "libalbw_aot.so";
#endif

// ---- text and paths ----
std::string Utf8(const fs::path& p) {
    const auto s = p.u8string();
    return std::string(s.begin(), s.end());
}
fs::path FromUtf8(const std::string& s) { return fs::path(std::u8string(s.begin(), s.end())); }
#ifdef _WIN32
std::wstring Wide(const std::string& s) {
    if (s.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring w(static_cast<std::size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
    return w;
}
std::string Narrow(const std::wstring& w) {
    if (w.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(static_cast<std::size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}
#endif
std::string Lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
    return s;
}
std::string Trim(std::string s) {
    while (!s.empty() && (s.back() == '\r' || s.back() == '\n' || s.back() == ' ' || s.back() == '\t')) s.pop_back();
    std::size_t i = 0;
    while (i < s.size() && (s[i] == ' ' || s[i] == '\t')) i++;
    s.erase(0, i);
    if (s.size() >= 2 && s.front() == '"' && s.back() == '"') s = s.substr(1, s.size() - 2);   // pasted with quotes
    return s;
}
std::string ReadText(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}
bool WriteText(const fs::path& p, const std::string& text) {
    std::error_code e;
    fs::create_directories(p.parent_path(), e);
    std::ofstream f(p, std::ios::binary | std::ios::trunc);
    f << text;
    return static_cast<bool>(f);
}
// "key": "value" or "key": number in a flat JSON file
std::string JsonValue(const std::string& text, const char* key) {
    const auto at = text.find(std::string("\"") + key + "\"");
    if (at == std::string::npos) return {};
    auto v = text.find(':', at);
    if (v == std::string::npos) return {};
    v = text.find_first_not_of(" \t\r\n", v + 1);
    if (v == std::string::npos) return {};
    if (text[v] == '"') {
        const auto end = text.find('"', v + 1);
        return end == std::string::npos ? std::string{} : text.substr(v + 1, end - v - 1);
    }
    const auto end = text.find_first_of(",}\r\n", v);
    return Trim(text.substr(v, end == std::string::npos ? std::string::npos : end - v));
}
// A line as players may share it: the home folder written %USERPROFILE% (Windows) or ~, as the session logs write it
// (log.c). For launcher.log and what --prepare prints, which RecompLauncher shows and lets the player copy.
std::string HideHome(std::string s) {
#ifdef _WIN32
    const char* h = std::getenv("USERPROFILE");
    const std::string as = "%USERPROFILE%";
    const auto same = [](char a, char b) {
        if (a == '/') a = '\\';
        if (b == '/') b = '\\';
        return std::tolower(static_cast<unsigned char>(a)) == std::tolower(static_cast<unsigned char>(b));
    };
#else
    const char* h = std::getenv("HOME");
    const std::string as = "~";
    const auto same = [](char a, char b) { return a == b; };
#endif
    std::string home = h ? h : "";
    while (home.size() > 1 && (home.back() == '/' || home.back() == '\\')) home.pop_back();
    if (home.size() < 4) return s;   // ("/", "/" and a short name: nothing to hide)
    for (std::size_t at = 0; at + home.size() <= s.size();) {
        std::size_t i = 0;
        while (i < home.size() && same(s[at + i], home[i])) i++;
        if (i == home.size()) {
            s.replace(at, home.size(), as);
            at += as.size();
        } else {
            at++;
        }
    }
    return s;
}

// A line of the launcher's log (its stderr: launcher.log, or what --prepare prints), the home folder hidden: all of them go
// through here, as players attach the file to their reports (its settings' place and the update's commands showed the
// account's name: 2026-12-12, a report's log)
#if defined(__GNUC__)
__attribute__((format(printf, 1, 2)))
#endif
void Say(const char* format, ...) {
    va_list args, again;
    va_start(args, format);
    va_copy(again, args);
    const int n = std::vsnprintf(nullptr, 0, format, args);
    va_end(args);
    std::string line(n > 0 ? static_cast<std::size_t>(n) + 1 : 1, '\0');
    if (n > 0) std::vsnprintf(line.data(), line.size(), format, again);
    va_end(again);
    line.resize(n > 0 ? static_cast<std::size_t>(n) : 0);
    std::fputs(HideHome(line).c_str(), stderr);
}

std::string JsonEscape(const std::string& s) {
    std::string out;
    for (char c : s) {
        if (c == '\\' || c == '"') out += '\\';
        out += c;
    }
    return out;
}

fs::path ExePath() {
#ifdef _WIN32
    wchar_t buf[MAX_PATH * 4];
    const DWORD n = GetModuleFileNameW(nullptr, buf, static_cast<DWORD>(std::size(buf)));
    return fs::path(std::wstring(buf, n));
#elif defined(__APPLE__)
    char buf[4096];
    std::uint32_t n = sizeof buf;
    if (_NSGetExecutablePath(buf, &n) != 0) return {};
    std::error_code e;
    const fs::path p = fs::canonical(fs::path(buf), e);
    return e ? fs::path(buf) : p;
#else
    std::error_code e;
    return fs::read_symlink("/proc/self/exe", e);
#endif
}

#ifdef __APPLE__
// The app bundle this program is in (<name>.app, from its Contents/MacOS/), or empty when it is not in one (a build)
fs::path AppBundle() {
    const fs::path bundle = ExePath().parent_path().parent_path().parent_path();
    std::error_code e;
    return bundle.extension() == ".app" && fs::is_directory(bundle / "Contents", e) ? bundle : fs::path{};
}
#endif

bool Writable(const fs::path& dir) {
    std::error_code e;
    fs::create_directories(dir, e);
    const fs::path probe = dir / ".alinkbetweenscreens-write-test";
    { std::ofstream f(probe); if (!f) return false; }
    fs::remove(probe, e);
    return true;
}

// Started by RecompLauncher, which installs and updates this program (its RECOMPLAUNCHER=1)
bool UnderRecompLauncher() {
#ifdef __ANDROID__
    return false;
#else
    const char* v = std::getenv("RECOMPLAUNCHER");
    return v && *v && std::strcmp(v, "0") != 0;
#endif
}

// The folder that holds user/ (and that the game runs in)
fs::path DataRoot() {
    if (const char* home = std::getenv("ALBW_NATIVE_HOME"); home && *home) return FromUtf8(home);
#ifdef __ANDROID__
    return FromUtf8(albw_android_root());   // Android/data/<app>/files: reachable from a PC over USB
#else
    // RecompLauncher's data folder for the game ({data}: recompdata in the game's folder), which it keeps through
    // updates, moves and backs up with the game; on Linux it runs the AppImage unpacked, from usr/bin, which its
    // updates replace
    if (const char* data = std::getenv("RECOMPLAUNCHER_DATA"); data && *data) return FromUtf8(data);
#endif
    const fs::path exe_dir = ExePath().parent_path();
#ifdef __APPLE__
    {
        std::error_code e;
        const fs::path bundle = AppBundle();
        const fs::path beside = bundle.empty() ? exe_dir : bundle.parent_path();
        if (fs::is_directory(beside / "user", e)) return beside;   // portable: a user/ folder beside the app
        const char* h = std::getenv("HOME");
        return FromUtf8(h ? h : ".") / "Library" / "Application Support" / "alinkbetweenscreens";
    }
#endif
#ifdef _WIN32
    if (Writable(exe_dir / "user")) return exe_dir;   // portable, as the zip unpacks
    wchar_t buf[MAX_PATH];
    const DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", buf, MAX_PATH);
    return n ? fs::path(std::wstring(buf, n)) / "alinkbetweenscreens" : exe_dir;
#else
    // portable, as on Windows: user/ beside the AppImage (or the program), made there when it can be written
    if (const char* image = std::getenv("APPIMAGE"); image && *image) {
        const fs::path beside = FromUtf8(image).parent_path();
        if (Writable(beside / "user")) return beside;
    } else if (Writable(exe_dir / "user")) {
        return exe_dir;
    }
    if (const char* xdg = std::getenv("XDG_DATA_HOME"); xdg && *xdg) return FromUtf8(xdg) / "alinkbetweenscreens";
    const char* h = std::getenv("HOME");
    return FromUtf8(h ? h : ".") / ".local" / "share" / "alinkbetweenscreens";
#endif
}

// The recompiler shipped with the program: recomp/ beside it (Windows), ../share/alinkbetweenscreens/recomp (the AppImage),
// ../Resources/recomp (the macOS app), the source tree above a build folder (development), or ALBW_RECOMP_SCRIPTS
fs::path Scripts() {
    const fs::path rel = fs::path("tools") / "albw" / "recomp" / "build_module.py";
    const fs::path exe_dir = ExePath().parent_path();
    std::vector<fs::path> roots;
    if (const char* dev = std::getenv("ALBW_RECOMP_SCRIPTS"); dev && *dev) roots.push_back(FromUtf8(dev));
    roots.push_back(exe_dir / "recomp");
    roots.push_back(exe_dir / ".." / "share" / "alinkbetweenscreens" / "recomp");
    roots.push_back(exe_dir / ".." / "Resources" / "recomp");
    roots.push_back(exe_dir / "..");
    std::error_code e;
    for (const auto& r : roots)
        if (fs::is_regular_file(r / rel, e)) return fs::weakly_canonical(r / rel, e);
    return {};
}

// ---- SHA-256 (FIPS 180-4), for the downloads ----
std::string Sha256(const fs::path& path) {
    static constexpr std::uint32_t k[64] = {
        0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5, 0xd807aa98, 0x12835b01,
        0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc,
        0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da, 0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147,
        0x06ca6351, 0x14292967, 0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
        0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070, 0x19a4c116, 0x1e376c08,
        0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208,
        0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};
    std::uint32_t h[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
    const auto rotr = [](std::uint32_t x, int n) { return (x >> n) | (x << (32 - n)); };
    const auto block = [&](const unsigned char* p) {
        std::uint32_t w[64];
        for (int i = 0; i < 16; i++) w[i] = std::uint32_t{p[4 * i]} << 24 | std::uint32_t{p[4 * i + 1]} << 16 | std::uint32_t{p[4 * i + 2]} << 8 | p[4 * i + 3];
        for (int i = 16; i < 64; i++) {
            const std::uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
            const std::uint32_t s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
            w[i] = w[i - 16] + s0 + w[i - 7] + s1;
        }
        std::uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], hh = h[7];
        for (int i = 0; i < 64; i++) {
            const std::uint32_t t1 = hh + (rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25)) + ((e & f) ^ (~e & g)) + k[i] + w[i];
            const std::uint32_t t2 = (rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22)) + ((a & b) ^ (a & c) ^ (b & c));
            hh = g; g = f; f = e; e = d + t1; d = c; c = b; b = a; a = t1 + t2;
        }
        h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e; h[5] += f; h[6] += g; h[7] += hh;
    };
    std::ifstream file(path, std::ios::binary);
    if (!file) return {};
    std::vector<unsigned char> buf(1 << 20);
    std::uint64_t total = 0;
    unsigned char tail[128];
    std::size_t pending = 0;
    while (file) {
        file.read(reinterpret_cast<char*>(buf.data()), static_cast<std::streamsize>(buf.size()));
        std::size_t n = static_cast<std::size_t>(file.gcount()), i = 0;
        total += n;
        if (pending) {
            const std::size_t take = std::min(n, 64 - pending);
            std::memcpy(tail + pending, buf.data(), take);
            pending += take; i = take;
            if (pending == 64) { block(tail); pending = 0; }
        }
        for (; i + 64 <= n; i += 64) block(buf.data() + i);
        if (i < n) { std::memcpy(tail + pending, buf.data() + i, n - i); pending += n - i; }
    }
    tail[pending++] = 0x80;
    if (pending > 56) { std::memset(tail + pending, 0, 64 - pending); block(tail); pending = 0; }
    std::memset(tail + pending, 0, 56 - pending);
    for (int i = 0; i < 8; i++) tail[56 + i] = static_cast<unsigned char>((total * 8) >> (56 - 8 * i));
    block(tail);
    char out[65];
    for (int i = 0; i < 8; i++) std::snprintf(out + 8 * i, 9, "%08x", h[i]);
    return out;
}

// ---- child processes: the tools (no console, output read line by line or to a file) and the game ----
struct Child {
#ifdef _WIN32
    HANDLE process = nullptr, out = nullptr;
#else
    pid_t pid = -1;
    int out = -1;
#endif
};

#ifdef _WIN32
std::wstring Quote(const std::string& arg) {   // CommandLineToArgvW's rules
    std::wstring w = Wide(arg), q = L"\"";
    if (!w.empty() && w.find_first_of(L" \t\"") == std::wstring::npos) return w;
    std::size_t slashes = 0;
    for (wchar_t c : w) {
        if (c == L'\\') { slashes++; continue; }
        if (c == L'"') q.append(slashes * 2 + 1, L'\\');
        else q.append(slashes, L'\\');
        slashes = 0;
        q += c;
    }
    q.append(slashes * 2, L'\\');
    return q + L"\"";
}
#endif

// capture: stdout and stderr to a pipe (read with ReadLines); else to `log` (appended), or nowhere
bool Spawn(const std::vector<std::string>& argv, const fs::path& cwd, bool capture, const fs::path& log, bool tool,
           Child& child) {
#ifdef _WIN32
    std::wstring cmd;
    for (const auto& a : argv) { if (!cmd.empty()) cmd += L' '; cmd += Quote(a); }
    SECURITY_ATTRIBUTES sa{sizeof sa, nullptr, TRUE};
    HANDLE read = nullptr, write = nullptr;
    if (capture) {
        if (!CreatePipe(&read, &write, &sa, 0)) return false;
        SetHandleInformation(read, HANDLE_FLAG_INHERIT, 0);
    } else if (!log.empty()) {
        write = CreateFileW(log.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (write == INVALID_HANDLE_VALUE) write = nullptr;
    }
    HANDLE nul = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING, 0, nullptr);
    STARTUPINFOW si{};
    si.cb = sizeof si;
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = nul;
    si.hStdOutput = si.hStdError = write ? write : nul;
    PROCESS_INFORMATION pi{};
    const BOOL ok = CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, TRUE, tool ? CREATE_NO_WINDOW : 0, nullptr,
                                   cwd.empty() ? nullptr : cwd.c_str(), &si, &pi);
    if (write) CloseHandle(write);
    if (nul != INVALID_HANDLE_VALUE) CloseHandle(nul);
    if (!ok) { if (read) CloseHandle(read); return false; }
    CloseHandle(pi.hThread);
    child.process = pi.hProcess;
    child.out = read;
    return true;
#elif defined(__SWITCH__)
    (void)argv; (void)cwd; (void)capture; (void)log; (void)tool; (void)child;
    return false;   // no other programs on the Switch (Play starts the .nro again: albw_android_relaunch)
#else
    int fds[2] = {-1, -1};
    if (capture && pipe(fds)) return false;
    const pid_t pid = fork();
    if (pid < 0) { if (capture) { close(fds[0]); close(fds[1]); } return false; }
    if (pid == 0) {
        int out = -1;
        if (capture) out = fds[1];
        else if (!log.empty()) out = open(log.c_str(), O_WRONLY | O_CREAT | O_APPEND, 0644);
        if (out < 0) out = open("/dev/null", O_WRONLY);
        const int in = open("/dev/null", O_RDONLY);
        dup2(in, 0); dup2(out, 1); dup2(out, 2);
        if (capture) close(fds[0]);
        if (!cwd.empty() && chdir(cwd.c_str())) _exit(127);
        if (tool) unsetenv("LD_LIBRARY_PATH");   // the AppImage's libraries are not the tools'
        std::vector<char*> args;
        for (const auto& a : argv) args.push_back(const_cast<char*>(a.c_str()));
        args.push_back(nullptr);
        execvp(args[0], args.data());
        _exit(127);
    }
    if (capture) close(fds[1]);
    child.pid = pid;
    child.out = capture ? fds[0] : -1;
    return true;
#endif
}

// the captured output, a line at a time, until the process closes it
void ReadLines(Child& c, const std::function<void(const std::string&)>& line) {
    std::string pending;
    char buf[4096];
    for (;;) {
#ifdef _WIN32
        DWORD n = 0;
        if (!c.out || !ReadFile(c.out, buf, sizeof buf, &n, nullptr) || !n) break;
#else
        const ssize_t n = c.out >= 0 ? read(c.out, buf, sizeof buf) : -1;
        if (n <= 0) break;
#endif
        pending.append(buf, static_cast<std::size_t>(n));
        std::size_t end;
        while ((end = pending.find('\n')) != std::string::npos) {
            line(Trim(pending.substr(0, end)));
            pending.erase(0, end + 1);
        }
    }
    if (!pending.empty()) line(Trim(pending));
}

// -1 while running; the exit code once it ended. The process stays (its handle, its zombie) until Close, so Kill
// never reaches another process.
int Poll(Child& c, bool wait) {
#ifdef _WIN32
    if (!c.process) return -2;
    if (WaitForSingleObject(c.process, wait ? INFINITE : 0) != WAIT_OBJECT_0) return -1;
    DWORD code = 1;
    GetExitCodeProcess(c.process, &code);
    return static_cast<int>(code);
#elif defined(__SWITCH__)
    (void)c; (void)wait;
    return -2;
#else
    if (c.pid < 0) return -2;
    siginfo_t info{};
    if (waitid(P_PID, static_cast<id_t>(c.pid), &info, WEXITED | WNOWAIT | (wait ? 0 : WNOHANG)) != 0) return -2;
    if (info.si_pid == 0) return -1;
    return info.si_code == CLD_EXITED ? info.si_status : 128 + info.si_status;
#endif
}

void Close(Child& c) {
#ifdef _WIN32
    if (c.process) CloseHandle(c.process);
    if (c.out) CloseHandle(c.out);
    c.process = c.out = nullptr;
#elif defined(__SWITCH__)
    (void)c;
#else
    if (c.pid > 0) waitpid(c.pid, nullptr, 0);
    if (c.out >= 0) close(c.out);
    c.pid = -1;
    c.out = -1;
#endif
}

void Kill(Child& c) {
#ifdef _WIN32
    if (c.process) TerminateProcess(c.process, 1);
#elif defined(__SWITCH__)
    (void)c;
#else
    if (c.pid > 0) kill(c.pid, SIGTERM);
#endif
}

// ---- the build tools: each from its own project, pinned by SHA-256 (as albw_recomp.cpp) ----
struct Download {
    const char* what;
    const char* url;
    const char* sha256;
    std::uint64_t size;   // for the progress; 0 when unknown
    const char* file;
};
constexpr int KitVersion = 2;   // 2: Zig keeps the Android app's C headers (build_module.py ZIG_HEADERS_ANDROID)
#ifdef _WIN32
constexpr Download Downloads[] = {
    {"Python 3.12", "https://www.python.org/ftp/python/3.12.10/python-3.12.10-embed-amd64.zip",
     "4acbed6dd1c744b0376e3b1cf57ce906f9dc9e95e68824584c8099a63025a3c3", 11133606, "python.zip"},
    {"Zig 0.15.2", "https://ziglang.org/download/0.15.2/zig-x86_64-windows-0.15.2.zip",
     "3a0ed1e8799a2f8ce2a6e6290a9ff22e6906f8227865911fb7ddedc3cc14cb0c", 92614574, "zig.zip"},
    {"capstone 5.0.9",
     "https://files.pythonhosted.org/packages/50/e6/6f06fdb6a9ed32b2f7cd9c036b92d5324112c3ef7080f2c71efc367d40dd/capstone-5.0.9-py3-none-win_amd64.whl",
     "732cedbbb56d42e723f14d7af6387f1454194a820b4b96b56d1e53f865ef85d0", 1273459, "capstone.whl"},
};
constexpr const char* ZigArchive = "zig.zip";
#elif defined(__APPLE__)
constexpr Download Downloads[] = {   // Apple Silicon
    {"Python 3.12",
     "https://github.com/astral-sh/python-build-standalone/releases/download/20261009/cpython-3.12.15%2B20261009-aarch64-apple-darwin-install_only_stripped.tar.gz",
     "233f8e15255b3e1d1fd47ea5dd5230dfed803f371138e896e54d98c60ae19f6f", 25030095, "python.tar.gz"},
    {"Zig 0.15.2", "https://ziglang.org/download/0.15.2/zig-aarch64-macos-0.15.2.tar.xz",
     "3cc2bab367e185cdfb27501c4b30b1b0653c28d9f73df8dc91488e66ece5fa6b", 50635984, "zig.tar.xz"},
    {"capstone 5.0.9",
     "https://files.pythonhosted.org/packages/42/9a/4eecfbc94961cda70301fd13de69042be1943bee456e37bc1369840601b1/capstone-5.0.9-py3-none-macosx_11_0_arm64.whl",
     "fc269c5082e17d7f9f265cd6980e2fdc6ab572df913951d76db0357e06b8001d", 1202361, "capstone.whl"},
};
constexpr const char* ZigArchive = "zig.tar.xz";
#elif defined(__aarch64__)
constexpr Download Downloads[] = {   // AArch64 Linux
    // only when the system has no Python 3.8 or newer
    {"Python 3.12",
     "https://github.com/astral-sh/python-build-standalone/releases/download/20261009/cpython-3.12.15%2B20261009-aarch64-unknown-linux-gnu-install_only_stripped.tar.gz",
     "2e1ba0e7f22e01c534caebf7f09e7820322bc0d055271d3434af671e8400f96f", 0, "python.tar.gz"},
    {"Zig 0.15.2", "https://ziglang.org/download/0.15.2/zig-aarch64-linux-0.15.2.tar.xz",
     "958ed7d1e00d0ea76590d27666efbf7a932281b3d7ba0c6b01b0ff26498f667f", 49471996, "zig.tar.xz"},
    {"capstone 5.0.9",
     "https://files.pythonhosted.org/packages/45/d9/dbeadb9fcd461e608ce79b1cb647fed6baa812fa6e1c68b0ba5ef81291af/capstone-5.0.9-py3-none-manylinux_2_17_aarch64.manylinux2014_aarch64.whl",
     "41772ad0c71aa5d3e97d541e802593c2e71fb94ac7e20d4202f97ce2a3eb8ed5", 1461016, "capstone.whl"},
};
constexpr const char* ZigArchive = "zig.tar.xz";
#else
constexpr Download Downloads[] = {
    // only when the system has no Python 3.8 or newer (SteamOS and most desktops have one)
    {"Python 3.12",
     "https://github.com/astral-sh/python-build-standalone/releases/download/20261009/cpython-3.12.15%2B20261009-x86_64-unknown-linux-gnu-install_only_stripped.tar.gz",
     "ffa8f85f1b56e88b687f08d743d817015524b86a9365fd921243132b80f1a36d", 0, "python.tar.gz"},
    {"Zig 0.15.2", "https://ziglang.org/download/0.15.2/zig-x86_64-linux-0.15.2.tar.xz",
     "02aa270f183da276e5b5920b1dac44a63f1a49e55050ebde3aecc9eb82f93239", 53733924, "zig.tar.xz"},
    {"capstone 5.0.9",
     "https://files.pythonhosted.org/packages/d1/39/17747862222bb062e86b501f1f148d5ff589b77908b080d30f7f085cbfb7/capstone-5.0.9-py3-none-manylinux_2_17_x86_64.manylinux2014_x86_64.whl",
     "273fd8d747d2e35c88f91450be51a603ecfaafb00d96d9f315dcb8689c86193e", 1485316, "capstone.whl"},
};
constexpr const char* ZigArchive = "zig.tar.xz";
#endif

std::string SystemTool(const char* name) {
#ifdef _WIN32
    wchar_t dir[MAX_PATH];
    const UINT n = GetSystemDirectoryW(dir, MAX_PATH);   // curl.exe and tar.exe come with Windows 10 and 11
    const fs::path p = fs::path(std::wstring(dir, n)) / (std::string(name) + ".exe");
    std::error_code e;
    return fs::is_regular_file(p, e) ? Utf8(p) : std::string{};
#else
    return name;   // found in PATH by execvp
#endif
}

// ---- the launcher's state ----
struct State {
    std::mutex lock;
    fs::path root, user, settings;
    std::string game, game_note;
    Code code = Code::Missing;
    std::string code_note;
    float progress = -1.f;
    bool building = false, cancel = false;
    std::thread worker;
    Child tool;           // the build's current process
    bool playing = false;
    Child game_process;
    bool quit = false;
    bool dirty = true;    // the overlay's snapshot needs updating
    // a newer release (the updates section below)
    Snapshot::Update update = Snapshot::Update::None;
    std::string update_version, update_note, update_page, update_url, update_sha256;
    std::uint64_t update_size = 0;
    float update_progress = -1.f;
    bool update_installable = false;
    std::thread update_checker, update_worker;
    Child update_tool;       // the update's current process (curl, tar): stopped when the launcher closes
    fs::path restart_into;   // after the window closes: this program's new version (an update)
    std::string direct;      // the direct start's program, written beside this one (its file name), or empty
    bool android_build = false;   // the build under way is the Android app's (Build for Android)
    Code code_before = Code::Missing;   // the native code's state before it, shown again after it
    std::string android_note;     // the Android build's result: where it is, or what failed
    // save import (the saves section below)
    Snapshot::Saves saves = Snapshot::Saves::Idle;
    fs::path saves_from;          // the saves found, waiting for the player's confirmation
    std::string saves_detail, saves_note, coop_note;
    std::thread saves_worker;     // the search
#ifdef __ANDROID__
    // the game's GPU driver (the GPU driver section below)
    bool gpu_driver_option = false;       // an Adreno GPU: the choice is offered
    std::vector<std::pair<std::string, std::string>> gpu_drivers;   // installed: folder name, name shown
    std::string gpu_driver;               // the chosen one's folder name; empty: the system's
    std::string gpu_driver_note;          // an install's or a removal's result, or why the game went back to the system's
    bool gpu_driver_bad = false;          // the note is a failure
    bool installed = false;               // AlbwActivity finished an install (or the picker was closed): installed_id, _note
    std::string installed_id, installed_note;
    // a file chosen with the system's file picker and copied in (#27): the game file (0) or the native code (1)
    int import_what = 0;                  // the copy under way or last done
    float import_progress = -1.f;         // 0..1 while it is under way (0 when its size is not known), else -1
    std::string import_note;              // its progress, or how it ended
    bool import_bad = false;              // the note is a failure
    bool imported = false;                // AlbwActivity finished a copy (or the picker was closed): imported_*
    int imported_what = 0;
    std::string imported_path, imported_note;
    bool game_ended_opening = false;      // the last start was the game's and ended while opening the graphics (Setup)
    // the user folder's place (the user folder's place section below)
    std::string place_sd;                 // the SD card's folder for the app, empty when there is none
    Snapshot::Place place = Snapshot::Place::Idle;
    std::string place_note;
    bool place_bad = false;
    float place_progress = -1.f;
    std::thread place_worker;             // the move
    bool place_restart = false;           // moved: the launcher starts again, in the new place
#endif
    // bug reports (the bug reports section below)
    std::vector<Snapshot::SessionLog> report_logs;
    Snapshot::Report report = Snapshot::Report::Idle;
    std::string report_code, report_code_page, report_note, report_issue;
    std::string report_token;     // the GitHub sign-in's, in memory only: never written to a file or a log
    std::map<std::string, std::string> report_gists;   // logs uploaded this session: their gists' pages (a retry's)
    bool report_cancel = false;
    std::thread report_worker;
    Child report_tool;            // the request under way (curl): stopped when the launcher closes
    bool in_game = false;         // the game's process (albw_report_game_start): its menu has the REPORT tab
} S;

void WriteDirect();   // the direct start section

// The native code: recomp/ here, recomp-android/ in the Android app (the PC's Build for Android makes that folder,
// which the player copies over with its module.json)
#if defined(__ANDROID__) || defined(__SWITCH__)   // (the Switch runs the Android app's native code: the same AArch64 code)
constexpr const char* CodeFolder = "recomp-android";
#else
constexpr const char* CodeFolder = "recomp";
#endif
fs::path KitFolder() { return S.user / "albw" / "recomp-kit"; }
fs::path LibraryPath() { return S.user / "albw" / CodeFolder / Library; }

void Log(const std::string& text) {
    std::ofstream f(S.user / "albw" / "recomp-build.log", std::ios::binary | std::ios::app);
    f << text;
}

// --prepare (RecompLauncher's setup step, the prepare section below): the build's status also goes to stdout, as its
// "progress <0..1> <text>" lines, the fraction for the whole step: the build tools' downloads up to 0.2, the
// recompiler's steps after 0.25 (build_module.py: "Step a of b", and the compile's files)
bool preparing = false;
void PrepareLine(const std::string& note, float progress) {
    static float overall = 0.f;
    static std::string last;
    const float part = progress >= 0.f ? std::min(progress, 1.f) : 0.f;
    int a = 0, b = 0;
    float at = overall;
    if (std::sscanf(note.c_str(), "Step %d of %d", &a, &b) == 2 && a >= 1 && b >= a)
        at = 0.25f + 0.75f * (static_cast<float>(a - 1) + part) / static_cast<float>(b);
    else if (note.rfind("Downloading", 0) == 0) at = 0.02f + 0.18f * part;
    else if (note.rfind("Unpacking", 0) == 0) at = 0.21f;
    else if (note.rfind("Starting the recompiler", 0) == 0 || note.rfind("Reading the compressed", 0) == 0) at = 0.24f;
    overall = std::max(overall, std::min(at, 0.99f));   // (1 only when it is done)
    char line[640];
    std::snprintf(line, sizeof line, "progress %.3f %s", overall, HideHome(note).c_str());
    if (line == last) return;   // (a download's size, polled every 250 ms)
    last = line;
    std::printf("%s\n", line);
    std::fflush(stdout);
}

void Status(const std::string& note, float progress = -1.f) {
    if (preparing) PrepareLine(note, progress);
    std::scoped_lock lock{S.lock};
    S.code_note = note;
    S.progress = progress;
    S.dirty = true;
}

// The game file's problems (none: "")
std::string CheckGame(const std::string& path) {
    if (path.empty()) return {};
    std::error_code e;
    const fs::path p = FromUtf8(path);
    if (!fs::is_regular_file(p, e)) return "There is no file there.";
    if (fs::file_size(p, e) < (16u << 20)) return "This file is too small to be the game.";
    DumpFile* d = dump_open(path.c_str());   // a compressed one (.zcci) must be whole: its frames' table is at the end
    if (!d) return "This file cannot be read (a compressed game file that is damaged or incomplete?).";
    unsigned char h[0x200];
    std::uint64_t ncch = 0;
    int plain = 0;
    const bool read = dump_ncch(d, h, &ncch, &plain) == 0;
    dump_close(d);
    if (!read) return "This is not a 3DS game file.";
    std::uint64_t program = 0;
    for (int i = 7; i >= 0; i--) program = program << 8 | h[0x118 + i];
    const int release = dump_release_of(program);
    if (release < 0)
        return "This is another 3DS game, or another release of it: A Link Between Screens takes The Legend of Zelda: A Link Between Worlds "
               "(USA, Europe or Japan).";
    if (!plain) return "This game file is encrypted: decrypt it first (the readme says how).";
    g_release = release;   // (the native code must be built from this release: CheckCode)
    return {};
}

// A compressed game file (.zcci, .zcxi: Azahar's Z3DS) for the recompiler, which reads the image itself and has no
// zstd: the start of the image, decompressed, up to the end of its ExeFS (the headers, the exheader and the game's
// code: a few MB), written to `out`. "" when done.
std::string WriteImageStart(DumpFile* d, const fs::path& out) {
    constexpr std::uint64_t Media = 0x200;
    unsigned char h[0x200];
    std::uint64_t ncch = 0;
    const auto le32 = [](const unsigned char* p) { return std::uint32_t{p[0]} | std::uint32_t{p[1]} << 8 | std::uint32_t{p[2]} << 16 | std::uint32_t{p[3]} << 24; };
    if (dump_read(d, 0, h, sizeof h)) return "The compressed game file cannot be read.";
    if (!std::memcmp(h + 0x100, "NCSD", 4)) {
        ncch = le32(h + 0x120) * Media;
        if (dump_read(d, ncch, h, sizeof h)) return "The compressed game file cannot be read.";
    }
    if (std::memcmp(h + 0x100, "NCCH", 4)) return "The compressed file is not a 3DS game.";
    const std::uint64_t end = ncch + std::max<std::uint64_t>(0x200 + 0x800, std::uint64_t{le32(h + 0x1A0)} * Media + std::uint64_t{le32(h + 0x1A4)} * Media);
    if (end > dump_size(d) || end > (256u << 20)) return "The compressed game file is damaged.";
    std::ofstream f(out, std::ios::binary | std::ios::trunc);
    std::vector<char> buf(1 << 20);
    for (std::uint64_t at = 0; at < end && f; at += buf.size()) {
        const std::size_t n = static_cast<std::size_t>(std::min<std::uint64_t>(buf.size(), end - at));
        if (dump_read(d, at, buf.data(), n)) return "The compressed game file cannot be read.";
        f.write(buf.data(), static_cast<std::streamsize>(n));
    }
    return f ? std::string{} : "Could not write " + Utf8(out) + ".";
}

#ifdef __ANDROID__
// #58: on an Odin 3 (Android 13), a recomp-android folder copied in from a PC stayed "Not built yet" in 2.0.8, and the
// player's file manager needed root to open it, though not user/albw. A folder made by a PC's copy can belong to
// another owner than this app, while a file copied into a folder of the app's own (the game file, in user/) can be
// read. So the app makes the folder itself, and a PC's copy of the folder goes into that one (Windows merges a folder
// into one of the same name); a copy dropped inside it (recomp-android/recomp-android) is moved up. Whether the native
// code can be read; what was found goes to launcher.log once for each change, and `note` says what to do when Android
// doesn't let the app read it.
bool CodeReadable(std::string& note) {
    std::error_code e;
    const fs::path dir = S.user / "albw" / CodeFolder, inner = dir / CodeFolder;
    if (!fs::exists(dir, e)) fs::create_directories(dir, e);
    if (fs::is_regular_file(inner / Library, e) && !fs::exists(LibraryPath(), e)) {
        for (const char* name : {Library, "module.json"}) {
            std::error_code m;
            fs::rename(inner / name, dir / name, m);
            if (m) fs::copy_file(inner / name, dir / name, fs::copy_options::overwrite_existing, m);
            Say("launcher: %s moved up from %s%s\n", name, Utf8(inner).c_str(), m ? (": " + m.message()).c_str() : "");
        }
    }
    const std::string lib = Utf8(LibraryPath()), folder = Utf8(dir);
    std::string seen;
    struct stat ls{}, ds{};
    bool denied = false;
    if (!stat(lib.c_str(), &ls) && S_ISREG(ls.st_mode) && !access(lib.c_str(), R_OK)) {}
    else if (stat(folder.c_str(), &ds)) seen = "no " + folder + " (" + std::strerror(errno) + ")";
    else {
        const int err = stat(lib.c_str(), &ls) ? errno : S_ISREG(ls.st_mode) && access(lib.c_str(), R_OK) ? errno : 0;
        char who[96];
        std::snprintf(who, sizeof who, "owner %u, mode %03o; this app is %u", static_cast<unsigned>(ds.st_uid),
                      static_cast<unsigned>(ds.st_mode & 0777), static_cast<unsigned>(getuid()));
        seen = std::string(Library) + ": " + (err ? std::strerror(err) : "not a file") + " (the folder's " + who + "; in it:";
        std::error_code l;
        int n = 0;
        for (fs::directory_iterator it(dir, l), end; !l && it != end && n < 8; it.increment(l), n++) seen += " " + Utf8(it->path().filename());
        seen += l ? " cannot be listed, " + l.message() + ")" : n ? ")" : " nothing)";
        denied = err == EACCES || err == EPERM || l == std::errc::permission_denied || l == std::errc::operation_not_permitted;
    }
    static std::string told = "-";
    if (seen != told) {
        if (!seen.empty()) Say("launcher: native code: %s\n", seen.c_str());
        told = seen;
    }
    if (denied)
        note = "Android doesn't let A Link Between Screens read the recomp-android folder copied in. From the PC, delete that folder: "
               "A Link Between Screens then makes an empty one of its own in its place (press F5 on the PC to see it). Copy the two "
               "files from the PC's recomp-android folder, libalbw_aot.so and module.json, into that one.";
    return seen.empty();
}
#endif

// The native code's state, from module.json beside it
void CheckCode() {
    std::error_code e;
    Code code = Code::Missing;
    std::string note;
#ifdef __ANDROID__
    const bool readable = CodeReadable(note);
#else
    const bool readable = true;
#endif
    if (readable && fs::is_regular_file(LibraryPath(), e)) {
        const std::string json = ReadText(S.user / "albw" / CodeFolder / "module.json");
        const std::string runtime = JsonValue(json, "runtime_sha256"), built = JsonValue(json, "built");
        code = runtime == ALBW_AOT_RUNTIME_SHA256 ? Code::Ready : Code::Outdated;
        if (!built.empty()) note = "Built " + built + (code == Code::Ready ? "." : " for another version of alinkbetweenscreens.");
        // made from the game file's release (USA, Europe, Japan): another's code does not fit it (the game refuses it,
        // dispatch.cpp). Built before alinkbetweenscreens knew more than one: the USA release's
        const std::string made = JsonValue(json, "program_id");
        const int made_for = made.empty() ? ALBW_USA : dump_release_of(std::strtoull(made.c_str(), nullptr, 16));
        if (code == Code::Ready && made_for != g_release) {
            code = Code::OtherGame;
            note = std::string("Built from the ") + dump_release_name(made_for) + " release; your game file is the " +
                   dump_release_name(g_release) + " one.";
        }
    }
#if !defined(__ANDROID__) && !defined(__SWITCH__)
    // the game can start: the program that starts it without the launcher (RecompLauncher starts it its own way, and
    // its updates own the program's folder)
    if (code == Code::Ready && !UnderRecompLauncher()) WriteDirect();
#endif
    std::scoped_lock lock{S.lock};
    if (S.building) return;
    if (S.code != Code::Failed || code == Code::Ready) {
        S.code = code;
        S.code_note = note;
    }
    S.dirty = true;
}

#ifdef __ANDROID__
// ---- the game's GPU driver (the Android app on an Adreno GPU) ----
// Driver packages as Azahar, Eden and other emulators take them (a .zip with meta.json and the driver's libraries: Mesa's
// Turnip and the like, #58, #66), chosen with the system's file picker. AlbwActivity unpacks one into the app's private
// folder (files/gpu_drivers/<name>/: Android loads code only from there) and tells albw_gpu_driver_installed; Play gives
// the game --gpu-driver=<name>, and the game loads it with libadrenotools (vk_load.c). settings.ini [native] gpu_driver:
// that folder's name, empty for the system's driver. The launcher's own window always takes the system's, so a driver
// that fails cannot keep the player from choosing another. A game that ended while opening the graphics with one, or
// fell back to the system's (user/albw/gpu-driver-failed.txt, video.c), goes back to the system's, with a note why.
fs::path GpuDriverRoot() { return FromUtf8(albw_android_gpu_drivers()); }

// The folder name of an installed driver (no path in it)
bool GpuDriverId(const std::string& id) {
    return !id.empty() && id != "." && id != ".." && id.find('/') == std::string::npos && id[0] != '.';
}

std::string GpuDriverName(const std::string& id) {
    for (const auto& d : S.gpu_drivers)
        if (d.first == id) return d.second;
    return id;
}

// The drivers installed, each a folder with meta.json and the library it names; the choice kept only if still there
void ScanGpuDrivers() {
    std::vector<std::pair<std::string, std::string>> list;
    std::error_code e;
    for (fs::directory_iterator it(GpuDriverRoot(), e), end; !e && it != end; it.increment(e)) {
        std::error_code d;
        const std::string id = Utf8(it->path().filename());
        if (!GpuDriverId(id) || !it->is_directory(d)) continue;   // (.installing: an install under way)
        const std::string json = ReadText(it->path() / "meta.json");
        const std::string lib = JsonValue(json, "libraryName");
        if (lib.empty() || lib.find('/') != std::string::npos || !fs::is_regular_file(it->path() / FromUtf8(lib), d)) continue;
        std::string name = Trim(JsonValue(json, "name"));
        const std::string version = Trim(JsonValue(json, "driverVersion"));
        if (name.empty()) name = id;
        if (!version.empty() && name.find(version) == std::string::npos) name += " (" + version + ")";
        list.emplace_back(id, name);
    }
    std::sort(list.begin(), list.end(), [](const auto& a, const auto& b) { return Lower(a.second) < Lower(b.second); });
    std::scoped_lock lock{S.lock};
    S.gpu_drivers = std::move(list);
    S.dirty = true;
}

// The game's driver from now on (empty: the system's), kept in settings.ini
void SetGpuDriver(const std::string& id) {
    {
        std::scoped_lock lock{S.lock};
        if (S.gpu_driver == id) return;
        S.gpu_driver = id;
        S.dirty = true;
    }
    AlbwIni::File file(Utf8(S.settings));
    file.SetString("native", "gpu_driver", id);
    if (!file.Save()) Say("launcher: could not save the GPU driver setting\n");
    Say("launcher: GPU driver for the game: %s\n", id.empty() ? "the system's" : id.c_str());
}

void GpuDriverNote(const std::string& note, bool bad) {
    std::scoped_lock lock{S.lock};
    S.gpu_driver_note = note;
    S.gpu_driver_bad = bad;
    S.dirty = true;
}

// When the launcher starts: the setting, what is installed, and what became of the game's last start with a driver
void ReadGpuDriver() {
    ScanGpuDrivers();
    std::string id = AlbwIni::File(Utf8(S.settings)).String("native", "gpu_driver", "");
    std::string name;
    {
        std::scoped_lock lock{S.lock};
        name = GpuDriverName(id);
        bool there = false;
        for (const auto& d : S.gpu_drivers) there = there || d.first == id;
        if (!there) id.clear();   // removed (or never installed): the system's
        S.gpu_driver = id;
    }
    const fs::path failed = S.user / "albw" / "gpu-driver-failed.txt";
    std::error_code e;
    if (fs::exists(failed, e)) {   // the game could not use it and took the system's (video.c)
        const std::string text = ReadText(failed);
        const auto albw = text.find('\n');
        const std::string which = Trim(text.substr(0, albw)), why = albw == std::string::npos ? "" : Trim(text.substr(albw + 1));
        fs::remove(failed, e);
        Say("launcher: the game's last start could not use the GPU driver %s: %s\n", which.c_str(), why.c_str());
        if (!which.empty() && which == id) {
            SetGpuDriver("");
            GpuDriverNote("The game could not use " + name + " (" + why + ") and started with the system driver.", true);
            id.clear();   // (an end while opening the graphics after that was the system driver's: its safe level)
        }
    }
    if (S.game_ended_opening && !id.empty()) {   // ended inside the driver, as likely as not: no safe level for the system's
        video_forget_ended_opening();
        Say("launcher: the game ended while opening the graphics with the GPU driver %s: the system's\n", id.c_str());
        SetGpuDriver("");
        GpuDriverNote("The game closed while opening the graphics with " + name + ", so it is back on the system driver.", true);
    }
}

// AlbwActivity's install, applied on the launcher's thread: the new driver chosen, or what went wrong
void ApplyInstalled() {
    std::string id, note;
    {
        std::scoped_lock lock{S.lock};
        if (!S.installed) return;
        S.installed = false;
        id = S.installed_id;
        note = S.installed_note;
    }
    if (id.empty()) {
        if (!note.empty()) GpuDriverNote(note, true);
        if (!note.empty()) Say("launcher: GPU driver not installed: %s\n", note.c_str());
        return;
    }
    ScanGpuDrivers();
    std::string name;
    bool there = false;
    {
        std::scoped_lock lock{S.lock};
        name = GpuDriverName(id);
        for (const auto& d : S.gpu_drivers) there = there || d.first == id;
    }
    if (!there) {
        GpuDriverNote("That driver package could not be read after it was unpacked.", true);
        return;
    }
    Say("launcher: GPU driver installed: %s (%s)\n", id.c_str(), name.c_str());
    SetGpuDriver(id);
    GpuDriverNote("Installed " + name + ". The game uses it from its next start.", false);
}

void RemoveGpuDriver(const std::string& id) {
    if (!GpuDriverId(id)) return;
    std::string name;
    {
        std::scoped_lock lock{S.lock};
        name = GpuDriverName(id);
    }
    std::error_code e;
    fs::remove_all(GpuDriverRoot() / FromUtf8(id), e);
    Say("launcher: GPU driver %s removed%s\n", id.c_str(), e ? (": " + e.message()).c_str() : "");
    bool chosen;
    {
        std::scoped_lock lock{S.lock};
        chosen = S.gpu_driver == id;
    }
    if (chosen) SetGpuDriver("");
    ScanGpuDrivers();
    GpuDriverNote(e ? "Could not remove " + name + ": " + e.message() + "." : "Removed " + name + ".", static_cast<bool>(e));
}
#endif

#ifdef __ANDROID__
// ---- the user folder's place (#39, 2026-11-20: "a custom user folder to have the rom and the textures in the SD card
// instead of the internal storage") ----
// The Android app keeps user/ in its own folder on the phone's storage, or on the SD card once the player moves it
// there (android.c albw_android_root: the place chosen, read when the process starts). A move copies everything over
// with a progress bar, checks it, records the new place, removes the old copy, and starts the launcher again there
// (user_move.cpp); one that fails leaves everything where it was.
namespace UserMove = ALBW::UserMove;

bool OnSd() {
    std::error_code e;
    const fs::path phone = FromUtf8(albw_android_phone_root());
    const bool same = fs::equivalent(S.root, phone, e);
    return e ? S.root.lexically_normal() != phone.lexically_normal() : !same;
}

std::string SizeText(std::uint64_t bytes) {
    char text[32];
    if (bytes >= (1ull << 30)) std::snprintf(text, sizeof text, "%.1f GB", bytes / 1073741824.0);
    else std::snprintf(text, sizeof text, "%.0f MB", bytes / 1048576.0 + 0.5);
    return text;
}

// at the launcher's start (its thread: the SD card's folder comes from Java)
void ReadPlace() {
    char sd[4096];
    albw_android_sd_root(sd, sizeof sd);
    const std::string missing = albw_android_root_missing();
    Say("launcher: the user folder is on %s; SD card: %s%s%s\n", OnSd() ? "the SD card" : "the phone's storage",
                 sd[0] ? sd : "none", missing.empty() ? "" : "; the place chosen before is not there: ", missing.c_str());
    std::scoped_lock lock{S.lock};
    S.place_sd = sd;
    if (!missing.empty()) {
        S.place_note = "The SD card that held your user folder (" + missing + ") is not there, so the phone's storage is in "
                       "use. Put the card back and start the app again.";
        S.place_bad = true;
    }
    S.dirty = true;
}

// Move...: how much it is, then the player's confirmation
void AskPlace() {
    const bool sd = OnSd();
    {
        std::scoped_lock lock{S.lock};
        if (S.playing || S.place == Snapshot::Place::Moving || (!sd && S.place_sd.empty())) return;
    }
    const UserMove::Size size = UserMove::Measure(S.root);
    std::scoped_lock lock{S.lock};
    S.place = Snapshot::Place::Confirm;
    S.place_bad = false;
    S.place_note = "Move the user folder (" + SizeText(size.bytes) + ") to " + (sd ? "the phone's storage" : "the SD card") +
                   "? Your game file, native code, saves, settings and texture packs go with it. The launcher starts again "
                   "when it is done.";
    S.dirty = true;
}

void CancelPlace() {
    std::scoped_lock lock{S.lock};
    if (S.place != Snapshot::Place::Confirm) return;
    S.place = Snapshot::Place::Idle;
    S.place_note.clear();
    S.dirty = true;
}

void MovePlace() {
    const fs::path from = S.root;
    fs::path to;
    {
        std::scoped_lock lock{S.lock};
        if (S.playing || S.place != Snapshot::Place::Confirm) return;
        to = OnSd() ? FromUtf8(albw_android_phone_root()) : FromUtf8(S.place_sd);
        S.place = Snapshot::Place::Moving;
        S.place_progress = 0.f;
        S.place_note = "Copying...";
        S.dirty = true;
    }
    albw_settings_save();   // as they are now: they go with it, and nothing is written to the old place after
    Say("launcher: moving the user folder from %s to %s\n", Utf8(from).c_str(), Utf8(to).c_str());
    if (S.place_worker.joinable()) S.place_worker.join();
    S.place_worker = std::thread([from, to] {
        fs::path aside;
        std::string error = UserMove::Move(from, to, [](std::uint64_t done, std::uint64_t total) {
            std::scoped_lock lock{S.lock};
            S.place_progress = total ? static_cast<float>(static_cast<double>(done) / static_cast<double>(total)) : 0.f;
            S.place_note = "Copying: " + SizeText(done) + " of " + SizeText(total) + ".";
            S.dirty = true;
        }, &aside);
        if (error.empty() && albw_android_set_root(Utf8(to).c_str()) != 0) {
            UserMove::Undo(to, aside);
            error = "The new place could not be recorded, so the user folder stays where it was.";
        }
        std::string left;
        if (error.empty()) left = UserMove::Remove(from);
        Say("launcher: the move %s%s%s%s\n", error.empty() ? "is done" : "failed: ", error.c_str(),
                     aside.empty() ? "" : ("; a user folder already there was set aside as " + Utf8(aside)).c_str(),
                     left.empty() ? "" : ("; " + left).c_str());
        std::scoped_lock lock{S.lock};
        S.dirty = true;
        S.place_progress = -1.f;
        if (!error.empty()) {
            S.place = Snapshot::Place::Failed;
            S.place_note = error;
            S.place_bad = true;
            return;
        }
        S.place_restart = true;   // the window closes and the launcher starts again, in the new place
        S.quit = true;
    });
}
#endif

void SetGame(const std::string& path) {
    const std::string p = Trim(path);
    WriteText(S.user / "albw" / "game-path.txt", p + "\n");
    {
        std::scoped_lock lock{S.lock};
        S.game = p;
        S.game_note = CheckGame(p);
        S.dirty = true;
    }
    CheckCode();   // (the native code may be another release's)
}

#ifdef __ANDROID__
// ---- files chosen with the system's file picker (#27: a Retroid Pocket 5 had no way to choose the game file) ----
// Android gives the app the chosen file's contents, not a path, and the game reads its file by path in a process of its
// own, so AlbwActivity copies it in: the game file into user/game/ (Browse...), the native code's two files from the
// recomp-android folder a PC made into user/albw/recomp-android/ (Import the native code...). Copied on its thread; its
// progress (importProgress) and its end (imported) come here, applied on the launcher's thread (ApplyImported).
void StartImport(int what) {
    std::error_code e;
    const fs::path to = what == 0 ? S.user / "game" : S.user / "albw" / CodeFolder;
    fs::create_directories(to, e);
    {
        std::scoped_lock lock{S.lock};
        if (S.import_progress >= 0.f) return;   // (one at a time)
        S.import_what = what;
        S.import_note.clear();
        S.import_bad = false;
        S.dirty = true;
    }
    Say("launcher: choosing the %s with the system's file picker\n", what == 0 ? "game file" : "native code");
    albw_android_pick_import(what, Utf8(to).c_str());
}

void ApplyImported() {
    int what;
    std::string path, note;
    {
        std::scoped_lock lock{S.lock};
        if (!S.imported) return;
        S.imported = false;
        what = S.imported_what;
        path = S.imported_path;
        note = S.imported_note;
        S.import_progress = -1.f;
        S.import_what = what;
        S.import_note = path.empty() ? note : "Copied into the user folder.";
        S.import_bad = path.empty() && !note.empty();
        S.dirty = true;
    }
    if (path.empty()) {
        if (!note.empty()) Say("launcher: the %s was not copied in: %s\n", what == 0 ? "game file" : "native code", note.c_str());
        return;
    }
    Say("launcher: the %s copied in: %s\n", what == 0 ? "game file" : "native code", path.c_str());   // (Android: no account name in it)
    if (what == 0) SetGame(path);
    else CheckCode();
}
#endif

// ---- the build (a worker thread) ----
bool RunTool(const std::vector<std::string>& argv, const std::function<void(const std::string&)>& line = {},
             const fs::path& watch = {}, std::uint64_t watch_total = 0, const std::string& what = {}) {
    std::string cmd;
    for (const auto& a : argv) cmd += (cmd.empty() ? "" : " ") + a;
    Log("\n> " + cmd + "\n");
    Child c;
    const bool captured = !watch.empty() ? false : true;
    if (!Spawn(argv, KitFolder(), captured, captured ? fs::path{} : S.user / "albw" / "recomp-build.log", true, c)) {
        Log("could not start\n");
        return false;
    }
    {
        std::scoped_lock lock{S.lock};
        S.tool = c;
    }
    int code;
    if (captured) {
        ReadLines(c, [&](const std::string& text) {
            if (text.rfind("@progress", 0) != 0) Log(text + "\n");
            if (line) line(text);
        });
        code = Poll(c, true);
    } else {   // a download: its size as the progress
        while ((code = Poll(c, false)) == -1) {
            std::this_thread::sleep_for(std::chrono::milliseconds(250));
            std::error_code e;
            const std::uint64_t size = fs::exists(watch, e) ? fs::file_size(watch, e) : 0;
            if (watch_total) Status("Downloading " + what + ": " + std::to_string(size >> 20) + " of " +
                                    std::to_string(watch_total >> 20) + " MB", static_cast<float>(size) / static_cast<float>(watch_total));
            else Status("Downloading " + what + ": " + std::to_string(size >> 20) + " MB");
        }
    }
    {
        std::scoped_lock lock{S.lock};
        S.tool = Child{};
    }
    Close(c);
    Log("(exit " + std::to_string(code) + ")\n");
    return code == 0;
}

bool Canceled() {
    std::scoped_lock lock{S.lock};
    return S.cancel;
}

std::string SystemPython() {
#if defined(_WIN32) || defined(__APPLE__)
    return {};   // macOS: /usr/bin/python3 may be the stub that asks to install the developer tools
#else
    for (const char* name : {"python3", "python"}) {
        Child c;
        if (!Spawn({name, "-I", "-c", "import sys, lzma, zipfile, tarfile, concurrent.futures; sys.exit(0 if sys.version_info >= (3, 8) else 1)"},
                   {}, false, {}, true, c)) continue;
        const int code = Poll(c, true);
        Close(c);
        if (code == 0) return name;
    }
    return {};
#endif
}

bool KitReady(std::string& python) {
    const std::string kit = ReadText(KitFolder() / "kit.json");
    python = JsonValue(kit, "python");
    std::error_code e;
#ifdef _WIN32
    const fs::path zig = KitFolder() / "zig" / "zig.exe";
    if (!python.empty() && !fs::is_regular_file(FromUtf8(python), e)) return false;
#else
    const fs::path zig = KitFolder() / "zig" / "zig";
#endif
    return JsonValue(kit, "kit") == std::to_string(KitVersion) && !python.empty() && fs::is_regular_file(zig, e) &&
           fs::is_directory(KitFolder() / "site" / "capstone", e);
}

std::string Fail(const std::string& why) {
    Log("\n=== failed: " + why + "\n");
    return why;
}

// downloads the kit if needed, then runs build_module.py; "" when it succeeded, else what failed. `android`: the
// Android app's native code (--target android-arm64, into user/albw/recomp-android/), the PC's own left as it is.
std::string Build(const std::string& game, bool android) {
    const fs::path scripts = Scripts();
    if (scripts.empty()) return Fail("The recompiler is missing from this installation (the recomp folder).");
    std::error_code e;
    fs::create_directories(KitFolder(), e);
    Log("\n=== A Link Between Screens " ALBW_NATIVE_VERSION ": the native code from " + game + "\n");
    std::string python;
    if (!KitReady(python)) {
        const fs::path downloads = KitFolder() / "downloads";
        fs::create_directories(downloads, e);
        python = SystemPython();
        for (const Download& d : Downloads) {
            const bool is_python = std::strncmp(d.file, "python", 6) == 0;
            if (is_python && !python.empty()) continue;   // the system's will do (Linux)
            const fs::path file = downloads / d.file;
            if (!(fs::exists(file, e) && Sha256(file) == d.sha256)) {
                const std::string curl = SystemTool("curl");
                if (curl.empty()) return Fail("Downloading needs curl, which this system does not have.");
                fs::remove(file, e);
                Status(std::string("Downloading ") + d.what, d.size ? 0.f : -1.f);
                if (!RunTool({curl, "-sSfL", "--retry", "2", "--connect-timeout", "30", "-o", Utf8(file), d.url}, {},
                             file, d.size, d.what)) {
                    if (Canceled()) return "Canceled.";
                    return Fail(std::string("The ") + d.what + " download failed. Check the internet connection.");
                }
                const std::string actual = Sha256(file);
                if (actual != d.sha256) {
                    fs::remove(file, e);
                    return Fail(std::string("The ") + d.what + " download is not the expected file (SHA-256 " + actual.substr(0, 16) + "...).");
                }
            }
            if (Canceled()) return "Canceled.";
            if (is_python) {
                const fs::path target = KitFolder() / "python";
                fs::remove_all(target, e);
                if (e) Log("python: the old folder could not be removed: " + e.message() + " (is a python.exe from it still running?)\n");
                fs::create_directories(target, e);
                const std::string tar = SystemTool("tar");
                if (tar.empty()) return Fail("Unpacking needs tar, which this system does not have.");
                Status("Unpacking Python");
                std::vector<std::string> args{tar, "-xf", Utf8(file), "-C", Utf8(target)};
#ifndef _WIN32
                args.push_back("--strip-components=1");
#endif
                bool unpacked = RunTool(args);
#ifdef _WIN32
                // #47: Windows' tar.exe failing where the zip is sound and PowerShell's Expand-Archive unpacks it (tar
                // reads its arguments in the system's code page: a folder name outside it reaches it mangled). Expand-Archive
                // takes them as they are. Its output and tar's are in recomp-build.log.
                const std::string ps = SystemTool("WindowsPowerShell\\v1.0\\powershell");
                if (!unpacked && !ps.empty() && !Canceled()) {
                    auto quoted = [](std::string s) {   // a PowerShell single-quoted string
                        for (std::size_t i = 0; (i = s.find('\'', i)) != std::string::npos; i += 2) s.insert(i, 1, '\'');
                        return "'" + s + "'";
                    };
                    Status("Unpacking Python (again, with PowerShell)");
                    unpacked = RunTool({ps, "-NoProfile", "-NonInteractive", "-ExecutionPolicy", "Bypass", "-Command",
                                        "$ProgressPreference = 'SilentlyContinue'; $ErrorActionPreference = 'Stop'; Expand-Archive -LiteralPath " +
                                            quoted(Utf8(file)) + " -DestinationPath " + quoted(Utf8(target)) + " -Force"});
                }
#endif
                if (!unpacked) return Fail("Python could not be unpacked.");
#ifdef _WIN32
                python = Utf8(target / "python.exe");
#else
                python = Utf8(target / "bin" / "python3");
#endif
            }
        }
        Status("Unpacking the build tools");
        if (!RunTool({python, "-I", "-B", Utf8(scripts), "--setup-kit", Utf8(KitFolder()), "--zig-archive",
                      Utf8(downloads / ZigArchive), "--wheel", Utf8(downloads / "capstone.whl")}))
            return Fail("The build tools could not be unpacked.");
        WriteText(KitFolder() / "kit.json", "{\n \"kit\": " + std::to_string(KitVersion) + ",\n \"python\": \"" + JsonEscape(python) + "\"\n}\n");
        fs::remove_all(downloads, e);
    }
    if (Canceled()) return "Canceled.";
    Status("Starting the recompiler");
    std::string dump = game;   // a compressed game file: the start of its image, decompressed (WriteImageStart)
    const fs::path image_start = S.user / "albw" / "recomp-image-start.cci";
    fs::remove(image_start, e);
    if (DumpFile* d = dump_open(game.c_str())) {
        std::string error;
        if (dump_compressed(d)) {
            Status("Reading the compressed game file");
            error = WriteImageStart(d, image_start);
            dump = Utf8(image_start);
        }
        dump_close(d);
        if (!error.empty()) return Fail(error);
    }
    struct Remove {
        fs::path p;
        ~Remove() { std::error_code ignored; fs::remove(p, ignored); }
    } remove_after{image_start};
    unsigned jobs = std::max(1u, std::thread::hardware_concurrency());
    if (const char* j = std::getenv("ALBW_BUILD_JOBS"); j && std::atoi(j) > 0) jobs = static_cast<unsigned>(std::atoi(j));
    std::vector<std::string> args{python, "-I", "-B", Utf8(scripts), "--dump", dump, "--user", Utf8(S.user), "--kit",
                                  Utf8(KitFolder()), "--jobs", std::to_string(jobs), "--port-version", ALBW_NATIVE_VERSION};
    if (android) {
        args.push_back("--target");
        args.push_back("android-arm64");
    }
    for (const auto& entry : fs::directory_iterator(S.user / "albw", e)) {   // code an earlier run had to interpret
        const std::string name = Utf8(entry.path().filename());
        const char* own = g_release == ALBW_EUROPE ? "recomp-jit-entries-europe" : g_release == ALBW_JAPAN ? "recomp-jit-entries-japan"
                                                                                                    : "recomp-jit-entries-core";
        if (name.rfind(own, 0) == 0 && name.size() > 4 &&
            name.compare(name.size() - 4, 4, ".txt") == 0) {   // (the release's own: main.c)
            args.push_back("--extra");
            args.push_back(Utf8(entry.path()));
        }
    }
    std::string error;
    const bool ok = RunTool(args, [&](const std::string& line) {
        int a, b;
        char text[512];
        if (std::sscanf(line.c_str(), "@step %d %d %511[^\n]", &a, &b, text) == 3) {
            Status("Step " + std::to_string(a) + " of " + std::to_string(b) + ": " + text);
        } else if (std::sscanf(line.c_str(), "@progress %d %d", &a, &b) == 2 && b > 0) {
            Status("Step 4 of 5: Compiling, " + std::to_string(a) + " of " + std::to_string(b) + " files",
                   static_cast<float>(a) / static_cast<float>(b));
        } else if (line.rfind("@error ", 0) == 0) {
            error = line.substr(7);
        }
    });
    if (Canceled()) return "Canceled.";
    if (!ok) return Fail(error.empty() ? "The recompiler stopped with an error: see user/albw/recomp-build.log." : error);
    Log("\n=== done\n");
    return {};
}

void StartBuild(bool android) {
#if defined(__ANDROID__) || defined(__SWITCH__)
    return;   // built on a PC (Build for Android there)
#endif
    std::string game;
    {
        std::scoped_lock lock{S.lock};
        if (S.building || S.game.empty() || !S.game_note.empty() || S.update == Snapshot::Update::Working) return;
        S.building = true;
        S.cancel = false;
        S.android_build = android;
        S.code_before = S.code;
        S.code = Code::Building;
        S.code_note = android ? "Starting the Android build" : "Starting";
        S.progress = -1.f;
        S.dirty = true;
        game = S.game;
    }
    if (S.worker.joinable()) S.worker.join();
    S.worker = std::thread([game, android] {
        const auto started = std::chrono::steady_clock::now();
        const std::string error = Build(game, android);
        const auto seconds = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now() - started).count();
        const std::string took = std::to_string(seconds / 60) + " min " + std::to_string(seconds % 60) + " s";
        {
            std::scoped_lock lock{S.lock};
            S.building = false;
            S.progress = -1.f;
            if (android) {   // the PC's native code as it was; the Android build's result below the button
                S.code = S.code_before;
                S.code_note.clear();
                S.android_note = error.empty()
                    ? "Built in " + took + ": copy the folder user/albw/recomp-android into the Android app's user/albw " +
                          "folder (over USB: Android/data/io.github.gminustwo.albw/files/user/albw), with your game " +
                          "file in its user folder."
                    : "The Android build failed: " + error;
            } else {
                S.code = error.empty() ? Code::Ready : Code::Failed;
                S.code_note = error.empty() ? "Built in " + took + "." : error;
            }
            S.dirty = true;
        }
        if (error.empty() || android) CheckCode();
    });
}

void CancelBuild() {
    std::scoped_lock lock{S.lock};
    if (!S.building) return;
    S.cancel = true;
    Kill(S.tool);
}

// ---- the file dialog ----
bool CanBrowse() {
#if defined(_WIN32) || defined(__APPLE__)
    return true;
#elif defined(__ANDROID__)
    return true;    // the system's file picker, the file copied into the user folder (#27; FindGame finds one copied in too)
#elif defined(__SWITCH__)
    return false;   // no file dialog: the game file is found in the user folder on the SD card (FindGame)
#else
    return std::system("command -v zenity >/dev/null 2>&1 || command -v kdialog >/dev/null 2>&1") == 0;
#endif
}

#ifdef _WIN32
HWND DialogOwner() {   // the launcher's window, so the dialog stays in front of it
    SDL_SysWMinfo info;
    SDL_VERSION(&info.version);
    return video_window() && SDL_GetWindowWMInfo(video_window(), &info) ? info.info.win.window : nullptr;
}
#endif

// the file dialog's title: the releases alinkbetweenscreens runs
#define DUMP_TITLE "The Legend of Zelda: A Link Between Worlds (USA, Europe or Japan), decrypted"
constexpr const char* DumpTitle = DUMP_TITLE;

// A file with one of `extensions`, chosen with the system's dialog, which opens at `current` ("" when canceled)
std::string BrowseFile(const std::string& current, const std::string& title, const std::string& what, const std::vector<std::string>& extensions) {
    if (const char* test = std::getenv("PWR_TEST_BROWSE"); test && *test) return test;   // (a test's choice)
    [[maybe_unused]] const auto joined = [&](const std::string& before, const std::string& between) {   // "*.3ds;*.cci"
        std::string all;
        for (const std::string& x : extensions) all += (all.empty() ? "" : between) + before + x;
        return all;
    };
#ifdef _WIN32
    wchar_t file[4096] = L"";
    const std::wstring start = Wide(current);
    if (!start.empty() && start.size() < 4095) std::wcscpy(file, start.c_str());
    OPENFILENAMEW of{};
    of.lStructSize = sizeof of;
    of.hwndOwner = DialogOwner();
    const std::wstring filter = Wide(what + " (" + joined("*.", ", ") + ")") + L'\0' + Wide(joined("*.", ";")) + L'\0' + L"All files" + L'\0' + L"*.*" + L'\0';
    of.lpstrFilter = filter.c_str();   // (each part ends in a zero, the last one in two)
    of.lpstrFile = file;
    of.nMaxFile = 4096;
    const std::wstring wide_title = Wide(title);
    of.lpstrTitle = wide_title.c_str();
    of.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    return GetOpenFileNameW(&of) ? Narrow(file) : std::string{};
#elif defined(__APPLE__)
    // the system's open panel, through AppleScript (osascript comes with macOS); empty when canceled
    const auto quote = [](const std::string& text) {   // an AppleScript string literal
        std::string q = "\"";
        for (char c : text) q += c == '"' || c == '\\' ? std::string("\\") + c : std::string(1, c);
        return q + "\"";
    };
    std::string script = "POSIX path of (choose file with prompt " + quote(title) +
                         " of type {\"" + joined("", "\", \"") + "\"}";
    std::error_code e;
    const fs::path folder = FromUtf8(current).parent_path();
    if (!current.empty() && fs::is_directory(folder, e)) script += " default location (POSIX file " + quote(Utf8(folder)) + ")";
    script += ")";
    Child c;
    if (!Spawn({"/usr/bin/osascript", "-e", script}, {}, true, {}, true, c)) return {};
    std::string out;
    ReadLines(c, [&](const std::string& line) { if (out.empty()) out = line; });
    const int code = Poll(c, true);
    Close(c);
    return code == 0 ? Trim(out) : std::string{};
#elif defined(__SWITCH__)
    (void)current;
    return {};   // no file dialog on the Switch: the game file is found in the user folder (FindGame)
#else
    (void)current;
    const std::string cmd = std::system("command -v zenity >/dev/null 2>&1") == 0
        ? "env -u LD_LIBRARY_PATH zenity --file-selection --title='" + title + "' "
          "--file-filter='" + what + " | " + joined("*.", " ") + "' --file-filter='All files | *' 2>/dev/null"
        : "env -u LD_LIBRARY_PATH kdialog --getopenfilename . '" + joined("*.", " ") + "' 2>/dev/null";   // (the texts are this program's own)
    FILE* p = popen(cmd.c_str(), "r");
    if (!p) return {};
    char buf[4096];
    std::string out;
    while (std::fgets(buf, sizeof buf, p)) out += buf;
    pclose(p);
    return Trim(out);
#endif
}

std::string Browse(const std::string& current) {
    return BrowseFile(current, DumpTitle, "3DS game dumps", {"3ds", "cci", "cxi", "zcci", "zcxi"});
}

// A folder, chosen with the system's dialog ("" when canceled). Windows: the shell's folder picker (COM, on this
// thread: SDL's window thread, already a single-threaded apartment); macOS: AppleScript's choose folder; Linux: zenity
// or kdialog, as Browse.
std::string BrowseFolder(const char* title) {
#ifdef _WIN32
    std::string out;
    const HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    IFileOpenDialog* dialog = nullptr;
    if (SUCCEEDED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_IFileOpenDialog,
                                   reinterpret_cast<void**>(&dialog)))) {
        FILEOPENDIALOGOPTIONS options = 0;
        dialog->GetOptions(&options);
        dialog->SetOptions(options | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST | FOS_NOCHANGEDIR);
        const std::wstring wide = Wide(title);
        dialog->SetTitle(wide.c_str());
        IShellItem* item = nullptr;
        if (SUCCEEDED(dialog->Show(DialogOwner())) && SUCCEEDED(dialog->GetResult(&item))) {
            PWSTR path = nullptr;
            if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path))) {
                out = Narrow(path);
                CoTaskMemFree(path);
            }
            item->Release();
        }
        dialog->Release();
    }
    if (SUCCEEDED(com)) CoUninitialize();
    return out;
#elif defined(__APPLE__)
    // the system's folder panel, through AppleScript, as Browse; empty when canceled
    std::string script = "POSIX path of (choose folder with prompt \"";
    for (const char* c = title; *c; ++c) script += *c == '"' || *c == '\\' ? std::string("\\") + *c : std::string(1, *c);
    script += "\")";
    Child c;
    if (!Spawn({"/usr/bin/osascript", "-e", script}, {}, true, {}, true, c)) return {};
    std::string out;
    ReadLines(c, [&](const std::string& line) { if (out.empty()) out = line; });
    const int code = Poll(c, true);
    Close(c);
    return code == 0 ? Trim(out) : std::string{};
#elif defined(__SWITCH__)
    (void)title;
    return {};
#else
    const std::string t = title;
    const std::string cmd = std::system("command -v zenity >/dev/null 2>&1") == 0
        ? "env -u LD_LIBRARY_PATH zenity --file-selection --directory --title='" + t + "' 2>/dev/null"
        : "env -u LD_LIBRARY_PATH kdialog --title '" + t + "' --getexistingdirectory ~ 2>/dev/null";
    FILE* p = popen(cmd.c_str(), "r");
    if (!p) return {};
    char buf[4096];
    std::string out;
    while (std::fgets(buf, sizeof buf, p)) out += buf;
    pclose(p);
    return Trim(out);
#endif
}

void OpenFolder(const fs::path& dir) {
    std::error_code e;
    fs::create_directories(dir, e);
#ifdef _WIN32
    ShellExecuteW(nullptr, L"open", dir.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
#elif defined(__ANDROID__)
    (void)dir;   // the overlay shows the folder instead
#else
    Child c;
#ifdef __APPLE__
    if (Spawn({"/usr/bin/open", Utf8(dir)}, {}, false, {}, true, c)) std::thread([c]() mutable { Poll(c, true); Close(c); }).detach();
#else
    if (Spawn({"xdg-open", Utf8(dir)}, {}, false, {}, true, c)) std::thread([c]() mutable { Poll(c, true); Close(c); }).detach();
#endif
#endif
}

// ---- saves: brought from a 3DS backup or another emulator ----
// A Link Between Worlds keeps its files in one save archive: SaveCommon.bin (the game's own settings) and Save_0.bin,
// Save_1.bin, Save_2.bin (its three files), kept as they are everywhere: Azahar, Citra and Lime3DS in
// sdmc/Nintendo 3DS/<0...>/<0...>/title/00040000/000ec300/data/00000001/ (beside a 00000001.metadata, the archive's
// format, which is not needed here), Checkpoint and JKSM in their backups' folders, and the game here in
// <user>/native-save/savedata/ (fs.c, $PWR_SAVE_DIR). albw-native (another PC port, github.com/spacestate1/albw-native)
// keeps them in ~/.local/share/albw-port/save/savedata/, on Windows too (AlbwNativeSaves: Import from albw-native, no
// folder to choose, #46). Import saves... looks under the folder the player chooses for one
// holding those files, 12 folders deep at most (a worker thread), and offers the first: this game's title folder
// first, then an installation's saves before its save-backups, then the newest; when there are none there, the user
// folder it is in is searched. Once the player confirms, a copy of that folder takes the place of the saves here,
// which go to <user>/albw/save-backups/<date-time>/ first. Only before the game starts (the launcher is hidden while it
// runs).
struct FoundSave {
    fs::path folder;                 // holds the profileN folders
    int files = 0;                   // the game's save files there (SaveCommon.bin, Save_0.bin...: up to 4)
    fs::file_time_type modified = fs::file_time_type::min();   // the newest file (libstdc++'s file_clock starts in
                                                               // 2174: today is negative, below a zero time_point)
    bool this_game = false;          // under the game's title folder (an emulator's 000ec300, Checkpoint's 0x00EC3; Europe 000ec400, 0x00EC4; Japan 000ec200, 0x00EC2)
    bool backup = false;             // in a launcher's save-backups folder: saves an import replaced; albw-native's copies
    bool set = false;                // one of albw-native's save-sets: saves kept aside, not the ones in use
};

fs::path SaveFolder() {   // where the game keeps its saves, from the same working folder (main.c, fs.c)
    const char* dir = std::getenv("PWR_SAVE_DIR");
    std::error_code e;
    return fs::absolute((dir && *dir ? FromUtf8(dir) : fs::path("user") / "native-save") / "savedata", e);
}

// A path to compare: whole, with the system's separators (and in lower case on Windows), no separator at the end
std::string PathKey(const fs::path& p) {
    std::error_code e;
    fs::path full = fs::weakly_canonical(p, e);
    if (e || full.empty()) full = fs::absolute(p, e);
    std::string s = Utf8(full.make_preferred());
#ifdef _WIN32
    s = Lower(s);
#endif
    while (s.size() > 1 && (s.back() == '/' || s.back() == '\\')) s.pop_back();
    return s;
}
bool Inside(const fs::path& p, const fs::path& dir) {
    const std::string a = PathKey(p), b = PathKey(dir);
    return a == b || (a.size() > b.size() && !a.compare(0, b.size(), b) && (a[b.size()] == '/' || a[b.size()] == '\\'));
}

std::string LocalTime(std::time_t t, const char* format) {
    std::tm tm{};
#ifdef _WIN32
    localtime_s(&tm, &t);
#else
    localtime_r(&t, &tm);
#endif
    char buf[64];
    return std::strftime(buf, sizeof buf, format, &tm) ? buf : "";
}
std::time_t TimeOf(fs::file_time_type t) {   // file_clock to the system's (file_clock::to_sys is not everywhere yet)
    using namespace std::chrono;
    return system_clock::to_time_t(system_clock::now() +
                                   duration_cast<system_clock::duration>(t - fs::file_time_type::clock::now()));
}

// The save in `folder`: the game's save files there (files 0: none)
FoundSave SaveAt(const fs::path& folder) {
    FoundSave save{folder};
    constexpr auto skip = fs::directory_options::skip_permission_denied;
    std::error_code e;
    for (fs::directory_iterator it(folder, skip, e), end; !e && it != end; it.increment(e)) {
        std::error_code r;
        const std::string name = Lower(Utf8(it->path().filename()));
        if ((name != "savecommon.bin" && name != "save_0.bin" && name != "save_1.bin" && name != "save_2.bin") ||
            !it->is_regular_file(r)) continue;
        save.files++;
        save.modified = std::max(save.modified, it->last_write_time(r));
    }
    return save;
}

// A Link Between Worlds saves under `start`, at any depth up to 12 folders (20000 folders at most, so choosing a whole drive
// cannot take long): this game's title first, then saves in use before backups, then the newest. Never the saves here.
std::vector<FoundSave> FindSaves(const fs::path& start) {
    constexpr int MaxFolders = 20000, MaxDepth = 12;
    const fs::path own = SaveFolder().parent_path();   // native-save: the saves here, and an import's leftovers there
    std::vector<FoundSave> found;
    const auto add = [&](FoundSave save) {
        if (Inside(save.folder, own)) return;
        const std::string where = Lower(Utf8(save.folder));
        save.this_game = false;
        for (const char* id : {"000ec300", "0x00ec3", "000ec400", "0x00ec4", "000ec200", "0x00ec2"})   // each release's
            save.this_game = save.this_game || where.find(id) != std::string::npos;
        // (albw-native's: save-backup/<time>, and backup/latest, auto-01... beside its savedata: as new as the saves in use)
        const fs::path above = save.folder.parent_path();
        std::error_code e;
        save.backup = where.find("save-backup") != std::string::npos ||
                      (Lower(Utf8(above.filename())) == "backup" && fs::is_directory(above.parent_path() / "savedata", e));
        save.set = Lower(Utf8(above.filename())) == "save-sets";
        found.push_back(std::move(save));
    };
    std::vector<std::pair<fs::path, int>> pending{{start, 0}};
    for (int visited = 0; !pending.empty() && visited < MaxFolders; ++visited) {
        const auto [folder, depth] = pending.back();
        pending.pop_back();
        if (FoundSave save = SaveAt(folder); save.files > 0) {
            add(std::move(save));
            continue;   // a save holds no other saves
        }
        if (depth >= MaxDepth) continue;
        std::error_code e;
        for (fs::directory_iterator it(folder, fs::directory_options::skip_permission_denied, e), end; !e && it != end;
             it.increment(e)) {
            std::error_code d;
            if (it->is_directory(d) && !it->is_symlink(d)) pending.emplace_back(it->path(), depth + 1);
        }
    }
    if (found.empty()) {   // a folder inside a save (as the dialog left it chosen): the save around it
        fs::path folder = start;
        for (int level = 0; level < 3 && folder.has_relative_path(); ++level) {
            folder = folder.parent_path();
            if (FoundSave save = SaveAt(folder); save.files > 0) {
                add(std::move(save));
                break;
            }
        }
    }
    std::stable_sort(found.begin(), found.end(), [](const FoundSave& a, const FoundSave& b) {
        if (a.this_game != b.this_game) return a.this_game;
        if (a.backup != b.backup) return b.backup;   // backups keep their files' times: a test file can be the newest
        if (a.set != b.set) return b.set;
        return a.modified > b.modified;
    });
    return found;
}

// albw-native's save folder on this PC, when it holds saves (its savedata/); empty when not. Its portable mode's
// (albw-data/share/albw-port/save beside it) is anywhere: Import saves... finds it under the folder chosen.
fs::path AlbwNativeSaves() {
#if !defined(__ANDROID__) && !defined(__SWITCH__)
#ifdef _WIN32
    const wchar_t* home = _wgetenv(L"USERPROFILE");
#else
    const char* home = std::getenv("HOME");
#endif
    if (home && *home) {
        const fs::path save = fs::path(home) / ".local" / "share" / "albw-port" / "save";
        if (SaveAt(save / "savedata").files > 0) return save;
    }
#endif
    return {};
}

// The user folder `folder` is in: the nearest folder above it with an sdmc folder (an emulator's, aLinkBetweenScreens 1.x's) or a
// native-save folder (alinkbetweenscreens's) in it; empty when there is none
fs::path UserFolderOf(const fs::path& folder) {
    fs::path at = folder;
    for (int level = 0; level < 12 && at.has_relative_path(); ++level) {
        at = at.parent_path();
        std::error_code e, f;
        if (fs::is_directory(at / "sdmc", e) || fs::is_directory(at / "native-save", f)) return at;
    }
    return {};
}

// Import saves...'s search: under `start`; when none are there, in the user folder `start` is in, which `around` then
// names. An emulator's save folder can be empty while its installation keeps the saves elsewhere: aLinkBetweenScreens 1.x running
// without the emulator kept them in user/native-save/savedata, not in user/sdmc/.../001bb200/data/00000001.
std::vector<FoundSave> SavesFor(const fs::path& start, fs::path& around) {
    around.clear();
    std::vector<FoundSave> found = FindSaves(start);
    if (found.empty()) {
        if (const fs::path user = UserFolderOf(start); !user.empty() && !(found = FindSaves(user)).empty()) around = user;
    }
    return found;
}

// The CO-OP tab's Copy my normal save: a copy of the saves here as the co-op save (coop_share.cpp), which goes to its backups/
// first. With a randomizer seed on, that seed's.
std::string ActiveSeed();
void CopyToCoop() {
    const std::string seed = ActiveSeed();
    const fs::path own = S.root / (seed.empty() ? fs::path("user") / "native-save" : FromUtf8("user/albw/randomizer/saves/" + seed)),
                   coop = seed.empty() ? S.root / "user" / "albw" / "coop" : own / "coop", target = coop / "savedata";
    std::string note;
    std::error_code e;
    if (SaveAt(own / "savedata").files == 0) note = "There is no normal save to copy yet.";
    else {
        fs::path staging = coop / "savedata.new";
        fs::create_directories(coop / "backups", e);
        fs::remove_all(staging, e);
        fs::copy(own / "savedata", staging, fs::copy_options::recursive, e);
        if (!e && fs::exists(target)) fs::rename(target, coop / "backups" / LocalTime(std::time(nullptr), "%Y-%m-%d_%H-%M-%S"), e);
        if (!e) fs::rename(staging, target, e);
        note = e ? "The save could not be copied: " + e.message() : "Copied: the co-op save has your three files now.";
    }
    Say("launcher: co-op save: %s\n", note.c_str());
    std::scoped_lock lock{S.lock};
    S.coop_note = note;
    S.dirty = true;
}

// A copy of the saves in `from` in place of the ones here. The current ones go to <user>/albw/save-backups/<date-time>/
// first (`backup`: that folder, empty when there were none). "" when done; on failure the saves stay as they were.
std::string ImportSaves(const fs::path& from, fs::path& backup) {
    backup.clear();
    const fs::path target = SaveFolder();
    fs::path staging = target, previous = target;
    staging += ".import";
    previous += ".previous";
    std::error_code e;
    fs::remove_all(staging, e);
    fs::remove_all(previous, e);
    // copied beside the saves first, so a failed copy changes nothing
    e.clear();
    fs::create_directories(staging, e);
    if (!e) fs::copy(from, staging, fs::copy_options::recursive, e);
    if (e) {
        const std::string why = e.message();
        fs::remove_all(staging, e);
        return "Could not copy the saves (" + why + ").";
    }
    bool current = false;   // saves here (the folder may be there, empty)
    if (fs::is_directory(target, e)) current = fs::directory_iterator(target, e) != fs::directory_iterator();
    if (current) {
        const fs::path backups = S.user / "albw" / "save-backups";
        const std::string stamp = LocalTime(std::time(nullptr), "%Y-%m-%d_%H-%M-%S");
        backup = backups / stamp;
        for (int n = 2; fs::exists(backup, e); ++n) backup = backups / (stamp + "_" + std::to_string(n));
        e.clear();
        fs::create_directories(backup, e);
        if (!e) fs::copy(target, backup / "savedata", fs::copy_options::recursive, e);
        if (e) {
            const std::string why = e.message();
            fs::remove_all(staging, e);
            backup.clear();
            return "Could not back up the current saves (" + why + ").";
        }
        fs::rename(target, previous, e);
        if (e) {
            fs::remove_all(staging, e);
            return "Could not replace the saves in " + Utf8(fs::path(target).make_preferred()) +
                   ". Is a window open on that folder?";
        }
    } else {
        fs::remove(target, e);   // an empty folder, if any
    }
    e.clear();
    fs::create_directories(target.parent_path(), e);
    e.clear();
    fs::rename(staging, target, e);
    if (e) {
        std::error_code r;
        if (current) fs::rename(previous, target, r);
        fs::remove_all(staging, r);
        return "Could not move the imported saves into place (" + e.message() + ").";
    }
    fs::remove_all(previous, e);
    return {};
}

// The Android app has no folder dialog: its Find saves looks through the whole user folder, where a PC copies them
// over USB (#76), leaving out the saves an import replaced (albw/save-backups).
#if defined(__ANDROID__) || defined(__SWITCH__)
constexpr bool SavesFromUserFolder = true;
#else
constexpr bool SavesFromUserFolder = false;
#endif

// Import saves...: the folder dialog (Find saves: the user folder), then the search on a worker thread; the overlay
// asks for the confirmation. `in`: that folder instead of asking for one (albw-native's).
void ChooseSaves(const fs::path& in = {}) {
    {
        std::scoped_lock lock{S.lock};
        if (S.playing || S.saves == Snapshot::Saves::Searching) return;
    }
    const std::string chosen =
        !in.empty() ? Utf8(fs::path(in).make_preferred())
        : SavesFromUserFolder ? Utf8(S.user) : BrowseFolder("Select the folder with your A Link Between Worlds saves");
    if (chosen.empty()) return;
    Say("launcher: saves: looking in %s\n", chosen.c_str());
    {
        std::scoped_lock lock{S.lock};
        S.saves = Snapshot::Saves::Searching;
        S.saves_from.clear();
        S.saves_detail.clear();
        S.saves_note = "Looking for saves in " + chosen + "...";
        S.dirty = true;
    }
    if (S.saves_worker.joinable()) S.saves_worker.join();
    S.saves_worker = std::thread([chosen] {
        fs::path around;
        std::vector<FoundSave> found;
        if (SavesFromUserFolder) {
            found = FindSaves(FromUtf8(chosen));
            found.erase(std::remove_if(found.begin(), found.end(), [](const FoundSave& s) { return s.backup; }), found.end());
        } else {
            found = SavesFor(FromUtf8(chosen), around);
        }
        std::scoped_lock lock{S.lock};
        S.dirty = true;
        if (found.empty()) {
            Say("launcher: saves: none found\n");
            S.saves = Snapshot::Saves::Failed;
            S.saves_note = SavesFromUserFolder
                ? "No A Link Between Worlds saves were found in the user folder. Copy the save folder of a Checkpoint or JKSM "
                  "backup, or of a 3DS emulator (Azahar, Citra, Lime3DS) that has played the game, anywhere into "
                  "Android/data/io.github.gminustwo.albw/files/user, then Find saves again."
                : "No A Link Between Worlds saves were found in " + chosen + ". Choose a Checkpoint or JKSM backup "
                  "of the game, or the folder of a 3DS emulator (Citra, Lime3DS, Azahar) or of albw-native that has "
                  "played it.";
            return;
        }
        const FoundSave& save = found.front();
        Say("launcher: saves: %d in %s (%zu found)\n", save.files, Utf8(save.folder).c_str(), found.size());
        S.saves = Snapshot::Saves::Confirm;
        S.saves_from = save.folder;
        S.saves_note.clear();
        S.saves_detail = around.empty() ? std::string{}
            : "There are none in the folder you chose: these are from the user folder it is in, " +
                  Utf8(fs::path(around).make_preferred()) + ". ";
        S.saves_detail += std::to_string(save.files) + (save.files == 1 ? " save file" : " save files") +
                          ", last saved " + LocalTime(TimeOf(save.modified), "%Y-%m-%d %H:%M") + ".";
        const char* const other = SavesFromUserFolder ? "take this one out of the user folder and Find saves again"
                                                    : "choose its folder";
        if (found.size() == 2) {
            S.saves_detail += " Another save folder is there too: to import it instead, " + std::string(other) + ".";
        } else if (found.size() > 2) {
            S.saves_detail += " " + std::to_string(found.size() - 1) +
                              " other save folders are there too: to import one of them, " + other + ".";
        }
    });
}

void ConfirmSaves() {
    fs::path from;
    {
        std::scoped_lock lock{S.lock};
        if (S.playing || S.saves != Snapshot::Saves::Confirm) return;
        from = S.saves_from;
    }
    fs::path backup;
    recomp_saves_write_begin();   // (save sync reads the saves only once they are in place)
    const std::string error = ImportSaves(from, backup);
    recomp_saves_write_end();
    Say("launcher: saves: import from %s: %s\n", Utf8(from).c_str(), error.empty() ? "done" : error.c_str());
    if (error.empty()) recomp_saves_retry();   // save sync: the server asked again, with these saves as this device's
    std::scoped_lock lock{S.lock};
    S.saves = error.empty() ? Snapshot::Saves::Done : Snapshot::Saves::Failed;
    S.saves_note = !error.empty() ? error
        : backup.empty()          ? "Saves imported."
                                  : "Saves imported. The previous ones are in " + Utf8(backup.make_preferred()) + ".";
    S.saves_from.clear();
    S.saves_detail.clear();
    S.dirty = true;
}

void CancelSaves() {
    std::scoped_lock lock{S.lock};
    if (S.saves != Snapshot::Saves::Confirm) return;
    S.saves = Snapshot::Saves::Idle;
    S.saves_from.clear();
    S.saves_detail.clear();
    S.saves_note.clear();
    S.dirty = true;
}

// ---- updates: a newer release, downloaded and put in place of this installation's own files ----
// The releases of ALBW_UPDATE_REPO on GitHub (native/CMakeLists.txt; public releases), each with the packages
// tools/package makes: alinkbetweenscreens-<version>-windows-x64.zip (the program, its libraries and recomp/, in one folder),
// alinkbetweenscreens-<version>-x86_64.AppImage, alinkbetweenscreens-<version>-aarch64.AppImage and alinkbetweenscreens-<version>-macos-arm64.zip (alinkbetweenscreens.app). The launcher looks
// when it starts and offers the newest release above its own
// version that has this system's package (pre-releases too). Update downloads it, checks its SHA-256 against the
// release's digest, and then
//   - Windows: unpacks it (tar) into user/albw/update/; each file it has goes where the installation has it: the old one
//     renamed to <name>.updating-old (a running program and its libraries can be renamed, not overwritten), the new one
//     copied in; recomp/'s files the package no longer has are retired the same way; any failure puts the old files
//     back. The new program starts and deletes the old files.
//   - Linux: writes the new AppImage beside the running one and renames it over it (the same path: shortcuts, Steam's
//     too, keep working), then runs it in this process's place.
//   - macOS: unpacks the zip (ditto) into user/albw/update/, renames the running app to <name>.app.updating-old, moves
//     the new one to its place (the same path), then runs it in this process's place; it deletes the old app. Any
//     failure puts the old app back. An app macOS runs from a read-only copy (App Translocation: opened where the
//     download unpacked, not moved) cannot be updated: the release's page is offered instead.
//   - Android: the release's page is offered: Android itself installs the .apk opened from it over this one.
// The user folder is never touched: saves, settings, mods, the game file and the native code built from it, which
// stays valid unless the new version changes aot_runtime.h (CheckCode then asks for a rebuild). ALBW_UPDATE_URL: another
// address for the release list (any curl URL, file:// for tests; "off": no check). The log: user/albw/update.log.
struct Json {
    enum Type { Null, Bool, Number, String, Array, Object } type = Null;
    bool b = false;
    double n = 0;
    std::string s;
    std::vector<Json> items;
    std::vector<std::pair<std::string, Json>> members;
    const Json* Get(const char* key) const {
        for (const auto& [k, v] : members)
            if (k == key) return &v;
        return nullptr;
    }
    std::string Str(const char* key) const { const Json* v = Get(key); return v && v->type == String ? v->s : std::string{}; }
    bool Flag(const char* key) const { const Json* v = Get(key); return v && v->type == Bool && v->b; }
    double Num(const char* key) const { const Json* v = Get(key); return v && v->type == Number ? v->n : 0.; }
};
struct JsonReader {
    const std::string& t;
    std::size_t i = 0;
    bool ok = true;
    void Space() { while (i < t.size() && (t[i] == ' ' || t[i] == '\t' || t[i] == '\n' || t[i] == '\r')) i++; }
    bool Word(const char* w) {
        const std::size_t n = std::strlen(w);
        if (t.compare(i, n, w) != 0) return false;
        i += n;
        return true;
    }
    std::string Text() {   // at the opening quote
        std::string out;
        for (i++; i < t.size() && t[i] != '"'; ) {
            const char c = t[i++];
            if (c != '\\' || i >= t.size()) { out += c; continue; }
            const char e = t[i++];
            if (e == 'n') out += '\n';
            else if (e == 't') out += '\t';
            else if (e == 'r') out += '\r';
            else if (e == 'b') out += '\b';
            else if (e == 'f') out += '\f';
            else if (e == 'u') {   // UTF-8 (a surrogate pair's halves each as they are: rare in release lists)
                unsigned cp = 0;
                for (int k = 0; k < 4 && i < t.size(); k++) {
                    const char h = t[i++];
                    cp = cp * 16 + static_cast<unsigned>(h >= '0' && h <= '9' ? h - '0' : (h | 0x20) - 'a' + 10);
                }
                if (cp < 0x80) out += static_cast<char>(cp);
                else if (cp < 0x800) { out += static_cast<char>(0xC0 | cp >> 6); out += static_cast<char>(0x80 | (cp & 0x3F)); }
                else { out += static_cast<char>(0xE0 | cp >> 12); out += static_cast<char>(0x80 | (cp >> 6 & 0x3F)); out += static_cast<char>(0x80 | (cp & 0x3F)); }
            } else out += e;   // \" \\ \/
        }
        if (i >= t.size()) ok = false;
        else i++;
        return out;
    }
    Json Value(int depth = 0) {
        Json v;
        Space();
        if (i >= t.size() || depth > 64) { ok = false; return v; }
        const char c = t[i];
        if (c == '{' || c == '[') {
            const bool object = c == '{';
            v.type = object ? Json::Object : Json::Array;
            i++;
            Space();
            if (i < t.size() && t[i] == (object ? '}' : ']')) { i++; return v; }
            while (ok) {
                Space();
                if (object) {
                    if (i >= t.size() || t[i] != '"') { ok = false; break; }
                    std::string key = Text();
                    Space();
                    if (i >= t.size() || t[i] != ':') { ok = false; break; }
                    i++;
                    v.members.emplace_back(std::move(key), Value(depth + 1));
                } else {
                    v.items.push_back(Value(depth + 1));
                }
                Space();
                if (i < t.size() && t[i] == ',') { i++; continue; }
                if (i < t.size() && t[i] == (object ? '}' : ']')) { i++; break; }
                ok = false;
            }
        } else if (c == '"') {
            v.type = Json::String;
            v.s = Text();
        } else if (Word("true")) {
            v.type = Json::Bool;
            v.b = true;
        } else if (Word("false")) {
            v.type = Json::Bool;
        } else if (!Word("null")) {
            char* end = nullptr;
            v.type = Json::Number;
            v.n = std::strtod(t.c_str() + i, &end);
            const std::size_t used = static_cast<std::size_t>(end - (t.c_str() + i));
            if (!used) ok = false;
            i += used;
        }
        return v;
    }
};

// "v1.2.3", "1.2.3-test" -> {1, 2, 3}; empty when it is no version
std::vector<int> VersionOf(std::string s) {
    if (!s.empty() && (s[0] == 'v' || s[0] == 'V')) s.erase(0, 1);
    std::vector<int> parts;
    for (std::size_t i = 0; i < s.size() && s[i] >= '0' && s[i] <= '9';) {
        int n = 0;
        while (i < s.size() && s[i] >= '0' && s[i] <= '9') n = n * 10 + (s[i++] - '0');
        parts.push_back(n);
        if (i < s.size() && s[i] == '.') i++;
        else break;
    }
    return parts;
}
bool Newer(const std::vector<int>& a, const std::vector<int>& b) {
    for (std::size_t k = 0; k < std::max(a.size(), b.size()); k++) {
        const int x = k < a.size() ? a[k] : 0, y = k < b.size() ? b[k] : 0;
        if (x != y) return x > y;
    }
    return false;
}

fs::path UpdateFolder() { return S.user / "albw" / "update"; }
void UpdateLog(const std::string& said) {
    const std::string text = HideHome(said);
    std::error_code e;
    fs::create_directories(UpdateFolder().parent_path(), e);
    std::ofstream f(S.user / "albw" / "update.log", std::ios::binary | std::ios::app);
    f << text << "\n";
    Say("launcher: update: %s\n", text.c_str());
}
void UpdateStatus(Snapshot::Update state, const std::string& note, float progress = -1.f) {
    std::scoped_lock lock{S.lock};
    S.update = state;
    S.update_note = note;
    S.update_progress = progress;
    S.dirty = true;
}
std::string Megabytes(std::uint64_t bytes) {
    char buf[32];
    std::snprintf(buf, sizeof buf, "%.1f MB", static_cast<double>(bytes) / (1 << 20));
    return buf;
}

// a tool for the update (curl, tar), waited for; with `file` and `total`, the file's growth as the progress
bool UpdateTool(const std::vector<std::string>& argv, const fs::path& file = {}, std::uint64_t total = 0) {
    std::string cmd;
    for (const auto& a : argv) cmd += (cmd.empty() ? "" : " ") + a;
    UpdateLog("> " + cmd);
    Child c;
    if (!Spawn(argv, {}, false, S.user / "albw" / "update.log", true, c)) { UpdateLog("could not start"); return false; }
    {
        std::scoped_lock lock{S.lock};
        S.update_tool = c;
    }
    int code;
    while ((code = Poll(c, false)) == -1) {
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        if (file.empty() || !total) continue;
        std::error_code e;
        const std::uint64_t size = fs::exists(file, e) ? fs::file_size(file, e) : 0;
        UpdateStatus(Snapshot::Update::Working, "Downloading: " + Megabytes(size) + " of " + Megabytes(total),
                     static_cast<float>(std::min(size, total)) / static_cast<float>(total));
    }
    {
        std::scoped_lock lock{S.lock};
        S.update_tool = Child{};
    }
    Close(c);
    if (code) UpdateLog("(exit " + std::to_string(code) + ")");
    return code == 0;
}

// The package this system takes, and whether this installation can be updated in place (a release's: its recomp/
// beside the program, or an AppImage, in a folder it can write to; not a development build)
const char* PackageSuffix() {
#ifdef _WIN32
    return "-windows-x64.zip";
#elif defined(__APPLE__)
    return "-macos-arm64.zip";
#elif defined(__ANDROID__)
    return "-android-arm64.apk";
#elif defined(__aarch64__)
    return "-aarch64.AppImage";
#else
    return "-x86_64.AppImage";
#endif
}
bool Installable() {
    std::error_code e;
#ifdef __ANDROID__
    (void)e;
    return false;   // (Android installs an app's update itself: the page's .apk, opened)
#elif defined(_WIN32)
    const fs::path dir = ExePath().parent_path();
    return fs::is_regular_file(dir / "recomp" / "tools" / "albw" / "recomp" / "build_module.py", e) && Writable(dir);
#elif defined(__APPLE__)
    const fs::path bundle = AppBundle();
    return !bundle.empty() && Utf8(bundle).find("/AppTranslocation/") == std::string::npos &&
           fs::is_regular_file(bundle / "Contents" / "Resources" / "recomp" / "tools" / "albw" / "recomp" / "build_module.py", e) &&
           Writable(bundle.parent_path()) && Writable(bundle / "Contents");
#else
    const char* image = std::getenv("APPIMAGE");
    return image && *image && fs::is_regular_file(FromUtf8(image), e) && Writable(FromUtf8(image).parent_path());
#endif
}

// A release list's newest release above this version with a package for here: offered (apply: the Game tab shows it),
// or only looked for (UpdateWaiting). False when there is none.
bool ReadOffer(const std::string& text, bool apply) {
    JsonReader reader{text};
    const Json releases = reader.Value();
    if (!reader.ok || releases.type != Json::Array) {
        if (apply) UpdateLog("the release list could not be read");
        return false;
    }
    const std::vector<int> current = VersionOf(ALBW_NATIVE_VERSION);
    std::vector<int> best_version = current;
    const Json *best = nullptr, *best_asset = nullptr;
    for (const Json& r : releases.items) {
        if (r.type != Json::Object || r.Flag("draft")) continue;
        const std::vector<int> v = VersionOf(r.Str("tag_name"));
        if (v.empty() || !Newer(v, best_version)) continue;
        const Json* assets = r.Get("assets");
        if (!assets) continue;
        for (const Json& a : assets->items) {
            const std::string name = a.Str("name"), suffix = PackageSuffix();
            if (name.size() > suffix.size() && name.compare(name.size() - suffix.size(), suffix.size(), suffix) == 0 &&
                !a.Str("browser_download_url").empty()) {
                best = &r;
                best_asset = &a;
                best_version = v;
                break;
            }
        }
    }
    if (!best) {
        if (apply) UpdateLog("A Link Between Screens " ALBW_NATIVE_VERSION " is the newest");
        return false;
    }
    std::string version = best->Str("tag_name");
    if (!version.empty() && (version[0] == 'v' || version[0] == 'V')) version.erase(0, 1);
    const bool installable = Installable();
    if (!apply) {   // (only one that Update now can put in place: a download page alone is not worth the launcher)
        if (installable) Say("launcher: A Link Between Screens %s waits (the last look found it)\n", version.c_str());
        return installable;
    }
    std::string sha256 = best_asset->Str("digest");
    if (sha256.rfind("sha256:", 0) == 0) sha256.erase(0, 7);
    else sha256.clear();
    UpdateLog("offered: A Link Between Screens " + version + " (" + best_asset->Str("name") + ")" + (installable ? "" : ", not here: the page"));
    std::scoped_lock lock{S.lock};
    S.update = Snapshot::Update::Available;
    S.update_version = version;
    S.update_page = best->Str("html_url");
    S.update_url = best_asset->Str("browser_download_url");
    S.update_sha256 = sha256;
    S.update_size = static_cast<std::uint64_t>(best_asset->Num("size"));
    S.update_installable = installable;
    S.update_note = installable ? "A " + Megabytes(S.update_size) + " download. Your saves, settings, mods and the native code stay."
#ifdef __ANDROID__
                                : std::string("Download its .apk from the page and open it: Android installs it over this one. "
                                              "Your saves, settings, mods and the native code stay.");
#else
                                : std::string("Download it from its page.");
#endif
    S.dirty = true;
    return true;
}

// the release list (a worker thread, when the launcher starts, or while a game started without it runs): the newest
// release above this version, if any. The list stays in the update folder for UpdateWaiting.
void CheckForUpdate() {
    std::string url = "https://api.github.com/repos/" ALBW_UPDATE_REPO "/releases?per_page=20";
    if (const char* u = std::getenv("ALBW_UPDATE_URL"); u && *u) url = u;
    if (url == "off") return;
    std::error_code e;
    fs::create_directories(UpdateFolder(), e);
    const fs::path list = UpdateFolder() / "releases.json";
    fs::remove(list, e);
#ifdef __ANDROID__   // (Android has no curl: the app's own request, as the bug reports'. Until 0.0.3 the app never looked: no
                     // update was offered on a phone, 2026-12-12)
    const int status = albw_android_http("GET", url.c_str(), "Accept: application/vnd.github+json\nUser-Agent: albs-launcher/" ALBW_NATIVE_VERSION "\n",
                                         "", Utf8(list).c_str());
    if (status != 200) {
        UpdateLog("no release list from " + url + " (" + std::to_string(status) + ")");
        fs::remove(list, e);
        return;
    }
#else
    const std::string curl = SystemTool("curl");
    if (curl.empty()) return;
    if (!UpdateTool({curl, "-sSfL", "--max-time", "20", "--connect-timeout", "10", "-H", "Accept: application/vnd.github+json",
                     "-o", Utf8(list), url})) {
        UpdateLog("no release list from " + url);
        return;
    }
#endif
    ReadOffer(ReadText(list), true);
}

// A game started without the launcher (alinkbetweenscreens-direct, Skip the launcher): a newer release that the last look found
// (its list, kept in the update folder), for the launcher to offer in place of the game. Nothing is downloaded here, so
// the game starts at once; the look itself is made while it runs (PlayWithoutLauncher).
bool UpdateWaiting() {
    if (const char* u = std::getenv("ALBW_UPDATE_URL"); u && !std::strcmp(u, "off")) return false;
    const std::string text = ReadText(UpdateFolder() / "releases.json");
    return !text.empty() && ReadOffer(text, false);
}

// the leftovers of an update: the old files (once the old program has ended) and the unpacked package
void CleanUpdate() {
    std::error_code e;
    fs::remove_all(UpdateFolder() / "unpacked", e);
    for (const auto& entry : fs::directory_iterator(UpdateFolder(), e))
        if (entry.path().extension() == ".zip") fs::remove(entry.path(), e);
#ifdef _WIN32
    const fs::path install = ExePath().parent_path();
    for (int attempt = 0; attempt < 40; attempt++) {   // 20 s: the old program may still be ending
        std::vector<fs::path> old;
        for (const auto& entry : fs::directory_iterator(install, e))
            if (Utf8(entry.path().filename()).find(".updating-old") != std::string::npos) old.push_back(entry.path());
        if (fs::is_directory(install / "recomp", e))
            for (const auto& entry : fs::recursive_directory_iterator(install / "recomp", e))
                if (Utf8(entry.path().filename()).find(".updating-old") != std::string::npos) old.push_back(entry.path());
        bool left = false;
        for (const auto& p : old) {
            fs::remove(p, e);
            left |= static_cast<bool>(e);
        }
        if (!left) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
    }
#elif defined(__APPLE__)
    if (const fs::path bundle = AppBundle(); !bundle.empty()) {   // the old app (this process replaced its program)
        fs::path old = bundle;
        old += ".updating-old";
        if (fs::exists(old, e)) fs::remove_all(old, e);
    }
#endif
}

#ifdef _WIN32
// <path>.updating-old, or <path>.updating-old2... when an earlier one cannot be removed yet
fs::path OldName(const fs::path& p) {
    std::error_code e;
    for (int n = 1;; n++) {
        fs::path old = p;
        old += n == 1 ? std::string(".updating-old") : ".updating-old" + std::to_string(n);
        fs::remove(old, e);
        if (!fs::exists(old, e)) return old;
    }
}

// the unpacked package's files in place of this installation's (see above); "" when done
std::string InstallWindows(const fs::path& zip) {
    std::error_code e;
    const fs::path install = ExePath().parent_path(), unpacked = UpdateFolder() / "unpacked";
    fs::remove_all(unpacked, e);
    fs::create_directories(unpacked, e);
    const std::string tar = SystemTool("tar");
    if (tar.empty()) return "Unpacking needs tar, which this system does not have.";
    UpdateStatus(Snapshot::Update::Working, "Unpacking");
    if (!UpdateTool({tar, "-xf", Utf8(zip), "-C", Utf8(unpacked)})) return "The download could not be unpacked.";
    fs::path root;   // the package's folder: the one with albs.exe (alinkbetweenscreens.exe before 0.1.0q)
    const auto has_program = [&](const fs::path& d) {
        return fs::is_regular_file(d / "albs.exe", e) || fs::is_regular_file(d / "alinkbetweenscreens.exe", e);
    };
    if (has_program(unpacked)) root = unpacked;
    else
        for (const auto& entry : fs::directory_iterator(unpacked, e))
            if (has_program(entry.path())) root = entry.path();
    if (root.empty() || !fs::is_regular_file(root / "recomp" / "tools" / "albw" / "recomp" / "build_module.py", e))
        return "The download is not an A Link Between Screens package.";
    std::vector<fs::path> files;   // relative to the package
    for (const auto& entry : fs::recursive_directory_iterator(root, e))
        if (entry.is_regular_file(e)) files.push_back(fs::relative(entry.path(), root, e));
    UpdateStatus(Snapshot::Update::Working, "Putting the new files in place");
    struct Placed { fs::path dest, old; };
    std::vector<Placed> placed;
    const auto undo = [&] {
        std::error_code u;
        for (auto it = placed.rbegin(); it != placed.rend(); ++it) {
            fs::remove(it->dest, u);
            if (!it->old.empty()) fs::rename(it->old, it->dest, u);
        }
    };
    for (const auto& rel : files) {
        const fs::path dest = install / rel;
        fs::path old;
        if (fs::exists(dest, e)) {
            old = OldName(dest);
            fs::rename(dest, old, e);
            if (e) { undo(); return "Could not replace " + Utf8(rel) + " (" + e.message() + ")."; }
        }
        fs::create_directories(dest.parent_path(), e);
        fs::copy_file(root / rel, dest, e);
        placed.push_back({dest, old});
        if (e) { undo(); return "Could not write " + Utf8(rel) + " (" + e.message() + ")."; }
    }
    // the recompiler's files the new package no longer has: retired with the old ones (deleted by the new program)
    std::set<fs::path> fresh;
    for (const auto& rel : files) fresh.insert(install / rel);
    std::vector<fs::path> stale;
    for (const auto& entry : fs::recursive_directory_iterator(install / "recomp", e))
        if (entry.is_regular_file(e) && !fresh.count(entry.path()) &&
            Utf8(entry.path().filename()).find(".updating-old") == std::string::npos)
            stale.push_back(entry.path());
    for (const auto& p : stale) fs::rename(p, OldName(p), e);
    UpdateLog("installed " + std::to_string(files.size()) + " files into " + Utf8(install));
    S.restart_into = install / (fs::is_regular_file(install / "albs.exe", e) ? "albs.exe" : "alinkbetweenscreens.exe");
    return {};
}
#elif defined(__APPLE__)
// the downloaded app in place of this one (see above); "" when done
std::string InstallMac(const fs::path& zip) {
    std::error_code e;
    const fs::path bundle = AppBundle(), unpacked = UpdateFolder() / "unpacked";
    if (bundle.empty()) return "This program is not in an app bundle.";
    fs::remove_all(unpacked, e);
    fs::create_directories(unpacked, e);
    UpdateStatus(Snapshot::Update::Working, "Unpacking");
    if (!UpdateTool({"/usr/bin/ditto", "-x", "-k", Utf8(zip), Utf8(unpacked)})) return "The download could not be unpacked.";
    const auto is_package = [&](const fs::path& app) {
        return app.extension() == ".app" &&
               fs::is_regular_file(app / "Contents" / "Resources" / "recomp" / "tools" / "albw" / "recomp" / "build_module.py", e) &&
               fs::is_regular_file(app / "Contents" / "MacOS" / "alinkbetweenscreens", e);
    };
    fs::path app;   // the package's app: at the top or in its folder
    for (const auto& entry : fs::directory_iterator(unpacked, e)) {
        if (is_package(entry.path())) { app = entry.path(); break; }
        if (entry.is_directory(e))
            for (const auto& inner : fs::directory_iterator(entry.path(), e))
                if (is_package(inner.path())) { app = inner.path(); break; }
        if (!app.empty()) break;
    }
    if (app.empty()) return "The download is not an A Link Between Screens package.";
    UpdateStatus(Snapshot::Update::Working, "Putting the new version in place");
    fs::path old = bundle;
    old += ".updating-old";
    fs::remove_all(old, e);
    fs::rename(bundle, old, e);
    if (e) return "Could not replace " + Utf8(bundle.filename()) + " (" + e.message() + ").";
    fs::rename(app, bundle, e);
    if (e) {
        const std::string why = e.message();
        std::error_code u;
        fs::rename(old, bundle, u);
        return "Could not put the new version in place (" + why + ").";
    }
    UpdateLog("installed " + Utf8(bundle));
    S.restart_into = bundle / "Contents" / "MacOS" / "alinkbetweenscreens";
    return {};
}
#else
// the new AppImage over the running one (see above); "" when done
std::string InstallLinux(const fs::path& download) {
    std::error_code e;
    const fs::path image = FromUtf8(std::getenv("APPIMAGE"));
    if (chmod(download.c_str(), 0755)) return "The new AppImage could not be made executable.";
    fs::rename(download, image, e);
    if (e) return "Could not replace the AppImage (" + e.message() + ").";
    UpdateLog("installed " + Utf8(image));
    S.restart_into = image;
    return {};
}
#endif

// Update (a worker thread): download, check, put in place; the launcher then closes and the new version starts
void StartUpdate() {
    std::string url, sha256;
    std::uint64_t size;
    {
        std::scoped_lock lock{S.lock};
        if (!S.update_installable || S.update == Snapshot::Update::Working || S.update == Snapshot::Update::None ||
            S.building || S.playing)
            return;
        S.update = Snapshot::Update::Working;
        S.update_note = "Starting the download";
        S.update_progress = 0.f;
        S.dirty = true;
        url = S.update_url;
        sha256 = S.update_sha256;
        size = S.update_size;
    }
    if (S.update_worker.joinable()) S.update_worker.join();
    S.update_worker = std::thread([url, sha256, size] {
        const std::string error = [&]() -> std::string {
            const std::string curl = SystemTool("curl");
            if (curl.empty()) return "Downloading needs curl, which this system does not have.";
            std::error_code e;
            fs::create_directories(UpdateFolder(), e);
#if defined(_WIN32) || defined(__APPLE__)
            const fs::path file = UpdateFolder() / "alinkbetweenscreens-update.zip";
#else
            fs::path file = FromUtf8(std::getenv("APPIMAGE"));
            file += ".download";
#endif
            fs::remove(file, e);
            if (!UpdateTool({curl, "-sSfL", "--retry", "2", "--connect-timeout", "30", "-o", Utf8(file), url}, file, size)) {
                fs::remove(file, e);
                return "The download failed. Check the internet connection.";
            }
            if (!sha256.empty()) {
                UpdateStatus(Snapshot::Update::Working, "Checking the download");
                const std::string actual = Sha256(file);
                if (actual != sha256) {
                    fs::remove(file, e);
                    UpdateLog("SHA-256 " + actual + ", expected " + sha256);
                    return "The download is not the release's file (its SHA-256 differs).";
                }
            }
#ifdef _WIN32
            return InstallWindows(file);
#elif defined(__APPLE__)
            return InstallMac(file);
#else
            return InstallLinux(file);
#endif
        }();
        if (!error.empty()) {
            UpdateLog("failed: " + error);
            UpdateStatus(Snapshot::Update::Failed, error);
            return;
        }
        UpdateStatus(Snapshot::Update::Working, "Starting the new version");
        std::scoped_lock lock{S.lock};
        S.quit = true;   // albw_launcher_main closes the window and starts it
    });
}

void OpenPage(const std::string& url) {
    if (url.rfind("https://", 0) != 0) return;
#ifdef _WIN32
    ShellExecuteW(nullptr, L"open", Wide(url).c_str(), nullptr, nullptr, SW_SHOWNORMAL);
#elif defined(__ANDROID__)
    albw_android_open_url(url.c_str());   // the system's browser (AlbwActivity)
#else
    Child c;
#ifdef __APPLE__
    if (Spawn({"/usr/bin/open", url}, {}, false, {}, true, c)) std::thread([c]() mutable { Poll(c, true); Close(c); }).detach();
#else
    if (Spawn({"xdg-open", url}, {}, false, {}, true, c)) std::thread([c]() mutable { Poll(c, true); Close(c); }).detach();
#endif
#endif
}

// ---- zip files (the randomizer's release) ----
#ifdef ALBW_HAVE_ZLIB
// A zip's files under a folder of it (`under`, empty: all of them), into `to`: "" when all are there and whole, else what
// went wrong. step: the files done, how many there are, and the part of their bytes (0 to 1)
std::string Unzip(const fs::path& zip, const fs::path& to, const std::string& under, const std::function<bool()>& canceled,
                  const std::function<void(std::size_t, std::size_t, float)>& step) {
    const std::string damaged = "The download is damaged. Try again.";
    std::ifstream f(zip, std::ios::binary);
    if (!f) return "The download could not be opened.";
    f.seekg(0, std::ios::end);
    const std::uint64_t size = static_cast<std::uint64_t>(f.tellg());
    const auto u16 = [](const unsigned char* p) { return std::uint32_t{p[0]} | std::uint32_t{p[1]} << 8; };
    const auto u32 = [](const unsigned char* p) {
        return std::uint32_t{p[0]} | std::uint32_t{p[1]} << 8 | std::uint32_t{p[2]} << 16 | std::uint32_t{p[3]} << 24;
    };
    // the end of the central directory: in the last 22 bytes, or before a comment of up to 64 KiB
    const std::uint64_t tail = std::min<std::uint64_t>(size, 22 + 65535);
    if (tail < 22) return "The download is not a zip file.";
    std::vector<unsigned char> end(static_cast<std::size_t>(tail));
    f.seekg(static_cast<std::streamoff>(size - tail));
    f.read(reinterpret_cast<char*>(end.data()), static_cast<std::streamsize>(tail));
    if (!f) return "The download could not be read.";
    std::size_t eocd = end.size();
    for (std::size_t i = end.size() - 22 + 1; i-- > 0;) {
        if (u32(&end[i]) == 0x06054b50) { eocd = i; break; }
    }
    if (eocd == end.size()) return "The download is not a zip file.";
    const std::uint32_t count = u16(&end[eocd + 10]), dir_size = u32(&end[eocd + 12]), dir_at = u32(&end[eocd + 16]);
    if (count == 0xFFFF || dir_at == 0xFFFFFFFF || std::uint64_t{dir_at} + dir_size > size) return damaged;
    std::vector<unsigned char> dir(dir_size);
    f.seekg(dir_at);
    f.read(reinterpret_cast<char*>(dir.data()), dir_size);
    if (!f) return "The download could not be read.";
    struct Entry {
        std::string rel;
        std::uint32_t method, crc, packed, size, at;
    };
    std::vector<Entry> files;
    std::uint64_t total = 0;
    for (std::size_t p = 0, i = 0; i < count; ++i) {
        if (p + 46 > dir.size() || u32(&dir[p]) != 0x02014b50) return damaged;
        const std::uint32_t method = u16(&dir[p + 10]), crc = u32(&dir[p + 16]), packed = u32(&dir[p + 20]),
                            unpacked = u32(&dir[p + 24]), name_size = u16(&dir[p + 28]), at = u32(&dir[p + 42]);
        if (p + 46 + name_size > dir.size()) return damaged;
        const std::string name(reinterpret_cast<const char*>(&dir[p + 46]), name_size);
        p += 46 + name_size + u16(&dir[p + 30]) + u16(&dir[p + 32]);
        const std::size_t title = name.find(under);
        if (title == std::string::npos || name.empty() || name.back() == '/') continue;
        const std::string rel = name.substr(title + under.size());
        bool safe = !rel.empty() && rel.find_first_of("\\:") == std::string::npos;   // never out of the pack's folder
        for (std::size_t s = 0; safe && s <= rel.size();) {
            std::size_t e = rel.find('/', s);
            if (e == std::string::npos) e = rel.size();
            const std::string part = rel.substr(s, e - s);
            safe = !part.empty() && part != "." && part != "..";
            s = e + 1;
        }
        if (!safe) {
            Say("launcher: left out of a download: %s\n", name.c_str());
            continue;
        }
        if (method != 0 && method != 8) return "The download's zip uses a compression this can't unpack.";
        files.push_back({rel, method, crc, packed, unpacked, at});
        total += unpacked;
    }
    if (files.empty()) return "The download holds nothing for this game.";
    std::uint64_t done = 0;
    std::vector<unsigned char> in(1 << 18), out(1 << 18);
    for (std::size_t n = 0; n < files.size(); ++n) {
        const Entry& entry = files[n];
        if (canceled()) return "Canceled.";
        unsigned char local[30];
        f.seekg(entry.at);
        f.read(reinterpret_cast<char*>(local), sizeof local);
        if (!f || u32(local) != 0x04034b50) return damaged;
        const std::uint64_t data = std::uint64_t{entry.at} + 30 + u16(local + 26) + u16(local + 28);
        if (data + entry.packed > size) return damaged;
        f.seekg(static_cast<std::streamoff>(data));
        const fs::path path = to / FromUtf8(entry.rel);
        std::error_code e;
        fs::create_directories(path.parent_path(), e);
        std::ofstream o(path, std::ios::binary | std::ios::trunc);
        if (!o) return "A file could not be written: " + entry.rel;
        z_stream z{};
        if (entry.method == 8 && inflateInit2(&z, -MAX_WBITS) != Z_OK) return "The download could not be unpacked.";
        uLong crc = crc32(0L, Z_NULL, 0);
        std::uint64_t left = entry.packed, written = 0;
        int result = Z_OK;
        bool bad = false;
        while (!bad && (left > 0 || (entry.method == 8 && result != Z_STREAM_END))) {
            const std::size_t got = static_cast<std::size_t>(std::min<std::uint64_t>(left, in.size()));
            if (got) {
                f.read(reinterpret_cast<char*>(in.data()), static_cast<std::streamsize>(got));
                if (!f) { bad = true; break; }
                left -= got;
            }
            if (entry.method == 0) {   // stored
                o.write(reinterpret_cast<const char*>(in.data()), static_cast<std::streamsize>(got));
                crc = crc32(crc, in.data(), static_cast<uInt>(got));
                written += got;
                continue;
            }
            z.next_in = in.data();
            z.avail_in = static_cast<uInt>(got);
            do {
                z.next_out = out.data();
                z.avail_out = static_cast<uInt>(out.size());
                result = inflate(&z, Z_NO_FLUSH);
                if (result != Z_OK && result != Z_STREAM_END && result != Z_BUF_ERROR) { bad = true; break; }
                const std::size_t made = out.size() - z.avail_out;
                o.write(reinterpret_cast<const char*>(out.data()), static_cast<std::streamsize>(made));
                crc = crc32(crc, out.data(), static_cast<uInt>(made));
                written += made;
            } while (z.avail_out == 0 && result != Z_STREAM_END);
            if (!got && result != Z_STREAM_END) bad = true;   // its data ended before its stream
        }
        if (entry.method == 8) inflateEnd(&z);
        o.close();
        if (bad || written != entry.size || crc != entry.crc) return damaged;
        if (!o) return "A file could not be written: " + entry.rel;
        done += entry.size;
        step(n + 1, files.size(), total ? static_cast<float>(static_cast<double>(done) / static_cast<double>(total)) : 0.f);
    }
    return {};
}
#endif

// ---- the randomizer (the MODS tab; discussion #14): rickfay's A Link Between Worlds Randomizer ----
// github.com/rickfay/z17-randomizer, GPL-2.0, its v0.4.0: a program of its own, not part of this one. The launcher
// downloads its release the first time (pinned by SHA-256), writes the player's options as one of its presets, and runs it
// on the player's dump (the USA release: the only one it takes). What it makes is a game mod (a code patch, an exheader
// and changed files): it goes to mods/game/Randomizer <seed>/ with a marker (NativeMods::SeedMarker) that names the seed,
// and the spoiler log it wrote beside it. Only one seed is on at a time; on, the game is started with that seed's own
// saves and quick save (user/albw/randomizer/saves/<its folder>/) and without save sync, so the normal game's are never
// touched (StartGame). Its program waits for Enter at the end: it is ended once it has said it is done.
constexpr const char* RandomizerVersion = "v0.4.0";
constexpr const char* RandomizerPageUrl = "https://github.com/rickfay/z17-randomizer";
#if defined(_WIN32) && defined(_M_X64) || defined(_WIN32) && defined(__x86_64__)
constexpr const char* RandomizerZip = "albwr-x86_64-pc-windows-gnu.zip";
constexpr const char* RandomizerSha = "3542a65e145cdaddf863b4a18799e9181691c320aaf4cf0c4bf2cedfdc1c3b6b";
#elif defined(__APPLE__) && defined(__aarch64__)
constexpr const char* RandomizerZip = "albwr-aarch64-apple-darwin.zip";
constexpr const char* RandomizerSha = "2f2b6514994e052f2ae2396c69ae0ff4cc32234415b81db75e11be590697a462";
#elif defined(__linux__) && !defined(__ANDROID__) && defined(__x86_64__)
constexpr const char* RandomizerZip = "albwr-x86_64-unknown-linux-musl.zip";
constexpr const char* RandomizerSha = "30b38d5ebedfde5f808933df3c6e4d270a9adb2df7b22f5a51fd9be306997f99";
#elif defined(__linux__) && !defined(__ANDROID__) && defined(__aarch64__)
constexpr const char* RandomizerZip = "albwr-aarch64-unknown-linux-musl.zip";
constexpr const char* RandomizerSha = "8f63821d9ae72d684f2bf218f7e89e5f1d8e0fdc439ec9dec4ca58a863e50356";
#else
constexpr const char* RandomizerZip = "";   // (Android: no program can be run from a download there)
constexpr const char* RandomizerSha = "";
#endif
#ifdef _WIN32
constexpr const char* RandomizerExe = "albw-randomizer.exe";
#else
constexpr const char* RandomizerExe = "albw-randomizer";
#endif

struct RandomizerJob {
    std::mutex lock;
    std::thread worker;
    Child tool;          // curl or the randomizer, while it runs
    bool cancel = false;
    int state = 0;       // Randomizer::Snapshot::state
    bool added = false;  // Randomizer::Snapshot::added
    std::string note;
    float progress = -1.f;
    std::atomic<unsigned> changes{1};
};
RandomizerJob& RJ() {
    static RandomizerJob* job = new RandomizerJob;   // (never freed, as PJ)
    return *job;
}
fs::path RandomizerFolder() { return FromUtf8(NativeMods::UserFolder()) / "albw" / "randomizer"; }
void RandomizerStatus(int state, const std::string& note, float progress = -1.f, bool added = false) {
    {
        std::scoped_lock lock{RJ().lock};
        RJ().state = state;
        RJ().added = added;
        RJ().note = note;
        RJ().progress = progress;
    }
    RJ().changes++;
}
bool RandomizerCanceled() {
    std::scoped_lock lock{RJ().lock};
    return RJ().cancel;
}
// a seed is one of the game mods: the folder of the one that is on, or empty
std::string ActiveSeed() {
    for (const auto& mod : NativeMods::GameMods())
        if (NativeMods::Plays(mod) && !NativeMods::SeedTitle(mod).empty()) return mod.name;
    return {};
}
void UseSeed(const std::string& folder) {
    for (const auto& mod : NativeMods::GameMods())
        if (!NativeMods::SeedTitle(mod).empty() && mod.enabled != (mod.name == folder)) NativeMods::SetModEnabled(mod.name, mod.name == folder);
    Say("launcher: randomizer: %s\n", folder.empty() ? "the normal game" : folder.c_str());
    RJ().changes++;
}
std::vector<int> RandomizerValues() {
    namespace Rz = ALBW::Randomizer;
    const AlbwIni::File file(Utf8(S.settings));
    std::vector<int> v;
    for (const Rz::Option& o : Rz::Options) {
        const int n = static_cast<int>(file.Number("randomizer", o.key, o.standard));
        v.push_back(o.kind == Rz::Kind::Number ? std::clamp(n, o.low, o.high) : o.kind == Rz::Kind::Toggle ? (n != 0) : std::clamp(n, 0, Rz::CountOf(o.names) - 1));
    }
    return v;
}
// a child's output a line at a time, the child known to a cancel; its exit code
int RandomizerTool(const std::vector<std::string>& argv, const fs::path& cwd, const std::function<bool(const std::string&)>& line) {
    Child c;
    if (!Spawn(argv, cwd, true, {}, true, c)) return -1;
    {
        std::scoped_lock lock{RJ().lock};
        if (RJ().cancel) Kill(c);
        RJ().tool = c;
    }
    ReadLines(c, [&](const std::string& text) { if (line && line(text)) Kill(c); });
    const int code = Poll(c, true);
    {
        std::scoped_lock lock{RJ().lock};
        RJ().tool = Child{};
    }
    Close(c);
    return code;
}

// The seed made and put in the mods folder: "" and its folder in `made`, else what went wrong
std::string MakeSeed(const std::string& game, const std::string& number, const std::vector<int>& values, std::string& made) {
#ifndef ALBW_HAVE_ZLIB
    return "This build can't unpack zip files.";
#else
    namespace Rz = ALBW::Randomizer;
    std::error_code e;
    if (game.empty()) return "Choose your game file first (the GAME tab).";
    if (const std::string why = CheckGame(game); !why.empty()) return why;
    if (g_release != ALBW_USA) return "The randomizer takes only the USA game.";
    const std::string ext = Lower(Utf8(FromUtf8(game).extension()));
    if (ext == ".zcci" || ext == ".zcxi") return "The randomizer can't read a compressed game file: it needs the .3ds, .cci or .cxi.";
    const fs::path dir = RandomizerFolder(), tool = dir / RandomizerVersion, exe = tool / RandomizerExe;
    if (!fs::exists(exe, e)) {
        const std::string curl = SystemTool("curl");
        if (curl.empty()) return "Downloading the randomizer needs curl, which this system does not have.";
        const std::string url = std::string(RandomizerPageUrl) + "/releases/download/" + RandomizerVersion + "-release/" + RandomizerZip;
        const fs::path zip = dir / "download.zip", unpacked = dir / "unpacked";
        fs::create_directories(dir, e);
        fs::remove(zip, e);
        fs::remove_all(unpacked, e);
        RandomizerStatus(1, "Downloading the randomizer", .02f);
        Say("launcher: randomizer: downloading %s\n", url.c_str());
        const int code = RandomizerTool({curl, "-sSfL", "--retry", "2", "--connect-timeout", "30", "-o", Utf8(zip), url}, {}, {});
        if (RandomizerCanceled()) return "Canceled.";
        if (code != 0) return "The randomizer could not be downloaded. Check the internet connection.";
        if (Lower(Sha256(zip)) != RandomizerSha) { fs::remove(zip, e); return "The randomizer's download is damaged. Try again."; }
        const std::string why = Unzip(zip, unpacked, "", RandomizerCanceled, [](std::size_t, std::size_t, float) {});
        fs::remove(zip, e);
        if (!why.empty()) { fs::remove_all(unpacked, e); return why; }
#ifndef _WIN32
        fs::permissions(unpacked / RandomizerExe, fs::perms::owner_exec | fs::perms::group_exec | fs::perms::others_exec, fs::perm_options::add, e);
#endif
        fs::remove_all(tool, e);
        fs::rename(unpacked, tool, e);
        if (e || !fs::exists(exe, e)) return "The randomizer could not be unpacked.";
    }
    // the preset: the player's options by the randomizer's names
    std::string preset = std::string("{\n  \"seed\": ") + (number.empty() ? "0" : number) + ",\n  \"version\": \"" + RandomizerVersion + "\",\n  \"settings\": {\n";
    for (int i = 0; i < Rz::OptionCount; ++i) {
        const Rz::Option& o = Rz::Options[i];
        const int v = values[static_cast<std::size_t>(i)];
        preset += std::string("    \"") + o.key + "\": " +
                  (o.kind == Rz::Kind::Toggle ? (v ? "true" : "false") : o.kind == Rz::Kind::Number ? std::to_string(v) : "\"" + Rz::Nth(o.values, v) + "\"") + ",\n";
    }
    preset += "    \"user_exclusions\": []\n  }\n}\n";
    const fs::path out = dir / "out";
    fs::remove_all(out, e);
    fs::create_directories(out, e);
    fs::create_directories(tool / "presets", e);
    const std::string rom = Utf8(fs::absolute(FromUtf8(game), e).lexically_normal());
    if (!WriteText(tool / "presets" / "ALinkBetweenScreens.json", preset) ||
        !WriteText(tool / "config.json", "{\n  \"rom\": \"" + JsonEscape(rom) + "\",\n  \"output\": \"" + JsonEscape(Utf8(fs::absolute(out, e))) + "\"\n}\n"))
        return "The randomizer's options could not be written.";
    struct Step { const char* says; const char* note; float at; };
    static constexpr Step steps[] = {
        {"Calculating Seed Info", "Shuffling the items", .05f}, {"Generating Playthrough", "Checking that it can be finished", .12f},
        {"Generating Hints", "Writing the hints", .16f}, {"Loading ROM", "Reading your game", .2f}, {"Patching Randomized", "Placing the items", .25f},
        {"Patching Course", "Placing the items", .35f}, {"Building Replacement", "Making its files (about 20 seconds)", .45f}, {"Writing Patch", "Writing its files", .95f}};
    bool done = false;
    std::string trouble;
    RandomizerStatus(1, "Starting the randomizer", .03f);
    RandomizerTool({Utf8(exe), "--preset", "ALinkBetweenScreens"}, tool, [&](const std::string& text) {
        for (const Step& s : steps) if (text.find(s.says) != std::string::npos) RandomizerStatus(1, s.note, s.at);
        if (text.find("[ERROR]") != std::string::npos && trouble.empty()) trouble = Trim(text.substr(text.find("[ERROR]") + 7));
        done |= text.find("Successfully Generated") != std::string::npos;
        return done;   // (it waits for Enter now: ended)
    });
    if (RandomizerCanceled()) return "Canceled.";
    const fs::path mod = out / "00040000000EC300";
    if (!done || !fs::exists(mod / "code.ips", e)) {
        Say("launcher: randomizer: it failed: %s\n", trouble.empty() ? "no word why" : trouble.c_str());
        if (!number.empty() && !trouble.empty()) return "Seed " + number + " can't be made with these options. Try another number, or leave it empty for any.";
        return trouble.empty() ? "The randomizer stopped without making a seed." : "The randomizer could not make the seed: " + trouble;
    }
    std::string spoiler;
    for (const auto& f : fs::directory_iterator(out, e)) if (f.path().extension() == ".json") spoiler = ReadText(f.path());
    const std::string seed = JsonValue(spoiler, "seed"), hash = JsonValue(spoiler, "hash");
    const fs::path mods = FromUtf8(NativeMods::GameModFolder());
    fs::create_directories(mods, e);
    made = "Randomizer " + (seed.empty() ? std::string("seed") : seed);
    for (int n = 2; fs::exists(mods / FromUtf8(made), e); ++n) made = "Randomizer " + seed + " (" + std::to_string(n) + ")";
    WriteText(mod / "spoiler.json", spoiler);
    if (!WriteText(mod / NativeMods::SeedMarker, "{\n \"seed\": \"" + JsonEscape(seed) + "\",\n \"hash\": \"" + JsonEscape(hash) + "\",\n \"randomizer\": \"" +
                                                    RandomizerPageUrl + " " + RandomizerVersion + "\"\n}\n"))
        return "The seed could not be written.";
    fs::rename(mod, mods / FromUtf8(made), e);
    if (e) return "The seed could not be put in the game mods folder: " + e.message();
    fs::remove_all(out, e);
    return {};
#endif
}

void StartRandomizer(const std::string& typed) {
    RandomizerJob& job = RJ();
    std::string game;
    { std::scoped_lock lock{S.lock}; game = S.game; }
    {
        std::scoped_lock lock{job.lock};
        if (job.state == 1) return;
        job.state = 1;
        job.added = false;
        job.note = "Starting";
        job.progress = 0.f;
        job.cancel = false;
    }
    job.changes++;
    std::string number;
    for (const char c : typed) if (c >= '0' && c <= '9') number += c;
    number.erase(0, std::min(number.find_first_not_of('0'), number.size()));
    if (number.size() > 10 || std::strtoull(number.c_str(), nullptr, 10) > 0xFFFFFFFFull) number = "4294967295";
    if (job.worker.joinable()) job.worker.join();
    job.worker = std::thread([game, number, values = RandomizerValues()] {
        const auto started = std::chrono::steady_clock::now();
        std::string made;
        const std::string error = MakeSeed(game, number, values, made);
        const long seconds = static_cast<long>(std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now() - started).count());
        if (error == "Canceled.") {
            RandomizerStatus(0, "");
        } else if (!error.empty()) {
            Say("launcher: randomizer: no seed (%ld s): %s\n", seconds, error.c_str());
            RandomizerStatus(3, error);
        } else {
            UseSeed(made);
            Say("launcher: randomizer: %s made in %ld s\n", made.c_str(), seconds);
            RandomizerStatus(2, "Ready: press Play on the GAME tab and begin a new file. Where everything is: spoiler.json in its folder (Open the mods folder, below).");
        }
    });
}
// ---- Archipelago (the MODS tab; discussion #24): a game of a multiworld, played with its own client (archipelago.cpp) ----
// The add-on (github.com/randomsalience/albw-archipelago) patches the player's dump itself and makes a zip with a mod's folder in
// it, 00040000000EC300; its mod_path setting puts that folder where it is told as well. Either way it becomes a seed here:
// "Archipelago <player> <seed>" in the game mods folder, with the randomizer's marker, so it is chosen, played and given its own
// saves as the randomizer's seeds are. The same game patched again takes its old folder's place and keeps its saves.
constexpr const char* ArchipelagoPageUrl = "https://github.com/randomsalience/albw-archipelago";
constexpr const char* ArchipelagoFolder = "00040000000EC300";

// The mod's folder `from`, moved into the game mods folder as a seed: "" and its name in `made`, else what went wrong
std::string TakeArchipelago(const fs::path& from, std::string& made) {
    const NativeMods::ArchipelagoGame game = NativeMods::ArchipelagoOf(Utf8(from) + "/");
    if (!game.found) return "That isn't an Archipelago game for A Link Between Worlds.";
    std::string player;
    for (const char c : game.player) player += std::isalnum(static_cast<unsigned char>(c)) || c == '-' || c == '_' || c == ' ' ? c : '_';
    player = Trim(player);
    made = "Archipelago " + (player.empty() ? std::string("player") : player) + " " + std::to_string(game.seed);
    const fs::path to = FromUtf8(NativeMods::GameModFolder()) / FromUtf8(made), old = RandomizerFolder() / "archipelago.old";
    std::error_code e;
    if (!WriteText(from / NativeMods::SeedMarker, "{\n \"seed\": \"" + std::to_string(game.seed) + "\",\n \"hash\": \"" + JsonEscape(game.player) +
                                                      "\",\n \"archipelago\": \"" + ArchipelagoPageUrl + "\"\n}\n"))
        return "The Archipelago game could not be written.";
    fs::create_directories(old.parent_path(), e);
    fs::remove_all(old, e);
    e.clear();
    const bool again = fs::exists(to, e);
    if (again) fs::rename(to, old, e);
    if (!e) fs::rename(from, to, e);
    if (e) {
        const std::string why = e.message();
        if (again && !fs::exists(to, e)) fs::rename(old, to, e);
        return "The Archipelago game could not be put in the game mods folder: " + why;
    }
    fs::remove_all(old, e);
    Say("launcher: archipelago: %s %s\n", made.c_str(), again ? "made again" : "added");
    return {};
}
void ArchipelagoStatus(int state, const std::string& note, float progress = -1.f) { RandomizerStatus(state, note, progress, true); }
constexpr const char* ArchipelagoReady = "Ready: press Play on the GAME tab, begin a new file, and connect in Archipelago's client.";

// The button: the zip the add-on made, unpacked on the randomizer's thread
void AddArchipelago() {
    RandomizerJob& job = RJ();
    { std::scoped_lock lock{job.lock}; if (job.state == 1) return; }
    const std::string chosen = BrowseFile("", "The .zip Archipelago made from your .apalbw file", "Archipelago games", {"zip", "apalbw"});
    if (chosen.empty()) return;
    if (Lower(Utf8(FromUtf8(chosen).extension())) == ".apalbw") {
        ArchipelagoStatus(3, "Open the .apalbw file with Archipelago first: it makes a .zip beside it. Add that one here.");
        return;
    }
#ifndef ALBW_HAVE_ZLIB
    ArchipelagoStatus(3, "This build can't unpack a zip.");
#else
    { std::scoped_lock lock{job.lock}; job.cancel = false; }
    ArchipelagoStatus(1, "Unpacking", 0.f);
    if (job.worker.joinable()) job.worker.join();
    job.worker = std::thread([chosen] {
        const fs::path unpacked = RandomizerFolder() / "archipelago.new";
        std::error_code e;
        fs::remove_all(unpacked, e);
        std::string made, error = Unzip(FromUtf8(chosen), unpacked, std::string(ArchipelagoFolder) + "/", RandomizerCanceled,
                                        [](std::size_t, std::size_t, float part) { ArchipelagoStatus(1, "Unpacking", part); });
        if (const std::size_t at = error.find("The download"); at == 0) error = "The zip" + error.substr(12);   // (Unzip's words are a download's)
        if (error.empty()) error = TakeArchipelago(unpacked, made);
        fs::remove_all(unpacked, e);
        if (error == "Canceled.") ArchipelagoStatus(0, "");
        else if (!error.empty()) {
            Say("launcher: archipelago: not added: %s\n", error.c_str());
            ArchipelagoStatus(3, error);
        } else {
            UseSeed(made);
            ArchipelagoStatus(2, ArchipelagoReady);
        }
    });
#endif
}

// The folder the add-on's mod_path setting put in the game mods folder: taken once nothing in it has changed for three looks,
// one a second (it copies some 400 files), or at once (`now`: Play). "" or why it can't be played yet.
std::string AdoptArchipelago(bool now) {
    static std::uintmax_t last = 0;
    static int still = 0;
    const fs::path from = FromUtf8(NativeMods::GameModFolder()) / ArchipelagoFolder;
    std::error_code e;
    if (!NativeMods::ArchipelagoOf(Utf8(from) + "/").found) { last = 0; still = 0; return {}; }
    { std::scoped_lock lock{RJ().lock}; if (RJ().state == 1) return now ? "Wait until the seed is ready." : ""; }
    std::uintmax_t sum = 1;
    for (fs::recursive_directory_iterator it(from, e), end; !e && it != end; it.increment(e)) {
        std::error_code x;
        if (it->is_regular_file(x)) sum += 1 + it->file_size(x);
    }
    if (sum != last) { last = sum; still = 0; if (!now) return {}; }
    if (!now && ++still < 3) return {};
    std::string made;
    const std::string error = TakeArchipelago(from, made);
    last = 0;
    still = 0;
    if (!error.empty()) {
        Say("launcher: archipelago: %s\n", error.c_str());
        return error;
    }
    UseSeed(made);
    ArchipelagoStatus(2, ArchipelagoReady);
    return {};
}

void CancelRandomizer() {
    std::scoped_lock lock{RJ().lock};
    if (RJ().state != 1) return;
    RJ().cancel = true;
    Kill(RJ().tool);
}
void StopRandomizer() {
    CancelRandomizer();
    if (RJ().worker.joinable()) RJ().worker.join();
}

// ---- (3DNewLand's 60 FPS patch installer is not here: A Link Between Worlds runs at 60 itself) ----
// ---- bug reports: the REPORT tab, sent to the repository's GitHub Issues with a play session's log ----
// The player chooses the log of the session where the problem happened (user/logs: one for each start of the game, the
// newest 10 kept, runtime/log.c), writes what happened and where, and ticks the two checks the repository's bug report
// form asks for (.github/ISSUE_TEMPLATE/bug_report.yml). Sending signs them in to GitHub with its device sign-in: a code
// shown here and entered on github.com/login/device (the page opens by itself; a phone works too), for the project's
// GitHub App (ALBW_REPORT_CLIENT_ID), which may open issues on the repository and make gists, nothing else. The report is
// the player's own, under their GitHub name, so they see the replies. The sign-in is kept in memory until the launcher
// closes, never written to a file or a log. The log goes up first, as a secret gist named as its file, and the issue
// links it: no report goes without its log. The issue follows the form's headings, with the log's own lines on the
// build, the game, the PC, the display and the controllers. Requests go through curl, as the updates do (the Android
// app's through AlbwActivity), each logged to user/albw/report.log by its address and status only. Without a client ID
// or curl, the tab opens the repository's form in the browser and the logs folder instead.
constexpr const char* ReportRepo = ALBW_UPDATE_REPO;   // (the releases' repository takes the reports)
fs::path ReportFolder() { return S.user / "albw" / "report"; }
fs::path LogsFolder() { return S.user / "logs"; }

void ReportLog(const std::string& text) {
    std::error_code e;
    fs::create_directories(S.user / "albw", e);
    std::ofstream f(S.user / "albw" / "report.log", std::ios::binary | std::ios::app);
    f << text << "\n";
    Say("report: %s\n", text.c_str());
}

// The game's own session log ("alinkbetweenscreens_2026-11-22_17-58-50.log"); "" in the launcher, which writes none
std::string CurrentLogName() {
    const char* path = log_path();
    return path && *path ? Utf8(FromUtf8(path).filename()) : std::string{};
}

void ReportStatus(Snapshot::Report state, const std::string& note) {
    std::scoped_lock lock{S.lock};
    S.report = state;
    S.report_note = note;
    if (state != Snapshot::Report::SigningIn) S.report_code.clear();
    S.dirty = true;
}

bool ReportCanceled() {
    std::scoped_lock lock{S.lock};
    return S.report_cancel;
}

bool ReportOption() {
#ifdef __ANDROID__
    return *ALBW_REPORT_CLIENT_ID != 0;
#elif defined(__SWITCH__)
    return false;   // nothing here to send one with: the log is copied from the SD card
#else
    static const bool curl = !SystemTool("curl").empty();
    return *ALBW_REPORT_CLIENT_ID != 0 && curl;
#endif
}

// A JSON string of any text: quotes, backslashes and control characters escaped, broken UTF-8 as U+FFFD
std::string JsonText(const std::string& s) {
    std::string out = "\"";
    out.reserve(s.size() + s.size() / 16 + 2);
    for (std::size_t i = 0; i < s.size();) {
        const unsigned char c = static_cast<unsigned char>(s[i]);
        if (c < 0x80) {
            if (c == '"') out += "\\\"";
            else if (c == '\\') out += "\\\\";
            else if (c == '\n') out += "\\n";
            else if (c == '\r') out += "\\r";
            else if (c == '\t') out += "\\t";
            else if (c < 0x20 || c == 0x7F) { char b[8]; std::snprintf(b, sizeof b, "\\u%04x", c); out += b; }
            else out += static_cast<char>(c);
            i++;
            continue;
        }
        const std::size_t n = c >= 0xF5 ? 0 : c >= 0xF0 ? 4 : c >= 0xE0 ? 3 : c >= 0xC2 ? 2 : 0;
        bool whole = n && i + n <= s.size();
        for (std::size_t k = 1; whole && k < n; k++) whole = (static_cast<unsigned char>(s[i + k]) & 0xC0) == 0x80;
        if (whole) { out.append(s, i, n); i += n; }
        else { out += "\xEF\xBF\xBD"; i++; }
    }
    return out + "\"";
}

struct HttpReply {
    int status = 0;     // 0: no answer (no connection, stopped)
    std::string body;
};

// A request to GitHub: its status and body. `form`: the body is form fields, else JSON. With `signed_in`, the
// sign-in's token goes with it (a file curl reads its headers from, deleted at once: never on a command line).
HttpReply Http(const char* method, const std::string& url, const std::string& body, bool form, bool signed_in) {
    HttpReply r;
    std::error_code e;
    fs::create_directories(ReportFolder(), e);
    const fs::path request = ReportFolder() / "request.txt", headers = ReportFolder() / "headers.txt",
                   answer = ReportFolder() / "answer.txt", answer_head = ReportFolder() / "answer-headers.txt";
    std::string h = url.rfind("https://api.github.com/", 0) == 0
                        ? "Accept: application/vnd.github+json\nX-GitHub-Api-Version: 2022-11-28\n"
                        : "Accept: application/json\n";
    h += "User-Agent: albs-launcher/" ALBW_NATIVE_VERSION "\n";
    if (!body.empty()) h += form ? "Content-Type: application/x-www-form-urlencoded\n" : "Content-Type: application/json\n";
    if (signed_in) {
        std::scoped_lock lock{S.lock};
        if (!S.report_token.empty()) h += "Authorization: Bearer " + S.report_token + "\n";
    }
    fs::remove(answer, e);
    fs::remove(answer_head, e);
    if (!body.empty() && !WriteText(request, body)) {
        ReportLog("could not write " + Utf8(request));
        return r;
    }
#ifdef __ANDROID__
    const std::string request_path = body.empty() ? std::string{} : Utf8(request), answer_path = Utf8(answer);
    r.status = std::max(0, albw_android_http(method, url.c_str(), h.c_str(), request_path.c_str(), answer_path.c_str()));
#else
    const std::string curl = SystemTool("curl");
    if (curl.empty() || !WriteText(headers, h)) {
        ReportLog("no curl, or the request's headers could not be written");
        fs::remove(headers, e);
        fs::remove(request, e);
        return r;
    }
    std::vector<std::string> argv{curl, "-sS", "--max-time", "300", "--connect-timeout", "20", "-X", method,
                                  "-H", "@" + Utf8(headers), "-D", Utf8(answer_head), "-o", Utf8(answer)};
    if (!body.empty()) {
        argv.push_back("--data-binary");
        argv.push_back("@" + Utf8(request));
    }
    argv.push_back(url);
    Child c;
    if (Spawn(argv, {}, false, S.user / "albw" / "report.log", true, c)) {
        {
            std::scoped_lock lock{S.lock};
            S.report_tool = c;
            if (S.report_cancel) Kill(S.report_tool);   // (stopped while it started: the game or the launcher closing)
        }
        while (Poll(c, false) == -1) std::this_thread::sleep_for(std::chrono::milliseconds(100));
        {
            std::scoped_lock lock{S.lock};
            S.report_tool = Child{};
        }
        Close(c);
        // the status: the last status line (a 100 Continue's or a redirect's come before it)
        const std::string head = ReadText(answer_head);
        for (std::size_t at = 0; (at = head.find("HTTP/", at)) != std::string::npos; at += 5)
            if (at == 0 || head[at - 1] == '\n') {
                const std::size_t space = head.find(' ', at);
                if (space != std::string::npos) r.status = std::atoi(head.c_str() + space + 1);
            }
    } else {
        ReportLog("curl could not start");
    }
    fs::remove(headers, e);   // (the token)
#endif
    fs::remove(request, e);
    r.body = ReadText(answer);
    fs::remove(answer, e);
    fs::remove(answer_head, e);
    ReportLog(std::string(method) + " " + url + ": " + (r.status ? std::to_string(r.status) : std::string("no answer")));
    return r;
}

// What a failed request's answer says, for the player: " (404: Not Found)", or that there was no answer
std::string Why(const HttpReply& r) {
    if (!r.status) return ": GitHub did not answer (check the internet connection)";
    JsonReader reader{r.body};
    const Json j = reader.Value();
    const std::string message = reader.ok ? j.Str("message") : std::string{};
    return " (" + std::to_string(r.status) + (message.empty() ? "" : ": " + message) + ")";
}

// GitHub's device sign-in: a code for the player to enter on GitHub's page, then the token once they allowed the app.
// false when it did not happen (the state then says why, or the player stopped it).
bool SignIn() {
    const HttpReply start = Http("POST", "https://github.com/login/device/code",
                                 "client_id=" ALBW_REPORT_CLIENT_ID "&scope=public_repo%20gist", true, false);
    JsonReader reader{start.body};
    const Json j = reader.Value();
    const std::string device = reader.ok ? j.Str("device_code") : std::string{};
    if (start.status != 200 || device.empty()) {
        ReportStatus(Snapshot::Report::Failed, "GitHub's sign-in could not start" + Why(start) + ". Nothing was sent.");
        return false;
    }
    int interval = std::max(5, static_cast<int>(j.Num("interval")));
    const int expires = j.Num("expires_in") > 0 ? static_cast<int>(j.Num("expires_in")) : 900;
    std::string page = j.Str("verification_uri");
    if (page.rfind("https://", 0) != 0) page = "https://github.com/login/device";
    {
        std::scoped_lock lock{S.lock};
        S.report = Snapshot::Report::SigningIn;
        S.report_code = j.Str("user_code");
        S.report_code_page = page;
        S.report_note.clear();
        S.dirty = true;
    }
    ReportLog("sign-in: waiting for the code to be entered on " + page);
    OpenPage(page);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(expires);
    while (std::chrono::steady_clock::now() < deadline) {
        for (int waited = 0; waited < interval * 10; waited++) {
            if (ReportCanceled()) return false;
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
        const HttpReply r = Http("POST", "https://github.com/login/oauth/access_token",
                                 "client_id=" ALBW_REPORT_CLIENT_ID "&device_code=" + device +
                                     "&grant_type=urn%3Aietf%3Aparams%3Aoauth%3Agrant-type%3Adevice_code",
                                 true, false);
        if (ReportCanceled()) return false;
        JsonReader answer{r.body};
        const Json a = answer.Value();
        if (!r.status || !answer.ok) continue;   // no answer: asked again
        if (const std::string token = a.Str("access_token"); !token.empty()) {
            std::scoped_lock lock{S.lock};
            S.report_token = token;
            S.report_code.clear();
            S.dirty = true;
            ReportLog("sign-in: done");
            return true;
        }
        const std::string error = a.Str("error");
        if (error == "authorization_pending") continue;
        if (error == "slow_down") {
            interval = a.Num("interval") > 0 ? static_cast<int>(a.Num("interval")) : interval + 5;
            continue;
        }
        ReportLog("sign-in: " + error);
        ReportStatus(Snapshot::Report::Failed,
                     error == "access_denied"   ? "The sign-in was declined on GitHub. Nothing was sent."
                     : error == "expired_token" ? "The code expired before the sign-in. Send again for a new code."
                                                : "GitHub's sign-in failed (" + error + "). Nothing was sent.");
        return false;
    }
    ReportStatus(Snapshot::Report::Failed, "The code expired before the sign-in. Send again for a new code.");
    return false;
}

// The lines of a log, without each one's "[clock +seconds] "
std::vector<std::string> LogLines(const std::string& text) {
    std::vector<std::string> lines;
    for (std::size_t at = 0; at < text.size();) {
        std::size_t end = text.find('\n', at);
        if (end == std::string::npos) end = text.size();
        std::string line = text.substr(at, end - at);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (!line.empty() && line[0] == '[') {
            const std::size_t close = line.find("] ");
            if (close != std::string::npos && close < 32) line.erase(0, close + 2);
        }
        lines.push_back(std::move(line));
        at = end + 1;
    }
    return lines;
}

// A session's log is named by when it started, "alinkbetweenscreens_2026-11-22_13-08-20.log" (log.c LOG_NAME), and one of its
// first lines names the version: what comes after these is read by their own lengths
constexpr std::string_view LogPrefix = "alinkbetweenscreens_", VersionLine = "native: A Link Between Screens ";
// A log's name, its date ("2026-11-22") and its time ("13-08-20"); false for a name without them
bool LogStarted(const std::string& name, std::string& date, std::string& time) {
    if (name.rfind(LogPrefix, 0) != 0 || name.size() < LogPrefix.size() + 19) return false;
    date = name.substr(LogPrefix.size(), 10);
    time = name.substr(LogPrefix.size() + 11, 8);
    return true;
}

// What a log says of its session: the version, how long it ran (its "exit:" line), the area last loaded
struct LogSummary {
    std::string version, played, area;
    bool ended = false;   // its "exit:" line is there
};
LogSummary Summarize(const std::vector<std::string>& lines) {
    LogSummary s;
    for (const auto& line : lines) {
        if (s.version.empty() && line.rfind(VersionLine, 0) == 0) {
            const std::size_t at = VersionLine.size(), end = line.find(',', at);
            s.version = line.substr(at, end == std::string::npos ? std::string::npos : end - at);
        } else if (line.rfind("exit: ", 0) == 0) {
            s.ended = true;
            if (const std::size_t after = line.rfind(" after "); after != std::string::npos) s.played = Trim(line.substr(after + 7));
        } else if (line.rfind("[state] area: ", 0) == 0) {   // "[state] area: FieldLight16 (Hyrule)" (screen.cpp)
            const std::size_t open = line.find('('), close = line.rfind(')');
            if (open != std::string::npos && close != std::string::npos && close > open) s.area = line.substr(open + 1, close - open - 1);
        }
    }
    return s;
}

// The play sessions' logs, newest first: when each started, how long it ran or that it ended without its last line,
// where it was last
std::vector<Snapshot::SessionLog> ScanLogs() {
    std::vector<std::string> names;
    std::error_code e;
    for (const auto& entry : fs::directory_iterator(LogsFolder(), e)) {
        const std::string name = Utf8(entry.path().filename());
        if (name.rfind(LogPrefix, 0) == 0 && name.size() > 4 && name.compare(name.size() - 4, 4, ".log") == 0 &&
            entry.is_regular_file(e))
            names.push_back(name);
    }
    std::sort(names.rbegin(), names.rend());   // (named by the date and time each started)
    const auto day = [](std::time_t t) {
        char b[16];
        std::strftime(b, sizeof b, "%Y-%m-%d", std::localtime(&t));
        return std::string(b);
    };
    const std::time_t now = std::time(nullptr);
    const std::string today = day(now), yesterday = day(now - 24 * 3600);
    const std::string current = CurrentLogName();   // (the game's menu: its own session, still being written)
    std::vector<Snapshot::SessionLog> logs;
    for (const auto& name : names) {
        Snapshot::SessionLog l;
        l.name = name;
        l.current = name == current;
        std::string date, time;
        if (LogStarted(name, date, time)) {
            std::replace(time.begin(), time.end(), '-', ':');
            l.when = (date == today ? std::string("Today") : date == yesterday ? std::string("Yesterday") : date) + ", " + time;
        } else {
            l.when = name;
        }
        const LogSummary s = Summarize(LogLines(ReadText(LogsFolder() / FromUtf8(name))));
        if (l.current) {   // playing now: how long so far, from when it started (its name), and where
            if (!time.empty()) l.when = "This session, started " + time;
            l.detail = "playing now";
            std::tm start{};
            if (!time.empty() && std::sscanf(name.c_str() + LogPrefix.size(), "%4d-%2d-%2d_%2d-%2d-%2d", &start.tm_year, &start.tm_mon,
                                                 &start.tm_mday, &start.tm_hour, &start.tm_min, &start.tm_sec) == 6) {
                start.tm_year -= 1900;
                start.tm_mon -= 1;
                start.tm_isdst = -1;
                if (const std::time_t began = std::mktime(&start); began != -1 && now >= began) {
                    const long long t = static_cast<long long>(now - began);
                    char b[32];
                    std::snprintf(b, sizeof b, "%lld:%02lld:%02lld", t / 3600, t / 60 % 60, t % 60);
                    l.detail += std::string(", ") + b + " so far";
                }
            }
            if (!s.area.empty()) l.detail += ", in " + s.area;
            logs.insert(logs.begin(), std::move(l));   // (first, whatever the clock says of the names)
            continue;
        }
        l.ended_badly = !s.ended;
        l.detail = s.ended ? (s.played.empty() ? std::string("closed normally") : "played " + s.played)
                           : std::string("ended without its last line: a crash, a freeze, or the game was ended");
        if (!s.area.empty()) l.detail += ", last in " + s.area;
        logs.push_back(std::move(l));
    }
    return logs;
}

// The log for its gist: whole up to 8 MB (a session's log stops growing at 10 MB, log.c), else its start and its end
std::string LogForUpload(const std::string& text) {
    constexpr std::size_t Most = 8u << 20, Head = 1u << 20, Tail = 6u << 20;
    if (text.size() <= Most) return text;
    std::size_t cut = text.find('\n', Head);
    cut = cut == std::string::npos ? Head : cut + 1;
    std::size_t from = text.rfind('\n', text.size() - Tail);
    from = from == std::string::npos ? text.size() - Tail : from + 1;
    return text.substr(0, cut) + "\n[... " + Megabytes(from - cut) +
           " of the log left out here by the launcher: too large for one upload ...]\n\n" + text.substr(from);
}

// The log's own lines on the build, the game, the PC, the graphics, the display, the controllers and the end
std::string LogHighlights(const std::vector<std::string>& lines) {
    static constexpr const char* Wanted[] = {"native: A Link Between Screens ", "start: started by", "game: ", "pc: ", "native: running at",
                                             "video: Vulkan device ", "video: presenting with", "video: OpenGL", "video: display:",
                                             "video: HDR output", "pwr: controller opened:", "pwr: audio output opened", "exit: "};
    int count[std::size(Wanted)] = {};
    std::string out;
    for (const auto& line : lines)
        for (std::size_t i = 0; i < std::size(Wanted); i++)
            if (line.rfind(Wanted[i], 0) == 0 && count[i] < 4 && out.size() < 12000) {
                count[i]++;
                out += line.substr(0, 600) + "\n";
                break;
            }
    return out;
}

// The report's fields, from the tab ('\x1f' between them): the log's file name, the title, what happened, where and
// how, the setup, the screenshots' links
struct ReportFields {
    std::string log, title, what, where, setup, media;
};

// The issue's text: the bug report form's headings (as GitHub writes a form's issue), the log linked at its gist
std::string IssueBody(const ReportFields& f, const std::vector<std::string>& lines, const std::string& gist) {
    const LogSummary summary = Summarize(lines);
    const bool live = f.log == CurrentLogName();   // sent from the game's menu, about the session still running
    const auto or_none = [](const std::string& s) { return s.empty() ? std::string("_No response_") : s; };
    std::string date, time;
    std::string started = LogStarted(f.log, date, time) ? date + " " + time : f.log;
    if (started.size() == 19) { started[13] = ':'; started[16] = ':'; }
    std::string body = "### A Link Between Screens version\n\n" + (summary.version.empty() ? std::string(ALBW_NATIVE_VERSION) : summary.version) +
                       "\n\n### What happened?\n\n" + f.what +
                       "\n\n### Where, and how to make it happen\n\n" + f.where +
                       "\n\n### Session log (required)\n\n[" + f.log + "](" + gist + "): the session that started " + started +
                       (live ? std::string(", still running when this was sent from its menu (the log up to then)")
                        : summary.ended ? (summary.played.empty() ? std::string(", closed normally") : ", played " + summary.played)
                                        : std::string(", ended without its last line (a crash, a freeze, or the game was ended)")) +
                       (summary.area.empty() ? std::string{} : (live ? ", in " : ", last in ") + summary.area) + ".\n";
    if (const std::string h = LogHighlights(lines); !h.empty())
        body += "\n<details><summary>From the log: the build, the game, the PC, the display, the controllers</summary>\n\n"
                "```text\n" + h + "```\n\n</details>\n";
    body += "\n### Your setup\n\n" + or_none(f.setup) +
            "\n\n### Screenshots or video\n\n" + or_none(f.media) +
            "\n\n### Before you send it\n\n"
            "- [x] I'm playing my own decrypted dump of The Legend of Zelda: A Link Between Worlds (USA, Europe or Japan)\n"
            "- [x] The log I attached is from the play session where the problem happened, not from a later start of "
            "the game (I checked its date and time)\n\n"
            "<sub>Sent from A Link Between Screens' REPORT tab, in " + std::string(S.in_game ? "the game's menu" : "the launcher") +
            " (A Link Between Screens " ALBW_NATIVE_VERSION ").</sub>\n";
    return body;
}

void SendReport(const std::string& text) {
    std::vector<std::string> parts(1);
    for (char c : text) {
        if (c == '\x1f') parts.emplace_back();
        else parts.back() += c;
    }
    parts.resize(6);
    const auto trim = [](std::string s) {   // (spaces and line ends only: Trim also takes off a pasted path's quotes)
        const std::size_t first = s.find_first_not_of(" \t\r\n");
        if (first == std::string::npos) return std::string{};
        return s.substr(first, s.find_last_not_of(" \t\r\n") - first + 1);
    };
    ReportFields f{parts[0], trim(parts[1]), trim(parts[2]), trim(parts[3]), trim(parts[4]), trim(parts[5])};
    std::error_code e;
    const bool log_ok = f.log.rfind("alinkbetweenscreens_", 0) == 0 && f.log.find_first_of("/\\") == std::string::npos &&
                        fs::is_regular_file(LogsFolder() / FromUtf8(f.log), e);
    if (!log_ok || f.title.empty() || f.what.empty() || f.where.empty()) {
        ReportStatus(Snapshot::Report::Failed, !log_ok ? "Choose the log of the session where the problem happened."
                                                       : "Fill in the title and the two boxes first.");
        return;
    }
    {
        std::scoped_lock lock{S.lock};
        if (S.report == Snapshot::Report::SigningIn || S.report == Snapshot::Report::Sending) return;
        S.report = Snapshot::Report::Sending;
        S.report_note = "Starting";
        S.report_cancel = false;
        S.dirty = true;
    }
    if (S.report_worker.joinable()) S.report_worker.join();
    const bool live = f.log == CurrentLogName();   // this session's log grows: each report uploads it as it is then
    S.report_worker = std::thread([f, live] {
        bool signed_in;
        {
            std::scoped_lock lock{S.lock};
            signed_in = !S.report_token.empty();
        }
        if (!signed_in && !SignIn()) return;
        const std::string log_text = ReadText(LogsFolder() / FromUtf8(f.log));
        const std::vector<std::string> lines = LogLines(log_text);
        // the log first, as a secret gist: the issue links it (a retry this session uses the one already up)
        std::string gist;
        if (!live) {
            std::scoped_lock lock{S.lock};
            if (const auto it = S.report_gists.find(f.log); it != S.report_gists.end()) gist = it->second;
        }
        if (gist.empty()) {
            ReportStatus(Snapshot::Report::Sending, "Uploading the log (" + Megabytes(log_text.size()) + ")");
            const HttpReply r = Http("POST", "https://api.github.com/gists",
                                     "{\"description\":" + JsonText("A Link Between Screens: the session log of a bug report (" + f.log + ")") +
                                         ",\"public\":false,\"files\":{" + JsonText(f.log) +
                                         ":{\"content\":" + JsonText(LogForUpload(log_text)) + "}}}",
                                     false, true);
            JsonReader reader{r.body};
            const Json j = reader.Value();
            gist = reader.ok ? j.Str("html_url") : std::string{};
            if (r.status == 401) {
                std::scoped_lock lock{S.lock};
                S.report_token.clear();
            }
            if (ReportCanceled()) {
                ReportStatus(Snapshot::Report::Idle, "Not sent.");
                return;
            }
            if (r.status != 201 || gist.rfind("https://", 0) != 0) {
                ReportStatus(Snapshot::Report::Failed,
                             r.status == 401 ? "GitHub no longer takes the sign-in. Send again to sign in once more."
                                             : "The log could not be uploaded" + Why(r) + ". Nothing was sent.");
                return;
            }
            std::scoped_lock lock{S.lock};
            if (!live) S.report_gists[f.log] = gist;
        }
        // the issue, under the form's headings
        ReportStatus(Snapshot::Report::Sending, "Opening the issue");
        const HttpReply r = Http("POST", std::string("https://api.github.com/repos/") + ReportRepo + "/issues",
                                 "{\"title\":" + JsonText(f.title) + ",\"body\":" + JsonText(IssueBody(f, lines, gist)) +
                                     ",\"labels\":[\"bug\"]}",
                                 false, true);
        JsonReader reader{r.body};
        const Json j = reader.Value();
        const std::string page = reader.ok ? j.Str("html_url") : std::string{};
        const int number = reader.ok ? static_cast<int>(j.Num("number")) : 0;
        if (r.status != 201 || page.rfind("https://", 0) != 0) {
            if (r.status == 401) {
                std::scoped_lock lock{S.lock};
                S.report_token.clear();
            }
            ReportStatus(Snapshot::Report::Failed,
                         "GitHub did not take the issue" + Why(r) + ". The log is up (" + gist +
                             "): try again, or use the bug report form on GitHub and link it there.");
            return;
        }
        ReportLog("sent as issue #" + std::to_string(number));
        std::scoped_lock lock{S.lock};
        S.report = Snapshot::Report::Sent;
        S.report_issue = page;
        S.report_note = "Sent as issue #" + std::to_string(number) + ". Thank you! Replies come to your GitHub notifications.";
        S.dirty = true;
    });
}

void CancelReport() {
    std::scoped_lock lock{S.lock};
    if (S.report != Snapshot::Report::SigningIn) return;
    S.report_cancel = true;
    Kill(S.report_tool);
    S.report = Snapshot::Report::Idle;
    S.report_code.clear();
    S.report_note = "Not sent.";
    S.dirty = true;
}

// ---- the direct start: the game without the launcher ----
// Once the native code is built (CheckCode finds it ready), the launcher writes a program beside itself that starts the
// game directly: albs-direct.exe on Windows (runtime/win/direct.c, inside this program as resource 200),
// alinkbetweenscreens-direct.sh beside the AppImage on Linux, or alinkbetweenscreens-direct.app beside alinkbetweenscreens.app on macOS (an app
// whose program is a shell script; DirectPath is that script). Each runs this program with --direct (albw_launcher_direct): Play
// without the launcher's window, Restart included (PlayWithoutLauncher, as Skip the launcher plays it); while the game
// cannot start (no game file, the native code missing or built by another version) or a newer release waits, the
// launcher opens instead. A shortcut, Steam or a frontend can start it. Written
// again when this version's differs (after an update; the old one, perhaps running, renamed aside as an update's old
// files are), and left out when the program's folder cannot be written to.
#ifdef __APPLE__
constexpr const char* DirectApp = "alinkbetweenscreens-direct.app";
#endif
fs::path DirectPath() {
#ifdef _WIN32
    return ExePath().parent_path() / "albs-direct.exe";
#elif defined(__APPLE__)
    const fs::path bundle = AppBundle();
    return bundle.empty() ? fs::path{} : bundle.parent_path() / DirectApp / "Contents" / "MacOS" / "alinkbetweenscreens-direct";
#else
    const char* image = std::getenv("APPIMAGE");
    return (image && *image ? FromUtf8(image) : ExePath()).parent_path() / "alinkbetweenscreens-direct.sh";
#endif
}

std::string DirectContent() {
#ifdef _WIN32
    HRSRC found = FindResourceW(nullptr, MAKEINTRESOURCEW(200), MAKEINTRESOURCEW(10));   // RT_RCDATA
    HGLOBAL loaded = found ? LoadResource(nullptr, found) : nullptr;
    const void* bytes = loaded ? LockResource(loaded) : nullptr;
    return bytes ? std::string(static_cast<const char*>(bytes), SizeofResource(nullptr, found)) : std::string{};
#elif defined(__APPLE__)
    // alinkbetweenscreens.app by its name, from the direct app's own folder (both can move together)
    const fs::path bundle = AppBundle();
    if (bundle.empty()) return {};
    std::string quoted = "'";
    for (char c : Utf8(bundle.filename())) quoted += c == '\'' ? std::string("'\\''") : std::string(1, c);
    quoted += "'";
    return "#!/bin/sh\n"
           "# A Link Between Screens without its launcher (the launcher wrote this once the native code was built)\n"
           "exec \"$(cd \"$(dirname \"$0\")/../../..\" && pwd)\"/" + quoted + "/Contents/MacOS/alinkbetweenscreens --direct\n";
#else
    // the AppImage (or the program) by its name, from the script's own folder: the folder can move
    const char* image = std::getenv("APPIMAGE");
    std::string quoted = "'";
    for (char c : Utf8((image && *image ? FromUtf8(image) : ExePath()).filename())) quoted += c == '\'' ? std::string("'\\''") : std::string(1, c);
    quoted += "'";
    return "#!/bin/sh\n"
           "# A Link Between Screens without its launcher (the launcher wrote this once the native code was built)\n"
           "exec \"$(dirname \"$(readlink -f \"$0\")\")\"/" + quoted + " --direct\n";
#endif
}

void WriteDirect() {
    static std::mutex writing;   // the build's worker and the window's thread
    std::scoped_lock one{writing};
    const std::string content = DirectContent();
    if (content.empty()) return;
    const fs::path path = DirectPath();
    std::error_code e;
#ifdef __APPLE__
    {   // the direct app's Info.plist, beside its script
        const fs::path plist = path.parent_path().parent_path() / "Info.plist";
        const std::string info =
            "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
            "<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" \"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n"
            "<plist version=\"1.0\">\n<dict>\n"
            " <key>CFBundleExecutable</key><string>alinkbetweenscreens-direct</string>\n"
            " <key>CFBundleIdentifier</key><string>io.github.gminustwo.albw.direct</string>\n"
            " <key>CFBundleName</key><string>alinkbetweenscreens-direct</string>\n"
            " <key>CFBundlePackageType</key><string>APPL</string>\n"
            " <key>CFBundleShortVersionString</key><string>" ALBW_NATIVE_VERSION "</string>\n"
            " <key>CFBundleIconFile</key><string>alinkbetweenscreens</string>\n"
            "</dict>\n</plist>\n";
        if (ReadText(plist) != info && !WriteText(plist, info)) {
            Say("launcher: could not write %s\n", Utf8(plist).c_str());
            return;
        }
        const fs::path icon = AppBundle() / "Contents" / "Resources" / "alinkbetweenscreens.icns",
                       direct_icon = path.parent_path().parent_path() / "Resources" / "alinkbetweenscreens.icns";
        if (fs::is_regular_file(icon, e) && !fs::exists(direct_icon, e)) {
            fs::create_directories(direct_icon.parent_path(), e);
            fs::copy_file(icon, direct_icon, e);
        }
    }
#endif
    if (ReadText(path) != content) {   // missing, or another version's
        fs::path temp = path;
        temp += ".new";
        if (!WriteText(temp, content)) {
            fs::remove(temp, e);
            Say("launcher: could not write %s\n", Utf8(path).c_str());
            return;
        }
        fs::path old;
#ifdef _WIN32
        if (fs::exists(path, e)) {   // it may be running: renamed aside (CleanUpdate deletes it)
            old = OldName(path);
            fs::rename(path, old, e);
            if (e) old.clear();
        }
#else
        chmod(temp.c_str(), 0755);
#endif
        fs::rename(temp, path, e);
        if (e) {
            std::error_code ignored;
            fs::remove(temp, ignored);
            if (!old.empty()) fs::rename(old, path, ignored);
            Say("launcher: could not write %s (%s)\n", Utf8(path).c_str(), e.message().c_str());
            return;
        }
        Say("launcher: wrote %s\n", Utf8(path).c_str());
    }
    std::scoped_lock lock{S.lock};
#ifdef __APPLE__
    S.direct = DirectApp;
#else
    S.direct = Utf8(path.filename());
#endif
    S.dirty = true;
}

// ---- Save sync (save_sync.cpp): the menus' Save sync row, and the hand-over to the game around Play ----
// The launcher asks the server when it opens (Launcher) and again when the game ends back in it (resume); the game's
// process, started right after its look (pause), skips its own, sends what the game saves and shows the same row in
// its menu.
RecompSavesStatus sync_seen{};   // the status the menu last got (Publish, PublishGame)

// Whether the status changed since the menu last got it (looked at each frame)
bool SyncChanged() {
    RecompSavesStatus now;
    recomp_saves_status(&now);   // (zeroed past each text: compared whole)
    if (!std::memcmp(&now, &sync_seen, sizeof now)) return false;
    sync_seen = now;
    return true;
}

void SyncTo(Snapshot& s) {
    const RecompSavesStatus& st = sync_seen;
    s.sync = static_cast<Snapshot::Sync>(st.phase);
    s.sync_booted = st.booted != 0;
    s.sync_text = st.text;
    s.sync_local_when = st.local_when;
    s.sync_server = std::string("from ") + (st.server_device[0] ? st.server_device : "another device") +
                    (st.server_when[0] ? std::string(" at ") + st.server_when : std::string()) +
                    (st.server_note[0] ? std::string(", ") + st.server_note : std::string());
}

// The game started again by its menu's Restart asks the server itself (its last run sent its save as it quit)
void SyncRestart() {
#ifdef _WIN32
    _putenv_s("RECOMP_SAVES_CHECKED", "");   // (pause()'s word to the game's process: recomp_saves_sync.h)
#else
    unsetenv("RECOMP_SAVES_CHECKED");
#endif
}

// ---- Play: this program again, with the display settings ----
// How the game was started, for its log (log.c) and its menu's Quit to the launcher: "launcher" (the launcher's Play),
// "direct" (alinkbetweenscreens-direct), "skip" (Skip the launcher) or "recomplauncher" (its Play: --direct --game=<dump>)
static const char* started_by = "launcher";
// Options for the game after the launcher's own (RecompLauncher's start: the player's launch options there)
static std::vector<std::string> game_options;
bool StartGame() {
    AlbwIni::File file(Utf8(S.settings));
    const bool fullscreen = file.Bool("native", "fullscreen", false), vsync = file.Bool("native", "vsync", true);
    const int resolution = static_cast<int>(file.Number("native", "resolution", 4));
    const int volume = static_cast<int>(file.Number("native", "volume", 100));
    const int aniso = ALBW::AnisoChoice(static_cast<int>(file.Number("native", "aniso", 1)));   // video.c takes only these
    const bool fsr = file.String("native", "filter", "fsr") != "linear";
    const bool power_saving = file.Bool("native", "power_saving", ALBW::PowerSavingDefault());
    std::vector<std::string> args{Utf8(ExePath()), "--play", "--layout=single", "--scale=3",
                                  "--resolution=" + std::to_string(std::clamp(resolution, 0, 10)),   // 0: match the window
                                  fsr ? "--filter=fsr" : "--filter=linear",
                                  "--volume=" + std::to_string(std::clamp(volume, 0, 100)),
                                  "--aniso=" + std::to_string(aniso),
                                  power_saving ? "--power-saving=on" : "--power-saving=off"};
    if (fullscreen) args.push_back("--fullscreen=borderless");
    if (!vsync) args.push_back("--vsync=off");
    {   // the graphics API: auto (Vulkan with 1.3, else OpenGL), vulkan or opengl (video.c)
        const std::string renderer = file.String("native", "renderer", "auto");
        if (renderer == "vulkan" || renderer == "opengl") args.push_back("--renderer=" + renderer);
    }
    // the bottom screen on a second display, a dual-screen handheld's lower screen (Android: video.c's bottom output;
    // Linux: the panel the compositor leases, second_display_lease.c)
    if (file.Bool("native", "bottom_display", false)) args.push_back("--bottom-display=on");
    if (file.Bool("native", "bottom_swap", false)) args.push_back("--bottom-swap=on");   // (Android: the screens swapped)
    args.insert(args.end(), game_options.begin(), game_options.end());
#ifdef __ANDROID__
    {   // a GPU driver the player installed (the GPU driver section)
        std::scoped_lock lock{S.lock};
        if (S.gpu_driver_option && !S.gpu_driver.empty()) args.push_back("--gpu-driver=" + S.gpu_driver);
    }
    {   // the app again, as the game (main.c starts its session's log there, user/logs); this process ends
        Say("launcher: starting the game\n");
        std::vector<const char*> argv;
        for (std::size_t i = 1; i < args.size(); ++i) argv.push_back(args[i].c_str());
        albw_android_relaunch(static_cast<int>(argv.size()), argv.data());
    }
#endif
#ifdef __SWITCH__
    {   // the game in this same program once the launcher has closed (main.c): the Switch starts no second one
        std::fprintf(stderr, "launcher: starting the game\n");
        setenv("ALBW_STARTED_BY", started_by, 1);
        std::vector<const char*> argv;
        for (const std::string& a : args) argv.push_back(a.c_str());
        albw_nx_play(static_cast<int>(argv.size()), argv.data());
        video_keep_open();   // its window is the game's next
        std::scoped_lock lock{S.lock};
        S.quit = true;
        return true;
    }
#endif
    // The game writes its own log, one file for each session (user/logs, runtime/log.c; until 2026-11-19 this handle's
    // user/alinkbetweenscreens.log, which each start wrote over), and says in it how it was started
#ifdef _WIN32
    _putenv_s("ALBW_STARTED_BY", started_by);
#else
    setenv("ALBW_STARTED_BY", started_by, 1);
#endif
    // a randomizer seed on: the game with that seed's own saves and quick save, and no save sync (the server has the normal
    // game's). Set for the game's process only: the launcher's own saves (the import, the sync) stay the normal game's
    if (*RandomizerZip && !AdoptArchipelago(true).empty()) return false;   // (never with the normal game's saves)
    const std::string seed = std::getenv("PWR_SAVE_DIR") ? std::string() : ActiveSeed();
    const auto set = [](const char* name, const std::string& value) {
#ifdef _WIN32
        _putenv_s(name, value.c_str());
#else
        if (value.empty()) unsetenv(name); else setenv(name, value.c_str(), 1);
#endif
    };
    const bool sync_was_off = std::getenv("RECOMP_SAVES_OFF") != nullptr;
    if (!seed.empty()) {
        const std::string own = "user/albw/randomizer/saves/" + seed;   // (as the normal game's user/native-save: from S.root)
        std::error_code e;
        fs::create_directories(S.root / FromUtf8(own + "/states"), e);
        set("PWR_SAVE_DIR", own);
        set("ALBW_STATE_DIR", own + "/states");
        set("ALBW_SEED", seed);   // (its co-op save is in that folder: coop_share.cpp)
        if (!sync_was_off) set("RECOMP_SAVES_OFF", "1");
        Say("launcher: randomizer: %s, with its own saves\n", seed.c_str());
    }
    Child c;
    const bool started = Spawn(args, S.root, false, {}, false, c);
    if (!seed.empty()) {
        set("PWR_SAVE_DIR", "");
        set("ALBW_STATE_DIR", "");
        set("ALBW_SEED", "");
        if (!sync_was_off) set("RECOMP_SAVES_OFF", "");
    }
    if (!started) {
        Say("launcher: the game could not start (%s)\n", Utf8(ExePath()).c_str());
        return false;
    }
    Say("launcher: started the game\n");
    albw_discord_hold(1);   // the game shows its own Discord presence
    std::scoped_lock lock{S.lock};
    S.game_process = c;
    S.playing = true;
    return true;
}

void Publish() {
    Snapshot s;
    const bool sync = SyncChanged();
    {
        std::scoped_lock lock{S.lock};
        if (!S.dirty && !sync) return;
        S.dirty = false;
        s.active = true;
        s.version = "A Link Between Screens " ALBW_NATIVE_VERSION;
        s.game = S.game;
        s.game_note = S.game_note;
        s.code = S.code;
        s.code_note = S.code_note;
        s.progress = S.progress;
        s.can_play = !S.game.empty() && S.game_note.empty() && S.code == Code::Ready && !S.building &&
                     S.update != Snapshot::Update::Working;
        s.folder = Utf8(S.user);
        s.update = S.update;
        s.update_version = S.update_version;
        s.update_note = S.update_note;
        s.update_progress = S.update_progress;
        s.update_installable = S.update_installable;
        s.updates_by_recomplauncher = UnderRecompLauncher();
        s.direct = S.direct;
#ifdef __ANDROID__
        s.can_build = false;   // built on a PC (its Build for Android)
        s.gpu_driver_option = S.gpu_driver_option;
        s.gpu_drivers = S.gpu_drivers;
        s.gpu_driver = S.gpu_driver;
        s.gpu_driver_note = S.gpu_driver_note;
        s.gpu_driver_bad = S.gpu_driver_bad;
        s.place_option = true;
        s.place_on_sd = OnSd();
        s.place_sd = !S.place_sd.empty();
        s.place = S.place;
        s.place_note = S.place_note;
        s.place_bad = S.place_bad;
        s.place_progress = S.place_progress;
        if (S.place == Snapshot::Place::Moving) s.can_play = false;
        s.can_import_code = true;
        s.import_what = S.import_what;
        s.import_progress = S.import_progress;
        s.import_note = S.import_note;
        s.import_bad = S.import_bad;
        if (S.import_progress >= 0.f) s.can_play = false;
#elif defined(__SWITCH__)
        s.can_build = false;   // built on a PC (its Build for Android: the same code runs on the Switch)
#else
        s.android_build = true;
        s.android_note = S.android_note;
#endif
        s.saves = S.saves;
        s.saves_from = Utf8(fs::path(S.saves_from).make_preferred());
        s.saves_detail = S.saves_detail;
        s.saves_note = S.saves_note;
        s.coop_note = S.coop_note;
        s.saves_folder = Utf8(SaveFolder().make_preferred());
        s.report_logs = S.report_logs;
        s.report = S.report;
        s.report_code = S.report_code;
        s.report_code_page = S.report_code_page;
        s.report_note = S.report_note;
        s.report_issue = S.report_issue;
        s.report_signed_in = !S.report_token.empty();
        s.discord = ALBW_DISCORD_INVITE;
        s.report_tab = true;
    }
    static const bool reports = ReportOption();
    s.report_option = reports;
    static const bool browse = CanBrowse();
    s.can_browse = browse;
    static const bool albw_native = !AlbwNativeSaves().empty();
    s.albw_native_saves = albw_native;
    SyncTo(s);
    ALBW::GetOverlay().SetLauncher(s);
}

// The game's menu (albw_report_tick): the REPORT tab and the Discord button, none of the launcher's own rows; Quit to
// the launcher in a game started without it
bool game_reports = false;   // (albw_report_game_start's ReportOption)
bool game_has_launcher = false;   // (albw_report_game_start's: ALBW_STARTED_BY set, StartGame's: a launcher waits)
void PublishGame() {
    Snapshot s;
    const bool sync = SyncChanged();
    {
        std::scoped_lock lock{S.lock};
        if (!S.in_game || (!S.dirty && !sync)) return;
        S.dirty = false;
        s.report_tab = true;
        s.report_logs = S.report_logs;
        s.report = S.report;
        s.report_code = S.report_code;
        s.report_code_page = S.report_code_page;
        s.report_note = S.report_note;
        s.report_issue = S.report_issue;
        s.report_signed_in = !S.report_token.empty();
        s.discord = ALBW_DISCORD_INVITE;
    }
    s.report_option = game_reports;
    s.quit_to_launcher = game_has_launcher;
    SyncTo(s);
    ALBW::GetOverlay().SetLauncher(s);
}

} // namespace

// A line with the home folder hidden, for save_sync.cpp's [sync] lines (the launcher's own log has no writer to hide it)
std::string AlbwHideHome(const std::string& s) { return HideHome(s); }

// The game's process (main.c): its menu gets the REPORT tab and the Discord button, and Quit to the launcher when a
// launcher's process started it (its exit code ALBW_EXIT_LAUNCHER opens the launcher's window). The user folder is the one its mods are
// found in (beside albw/settings.ini); the logs are read when the tab first opens.
extern "C" void albw_report_game_start(const char* user_dir) {
    S.user = FromUtf8(user_dir && *user_dir ? user_dir : "user");
    game_reports = ReportOption();
#if !defined(__ANDROID__) && !defined(__SWITCH__)
    // Quit to the launcher wherever a launcher's process waits for the game (its window or not): since closing the game
    // ends the program (Launcher), it is the way back to the launcher's window
    if (std::getenv("ALBW_STARTED_BY")) game_has_launcher = true;
#endif
    std::scoped_lock lock{S.lock};
    S.in_game = true;
    S.dirty = true;
}

// Each frame (overlay_host.cpp albw_overlay_frame): what the report's worker changed, to the menu
extern "C" void albw_report_tick(void) {
    PublishGame();
}

// The game closing (main.c): a report under way stopped, its request (curl) ended. Windows returns from main, and a
// worker left running would end the program there (a joinable std::thread); the others leave with _exit.
extern "C" void albw_report_stop(void) {
    StopRandomizer();
    {
        std::scoped_lock lock{S.lock};
        if (!S.in_game) return;
        S.report_cancel = true;
        Kill(S.report_tool);
    }
#ifdef _WIN32
    if (S.report_worker.joinable()) S.report_worker.join();
#endif
}

// ---- the randomizer, for the menu (randomizer_host.h) ----
unsigned albw_randomizer_changes(void) { return RJ().changes.load(); }
bool albw_randomizer_snapshot(ALBW::Randomizer::Snapshot& out) {
    static std::string last;
    bool in_game;
    { std::scoped_lock lock{S.lock}; in_game = S.in_game; }
    out.option = !*RandomizerZip ? 0 : in_game ? 2 : g_release != ALBW_USA ? 3 : 1;
    if (!in_game) out.values = RandomizerValues();
    out.archipelago = !in_game || !Archipelago::On() ? 0 : Archipelago::Connected() ? 2 : 1;
    for (const auto& mod : NativeMods::GameMods()) {
        const std::string title = NativeMods::SeedTitle(mod);
        if (title.empty()) continue;
        out.seeds.push_back({mod.name, title});
        if (NativeMods::Plays(mod) && out.active.empty()) out.active = mod.name;
    }
    {
        std::scoped_lock lock{RJ().lock};
        out.state = RJ().state;
        out.added = RJ().added;
        out.note = RJ().note;
        out.progress = RJ().progress;
    }
    std::string now = out.active;
    for (const auto& s : out.seeds) now += "|" + s.folder;
    const bool changed = now != last;
    last = now;
    return changed;
}
void albw_randomizer_options(const std::string& values) {
    namespace Rz = ALBW::Randomizer;
    AlbwIni::File file(Utf8(S.settings));
    std::size_t at = 0;
    for (const Rz::Option& o : Rz::Options) {
        if (at == std::string::npos || at >= values.size()) break;
        file.SetNumber("randomizer", o.key, std::atoi(values.c_str() + at));
        at = values.find(',', at);
        if (at != std::string::npos) at++;
    }
    if (!file.Save()) Say("launcher: randomizer: its options could not be saved\n");
}
void albw_randomizer_make(const std::string& seed) { StartRandomizer(seed); }
void albw_randomizer_cancel(void) { CancelRandomizer(); }
void albw_randomizer_use(const std::string& folder) { UseSeed(folder); }
void albw_randomizer_page(void) { OpenPage(RandomizerPageUrl); }
void albw_archipelago_add(void) { AddArchipelago(); }
void albw_archipelago_page(void) { OpenPage(ArchipelagoPageUrl); }

/// 3DNewLand's 60 FPS patch as a game mod: never offered here (the menu's row stays hidden)
extern "C" int albw_fps60_option(void) { return 0; }
extern "C" int albw_fps60_installed(void) { return 0; }
extern "C" int albw_fps60_state(char* note, int size) {
    if (note && size > 0) *note = 0;
    return 0;
}
extern "C" void albw_fps60_install(void) {}

// The overlay's launcher actions (overlay_host.cpp)
extern "C" void albw_launcher_action(int kind, const char* text) {
    using Kind = ALBW::OverlayAction::Kind;
    Say("launcher: action %d\n", kind);
    switch (static_cast<Kind>(kind)) {
    case Kind::LauncherPlay: {
        bool ready;
        {
            std::scoped_lock lock{S.lock};
            ready = !S.game.empty() && S.game_note.empty() && S.code == Code::Ready && !S.building && !S.playing &&
                    S.update != Snapshot::Update::Working;
#ifdef __ANDROID__
            ready = ready && S.place != Snapshot::Place::Moving;
#endif
        }
        if (ready) {
            albw_settings_save();
            recomp_saves_pause();   // save sync: the game's process takes over (a transfer under way finishes first)
#ifdef __SWITCH__
            StartGame();
#else
            if (StartGame()) video_show(0);
            else recomp_saves_resume();
#endif
        }
        break;
    }
    case Kind::LauncherSyncKeep: recomp_saves_keep_local(); break;
    case Kind::LauncherSyncUseServer: recomp_saves_use_server(); break;
    case Kind::LauncherSyncRetry: recomp_saves_retry(); break;
    case Kind::LauncherBuild: StartBuild(false); break;
    case Kind::LauncherBuildAndroid: StartBuild(true); break;
    case Kind::LauncherCancel: CancelBuild(); break;
    case Kind::LauncherBrowse: {
#ifdef __ANDROID__
        StartImport(0);
        break;
#endif
        std::string current;
        {
            std::scoped_lock lock{S.lock};
            current = S.game;
        }
        const std::string chosen = Browse(current);
        if (!chosen.empty()) SetGame(chosen);
        break;
    }
    case Kind::LauncherGame: SetGame(text ? text : ""); break;
    case Kind::LauncherFolder: OpenFolder(S.user); break;
    case Kind::LauncherImportSaves: ChooseSaves(); break;
    case Kind::LauncherImportAlbwNative:
        if (const fs::path from = AlbwNativeSaves(); !from.empty()) ChooseSaves(from);
        break;
    case Kind::LauncherImportConfirm: ConfirmSaves(); break;
    case Kind::LauncherImportCancel: CancelSaves(); break;
    case Kind::LauncherSavesFolder: OpenFolder(SaveFolder()); break;
    case Kind::LauncherCoopCopy: CopyToCoop(); break;
    case Kind::LauncherUpdate: StartUpdate(); break;
#ifdef __ANDROID__
    case Kind::LauncherGpuDriver: {
        const std::string id = text ? text : "";
        if (id.empty() || GpuDriverId(id)) {
            SetGpuDriver(id);
            GpuDriverNote("", false);
        }
        break;
    }
    case Kind::LauncherGpuDriverInstall: albw_android_pick_gpu_driver(); break;
    case Kind::LauncherImportCode: StartImport(1); break;
    case Kind::LauncherGpuDriverRemove: RemoveGpuDriver(text ? text : ""); break;
    case Kind::LauncherPlaceMove: AskPlace(); break;
    case Kind::LauncherPlaceConfirm: MovePlace(); break;
    case Kind::LauncherPlaceCancel: CancelPlace(); break;
#endif
    case Kind::LauncherUpdatePage: {
        std::string page;
        {
            std::scoped_lock lock{S.lock};
            page = S.update_page;
        }
        OpenPage(page);
        break;
    }
    case Kind::LauncherDiscord: OpenPage(ALBW_DISCORD_INVITE); break;
    case Kind::LauncherReportLogs: {
        auto logs = ScanLogs();
        std::scoped_lock lock{S.lock};
        S.report_logs = std::move(logs);
        S.dirty = true;
        break;
    }
    case Kind::LauncherReportSend: SendReport(text ? text : ""); break;
    case Kind::LauncherReportCancel: CancelReport(); break;
    case Kind::LauncherReportCodePage:
    case Kind::LauncherReportOpenIssue: {
        std::string page;
        {
            std::scoped_lock lock{S.lock};
            page = static_cast<Kind>(kind) == Kind::LauncherReportCodePage ? S.report_code_page : S.report_issue;
        }
        OpenPage(page);
        break;
    }
    case Kind::LauncherReportCopyCode: {
        std::string code;
        {
            std::scoped_lock lock{S.lock};
            code = S.report_code;
        }
        if (!code.empty()) SDL_SetClipboardText(code.c_str());
        break;
    }
    case Kind::LauncherReportNew: {
        std::scoped_lock lock{S.lock};
        if (S.report == Snapshot::Report::SigningIn || S.report == Snapshot::Report::Sending) break;
        S.report = Snapshot::Report::Idle;
        S.report_note.clear();
        S.report_issue.clear();
        S.dirty = true;
        break;
    }
    case Kind::LauncherReportLogsFolder: {
        std::error_code e;
        fs::create_directories(LogsFolder(), e);
        OpenFolder(LogsFolder());
        break;
    }
    case Kind::LauncherReportWebForm: {   // the form in the browser, and the logs folder to drag the log from
        OpenPage(std::string("https://github.com/") + ReportRepo + "/issues/new?template=bug_report.yml");
#ifndef __ANDROID__
        std::error_code e;
        fs::create_directories(LogsFolder(), e);
        OpenFolder(LogsFolder());
#endif
        break;
    }
    case Kind::Quit: {
        std::scoped_lock lock{S.lock};
        S.quit = true;
        break;
    }
    default: break;
    }
}

#ifdef __ANDROID__
// AlbwActivity, on a thread of its own after the file picker: the GPU driver package unpacked into files/gpu_drivers/<id>
// (id empty: not installed, `note` says why, or nothing when the picker was closed). The launcher's thread applies it.
extern "C" JNIEXPORT void JNICALL Java_io_github_gminustwo_albw_AlbwActivity_gpuDriverInstalled(JNIEnv* env, jclass,
                                                                                                    jstring id, jstring note) {
    const auto text = [env](jstring s) {
        std::string out;
        if (const char* c = s ? env->GetStringUTFChars(s, nullptr) : nullptr) {
            out = c;
            env->ReleaseStringUTFChars(s, c);
        }
        return out;
    };
    const std::string i = text(id), n = text(note);
    std::scoped_lock lock{S.lock};
    S.installed = true;
    S.installed_id = i;
    S.installed_note = n;
}

// AlbwActivity's copy of a file chosen with the system's file picker (StartImport), on its thread: how far it got
extern "C" JNIEXPORT void JNICALL Java_io_github_gminustwo_albw_AlbwActivity_importProgress(JNIEnv*, jclass, jint what,
                                                                                            jlong done, jlong total) {
    char note[96];
    if (total > 0) std::snprintf(note, sizeof note, "Copying: %lld of %lld MB", static_cast<long long>(done >> 20),
                                 static_cast<long long>(total >> 20));
    else std::snprintf(note, sizeof note, "Copying: %lld MB", static_cast<long long>(done >> 20));
    std::scoped_lock lock{S.lock};
    S.import_what = what;
    S.import_progress = total > 0 ? std::clamp(static_cast<float>(static_cast<double>(done) / static_cast<double>(total)), 0.f, 1.f) : 0.f;
    S.import_note = note;
    S.import_bad = false;
    S.dirty = true;
}
// ...and its end: the path copied to, or "" and why ("": the picker closed without a choice)
extern "C" JNIEXPORT void JNICALL Java_io_github_gminustwo_albw_AlbwActivity_imported(JNIEnv* env, jclass, jint what,
                                                                                      jstring path, jstring note) {
    const auto text = [env](jstring t) {
        std::string out;
        if (const char* c = t ? env->GetStringUTFChars(t, nullptr) : nullptr) {
            out = c;
            env->ReleaseStringUTFChars(t, c);
        }
        return out;
    };
    const std::string p = text(path), n = text(note);
    std::scoped_lock lock{S.lock};
    S.imported = true;
    S.imported_what = what;
    S.imported_path = p;
    S.imported_note = n;
}
#endif

namespace {

// The user folder, the working folder (the game's paths are user/...) and the log: the launcher's and the direct start's
// (launcher.log). `own_log` false: --prepare, whose stderr RecompLauncher reads, as its stdout.
void Setup(bool own_log = true) {
    S.root = DataRoot();
    std::error_code e;
    fs::create_directories(S.root / "user" / "albw", e);
    fs::current_path(S.root, e);   // the game runs here too: its paths are user/...
    S.user = S.root / "user";
    S.settings = S.user / "albw" / "settings.ini";
#ifdef __SWITCH__
    {   // the first start: what the Switch can keep up with, in place of a PC's 4x and 60 FPS (the menu changes it)
        std::error_code e;
        if (!fs::exists(S.settings, e)) {
            fs::create_directories(S.settings.parent_path(), e);
            WriteText(S.settings, "[General]\nframe_rate=30\n[native]\nresolution=2\nfilter=linear\n");
        }
    }
    own_log = false;   // the session's log has the launcher's lines too: the game runs in this same program (main.c)
#endif
    if (!own_log) setvbuf(stderr, nullptr, _IONBF, 0);
    else {   // the launcher's own log (a program without a console has no stderr)
        const fs::path log = S.user / "launcher.log";
#ifdef __ANDROID__
        S.game_ended_opening = video_game_ended_opening() != 0;   // (the GPU driver section)
#endif
        video_keep_crashed_log(Utf8(log).c_str());   // (Android: a start that ended while opening the graphics, video.c)
#ifdef _WIN32
        _wfreopen(log.c_str(), L"w", stderr);
#else
        std::freopen(log.c_str(), "w", stderr);
#endif
        setvbuf(stderr, nullptr, _IONBF, 0);
    }
    Say("launcher: A Link Between Screens %s, user folder %s\n", ALBW_NATIVE_VERSION, HideHome(Utf8(S.user)).c_str());
#ifdef _WIN32
    _putenv("PYTHONUNBUFFERED=1"); _putenv("PYTHONUTF8=1"); _putenv("PYTHONDONTWRITEBYTECODE=1");
    _putenv("PYTHONHOME="); _putenv("PYTHONPATH=");
#else
    setenv("PYTHONUNBUFFERED", "1", 1); setenv("PYTHONUTF8", "1", 1); setenv("PYTHONDONTWRITEBYTECODE", "1", 1);
    unsetenv("PYTHONHOME"); unsetenv("PYTHONPATH");
#endif
}

#if defined(__ANDROID__) || defined(__SWITCH__)
// A game file copied into the user folder (or its game/ folder): the first that can be the game, else the first found
std::string FindGame() {
    std::string first;
    for (const fs::path& dir : {S.user, S.user / "game", S.root}) {
        std::error_code e;
        for (const auto& entry : fs::directory_iterator(dir, e)) {
            std::string ext = Utf8(entry.path().extension());
            std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char ch) { return std::tolower(ch); });
            if (ext != ".3ds" && ext != ".cci" && ext != ".cxi" && ext != ".zcci" && ext != ".zcxi") continue;
            const std::string path = Utf8(entry.path());
            if (CheckGame(path).empty()) return path;
            if (first.empty()) first = path;
        }
    }
    return first;
}
#endif

void ReadGame() {
    std::string game = Trim(ReadText(S.user / "albw" / "game-path.txt"));
#if defined(__ANDROID__) || defined(__SWITCH__)
    std::error_code e;
    if (game.empty() || !fs::is_regular_file(FromUtf8(game), e)) {   // copied in over USB: found there
        game = FindGame();
        if (!game.empty()) WriteText(S.user / "albw" / "game-path.txt", game + "\n");
    }
#endif
    std::scoped_lock lock{S.lock};
    S.game = game;
    S.game_note = CheckGame(S.game);
#ifdef __ANDROID__
    if (S.game.empty()) S.game_note = "Choose your game file (a decrypted .3ds, .cci, .cxi or .zcci) with Browse..., or copy it into the user folder below.";
#endif
}

// The launcher's window until it is closed. 0 when closed normally.
int Launcher() {
    started_by = "launcher";   // (its Play, also after a game started without it)
    const std::string settings = Utf8(S.settings);
    albw_settings_load(settings.c_str());
    albw_save_sync_start(Utf8(S.user).c_str(), 0);   // save sync (save_sync.cpp), when set up: the server asked now
    albw_discord_start(1);   // Discord Rich Presence: "In the launcher" (discord.cpp)
    {
        char* base = SDL_GetBasePath();
        albw_mods_init(Utf8(S.user).c_str(), settings.c_str(), base ? base : "");
        if (base) SDL_free(base);
    }
    AlbwIni::File file(settings);
    albw_overlay_launcher(1);
    albw_overlay_start(0, static_cast<int>(file.Number("native", "resolution", 4)), file.Bool("native", "vsync", true),
                      static_cast<int>(file.Number("native", "volume", 100)),
                      static_cast<int>(file.Number("native", "aniso", 1)), file.String("native", "filter", "fsr") != "linear",
                      file.Bool("native", "power_saving", ALBW::PowerSavingDefault()));
    ReadGame();
    CheckCode();
    S.report_logs = ScanLogs();   // (the REPORT tab's, there when it first shows; looked at again each time it does)
#ifdef __ANDROID__
    ReadGpuDriver();
    ReadPlace();
#endif
    video_option("layout", "single");
    video_option("renderer", file.String("native", "renderer", "auto").c_str());   // the launcher's window too
    if (video_init(3)) {
        Say("launcher: no window (Vulkan or OpenGL 3.3 is needed)\n");
        video_explain(Utf8(S.user / "launcher.log").c_str());
        return 1;
    }
#ifdef __ANDROID__
    {   // Qualcomm's Adreno GPUs: what libadrenotools loads drivers for
        std::scoped_lock lock{S.lock};
        S.gpu_driver_option = video_gpu_vendor() == 0x5143;
        S.dirty = true;
    }
    Say("launcher: GPU driver for the game: %s\n", !S.gpu_driver_option ? "the system's (not an Adreno GPU)"
                 : S.gpu_driver.empty() ? "the system's" : S.gpu_driver.c_str());
#endif
    Publish();
    // a newer release (the updates section); not under RecompLauncher, which brings each release itself
#ifndef __SWITCH__   // (no updates of its own yet: a new alinkbetweenscreens.nro is copied over this one)
    if (!S.update_checker.joinable() && !UnderRecompLauncher())   // (a game started without the launcher made its own look: its result is kept)
        S.update_checker = std::thread([] { CleanUpdate(); CheckForUpdate(); });
#endif
#ifdef __ANDROID__
    auto code_checked = std::chrono::steady_clock::now();   // (the native code's last look, below)
#endif
    for (;;) {
        bool playing;
        {
            std::scoped_lock lock{S.lock};
            if (S.quit) break;
            playing = S.playing;
        }
        if (playing) {   // the game runs: wait for it, the window hidden
            stage_set(0, nullptr);   // idle, not "drawing the frame" (the watchdog said so every 5 s of a game)
            SDL_PumpEvents();
            const int code = Poll(S.game_process, false);
            if (code == -1) { std::this_thread::sleep_for(std::chrono::milliseconds(100)); continue; }
            Say("launcher: the game ended (%d)\n", code);
            {
                std::scoped_lock lock{S.lock};
                Close(S.game_process);
                S.playing = false;
            }
            if (code == ALBW_EXIT_RESTART) {   // its menu's Restart
                SyncRestart();
                if (StartGame()) continue;
            }
            // The game closed (its window, its menu's Quit): the program ends with it. The launcher comes back for its
            // menu's Quit to the launcher, and after an error (the REPORT tab). Until 2026-12-05 it came back every
            // time, a second window to close (the user: "it seems like 2 versions of the game open? Like the launcher
            // and game").
            if (code == 0) {
                Say("launcher: the game was closed: the launcher closes too\n");
                std::scoped_lock lock{S.lock};
                S.quit = true;
                continue;
            }
            recomp_saves_resume();   // save sync: the server asked again (the game may have saved)
            albw_overlay_reload();   // what its menu changed
            CheckCode();
            albw_discord_hold(0);
            {   // the session just played is the newest log (the REPORT tab)
                auto logs = ScanLogs();
                std::scoped_lock lock{S.lock};
                S.report_logs = std::move(logs);
                S.dirty = true;
            }
            video_show(1);
        }
#ifdef __ANDROID__
        // The native code comes from a PC, often copied in while the launcher is open (or in the background, where
        // coming back to it resumes it): looked for again every 2 s (#58, #63: "Not built yet" until the app started again)
        if (const auto now = std::chrono::steady_clock::now(); now - code_checked >= std::chrono::seconds(2)) {
            code_checked = now;
            CheckCode();
        }
        ApplyInstalled();   // a GPU driver AlbwActivity unpacked
        ApplyImported();    // a game file or native code AlbwActivity copied in
#endif
        static auto looked = std::chrono::steady_clock::now();
        if (const auto now = std::chrono::steady_clock::now(); *RandomizerZip && now - looked >= std::chrono::seconds(1)) {
            looked = now;
            AdoptArchipelago(false);
        }
        Publish();
        if (!video_frame()) break;   // the window was closed (or its picture lost for good: video_end_reason, in the log)
        std::this_thread::sleep_for(std::chrono::milliseconds(4));   // the presentation paces it; without V-Sync too
    }
    CancelBuild();
    if (S.worker.joinable()) S.worker.join();
    if (S.saves_worker.joinable()) S.saves_worker.join();   // a search for saves (20000 folders at most)
    {   // a check or download still running: stopped (an update being put in place finishes first)
        std::scoped_lock lock{S.lock};
        Kill(S.update_tool);
    }
#ifdef __ANDROID__
    if (S.update_checker.joinable()) S.update_checker.detach();   // (its request cannot be stopped; the process ends with _exit: main.c)
#else
    if (S.update_checker.joinable()) S.update_checker.join();
#endif
    if (S.update_worker.joinable()) S.update_worker.join();
    StopRandomizer();     // a seed being made
    {   // a report under way: stopped (its sign-in waits for the player; an upload ends with its request)
        std::scoped_lock lock{S.lock};
        S.report_cancel = true;
        Kill(S.report_tool);
    }
    if (S.report_worker.joinable()) S.report_worker.join();
    albw_discord_stop();
#ifdef __ANDROID__
    if (S.place_worker.joinable()) S.place_worker.join();   // a move: finished first
    if (!S.place_restart) albw_settings_save();   // (moved: saved before it, and the old place is gone)
#else
    albw_settings_save();
#endif
    video_shutdown();
#ifdef __ANDROID__
    if (S.place_restart) {   // moved: the launcher again, in its new place
        Say("launcher: starting again in the new place\n");
        albw_android_relaunch(0, nullptr);
    }
#endif
    if (!S.restart_into.empty()) {   // an update: its program, in this one's place (its launcher, Skip the launcher or not)
        Say("launcher: starting %s\n", Utf8(S.restart_into).c_str());
#ifdef _WIN32
        Child c;
        if (Spawn({Utf8(S.restart_into), "--launcher"}, S.restart_into.parent_path(), false, {}, false, c)) Close(c);
#elif defined(__SWITCH__)
        std::fprintf(stderr, "launcher: no updates of its own on the Switch\n");
#else
        unsetenv("LD_LIBRARY_PATH");   // this AppImage's libraries; the new one sets its own
        const std::string path = Utf8(S.restart_into);
        execl(path.c_str(), path.c_str(), "--launcher", static_cast<char*>(nullptr));
        Say("launcher: could not start the new version\n");
#endif
    }
    return 0;
}

// Play without the launcher's window (alinkbetweenscreens-direct; Skip the launcher, `how` "skip"): the game at once, and again
// when its Restart asks. Its exit code, or the launcher's window in its place when:
//   - the game cannot start yet (no game file, the native code missing or built by another version);
//   - a newer release waits (UpdateWaiting: found while a game ran before), which its Game tab then offers;
//   - the game's menu asks (Quit to the launcher, ALBW_EXIT_LAUNCHER);
//   - the game ended with an error: it could not start, or it crashed (the REPORT tab is there, and the settings).
//     Not under RecompLauncher, which reports it itself: there the game's exit code.
// While the game runs, an update's leftovers are cleaned and the releases looked at, as the launcher does when it opens.
int PlayWithoutLauncher(const char* how) {
    ReadGame();
    CheckCode();
    bool ready;
    {
        std::scoped_lock lock{S.lock};
        ready = !S.game.empty() && S.game_note.empty() && S.code == Code::Ready;
    }
    if (!ready) {
        Say("launcher: the game cannot start yet (the game file or the native code): the launcher\n");
        return Launcher();
    }
    const bool own_updates = !UnderRecompLauncher();   // (RecompLauncher brings each release itself)
    if (own_updates && UpdateWaiting()) {
        Say("launcher: a newer release to install: the launcher\n");
        return Launcher();
    }
    started_by = how;
#ifdef __SWITCH__
    (void)own_updates;
    StartGame();   // the game follows in this same program (main.c)
    return 0;
#endif
#ifndef __ANDROID__
    if (own_updates) S.update_checker = std::thread([] { CleanUpdate(); CheckForUpdate(); });
#endif
    int code = 1;
    for (;;) {
        if (!StartGame()) break;
        code = Poll(S.game_process, true);
        Say("launcher: the game ended (%d)\n", code);
        {
            std::scoped_lock lock{S.lock};
            Close(S.game_process);
            S.playing = false;
        }
        albw_discord_hold(0);
        if (code != ALBW_EXIT_RESTART) break;
    }
    if (code != 0 && code != ALBW_EXIT_LAUNCHER && !own_updates) {
        // RecompLauncher's Play: the game's error is its exit code, for RecompLauncher's crash report (with the
        // newest log of recomplauncher.json's folders.logs), not this launcher's window, which it would wait for
        Say("launcher: the game ended with an error: its code to RecompLauncher\n");
        return code;
    }
    if (code != 0) {   // (the launcher takes over the look at the releases: Launcher joins it)
        Say("launcher: %s: the launcher\n", code == ALBW_EXIT_LAUNCHER ? "the game's Quit to the launcher"
                                                                                   : "the game ended with an error");
        return Launcher();
    }
    {   // the look at the releases, if it still runs, stopped (it waits for the next start)
        std::scoped_lock lock{S.lock};
        Kill(S.update_tool);
    }
    if (S.update_checker.joinable()) S.update_checker.join();
    return code;
}

#ifndef __ANDROID__
// Skip the launcher (PlayerSettings::skip_launcher, the launcher's Game tab), from the settings file
bool SkipLauncher() {
    return AlbwIni::File(Utf8(S.settings)).Bool("General", "skip_launcher", false);
}
#endif

} // namespace

// main.c, when the program is started on its own: the launcher until it is closed (may_skip 0: --launcher, always),
// or with Skip the launcher on, the game at once as the direct start plays it. 0 when closed normally.
extern "C" int albw_launcher_main(int may_skip) {
    Setup();
#ifndef __ANDROID__   // (the app's launcher and game are each a start of the app: android.c)
    if (may_skip && SkipLauncher()) {
        Say("launcher: Skip the launcher is on: the game at once (alinkbetweenscreens --launcher opens the launcher)\n");
        return PlayWithoutLauncher("skip");
    }
#else
    (void)may_skip;
#endif
    return Launcher();
}

// main.c, --direct (albs-direct.exe, the direct start section): Play at once, without the launcher's window, and
// again when the game's Restart asks; the game's exit code. The launcher in its place as PlayWithoutLauncher says.
// RecompLauncher's Play (recomplauncher.json's start) gives the game file the player chose there (`game`, kept as the
// launcher's choice) and the player's launch options there (`extra`, after the launcher's own options for the game).
extern "C" int albw_launcher_direct(const char* game, int extra_count, char** extra) {
    Setup();
    for (int i = 0; i < extra_count; i++) game_options.emplace_back(extra[i]);
    if (game && *game) {
        const std::string path = Trim(game);
        if (Trim(ReadText(S.user / "albw" / "game-path.txt")) != path) WriteText(S.user / "albw" / "game-path.txt", path + "\n");
        Say("launcher: the direct start (--direct), the game file given: %s%s\n", HideHome(path).c_str(),
                     UnderRecompLauncher() ? " (RecompLauncher's Play)" : "");
        return PlayWithoutLauncher(UnderRecompLauncher() ? "recomplauncher" : "direct");
    }
    Say("launcher: the direct start (--direct)\n");
    return PlayWithoutLauncher("direct");
}

// ---- the prepare step: RecompLauncher's setup ----
// main.c, --prepare (recomplauncher.json's prepare): no window and no questions. The game file (`game`, else the one
// chosen before) is checked and kept as the launcher's choice, and the native code built from it as the launcher's
// Build does, unless this version's is there already ("Already built": RecompLauncher runs the step again after each
// update). Printed on stdout: the progress, "progress <0..1> <text>" (Status); a game file that is not the game,
// "wrong-input game <why>"; what failed, as the last line. `done` (recomplauncher.json's prepare.done): removed first,
// written once the game can start, so a step cut short never looks finished. 0 when the game can start.
extern "C" int albw_launcher_prepare(const char* game, const char* done) {
    Setup(false);
    preparing = true;
    Say("launcher: the prepare step (--prepare)%s\n", UnderRecompLauncher() ? ", for RecompLauncher" : "");
    const auto say = [](const std::string& line) {
        std::printf("%s\n", HideHome(line).c_str());
        std::fflush(stdout);
    };
    std::error_code e;
    const fs::path done_file = done && *done ? FromUtf8(done) : fs::path{};
    if (!done_file.empty()) fs::remove(done_file, e);
    const auto finished = [&](const std::string& what) {
        if (!done_file.empty() && !WriteText(done_file, "A Link Between Screens " ALBW_NATIVE_VERSION "\n")) {
            say("Could not write " + Utf8(done_file) + ". Check that the game's folder can be written to.");
            return 1;
        }
        say("progress 1 " + what);
        return 0;
    };
    const std::string path = Trim(game && *game ? std::string(game) : ReadText(S.user / "albw" / "game-path.txt"));
    if (path.empty()) {
        say("wrong-input game Choose your decrypted dump of The Legend of Zelda: A Link Between Worlds (USA, Europe or Japan).");
        return 1;
    }
    Status("Checking your game file");
    if (const std::string why = CheckGame(path); !why.empty()) {
        Say("launcher: the game file %s: %s\n", HideHome(path).c_str(), why.c_str());
        say("wrong-input game " + why);
        return 1;
    }
    SetGame(path);   // (the launcher's choice from now on: game-path.txt; and the native code looked at)
    {
        std::scoped_lock lock{S.lock};
        if (S.code == Code::Ready) {
            Say("launcher: the native code is this version's: nothing to build\n");
            return finished("Already built");
        }
    }
    const auto started = std::chrono::steady_clock::now();
    const std::string error = Build(path, false);
    if (!error.empty()) {
        Say("launcher: the build failed: %s\n", HideHome(error).c_str());
        say("The build's log: " + Utf8(S.user / "albw" / "recomp-build.log"));
        say(error);
        return 1;
    }
    {
        std::scoped_lock lock{S.lock};
        S.code = Code::Missing;   // (CheckCode keeps a failure's state; this is a fresh look)
    }
    CheckCode();
    {
        std::scoped_lock lock{S.lock};
        if (S.code != Code::Ready) {
            say("The native code was built, but A Link Between Screens cannot use it (" + S.code_note + "). Its log: " +
                Utf8(S.user / "albw" / "recomp-build.log"));
            return 1;
        }
    }
    const auto seconds = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now() - started).count();
    Say("launcher: built in %lld s\n", static_cast<long long>(seconds));
    return finished("Built in " + std::to_string(seconds / 60) + " min " + std::to_string(seconds % 60) + " s");
}
