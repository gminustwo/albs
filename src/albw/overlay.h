// Copyright 2026 Samus Returns port
// Licensed under GPLv2 or any later version
// Refer to the license.txt file included.

// In-game settings overlay, drawn by the renderer with Dear ImGui (the DekUI approach). F1 or
// L3+R3 opens it; it is navigable with a gamepad, the keyboard or the mouse, and the game keeps
// running behind it without receiving input. Input and resulting actions cross threads through
// small queues: the Qt thread feeds events and applies emulator changes, the renderer draws.

#pragma once

#include <array>
#include <atomic>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>
#ifndef ALBW_NATIVE
#include <QString>
#endif
#include "albw/overlay_hook.h"
#include "albw/randomizer.h"
#include "albw/tunic_colors.h"

struct ImGuiContext;

namespace ALBW {

/// Options of the single-screen presentation, saved in user/albw/settings.ini.
struct PlayerSettings {
    bool widescreen = true;
    bool ultrawide = true;   ///< With widescreen: the view fills a window wider than 16:9, up to 32:9 (never on without it)
    bool fill_16_10 = true;  ///< With widescreen: the view fills a window taller than 16:9, down to 16:10 (never on without it)
    bool aspect_4_3 = false; ///< alinkbetweenscreens: 4:3 mode (Presentation::aspect_4_3), in place of widescreen while on
    bool aspect_5_3 = false; ///< aLinkBetweenScreens: 5:3 mode, the 3DS's top screen's own shape, in place of widescreen while on (#28)
    float camera_zoom = .7f; ///< The view in play: below 1 wider, above 1 closer (0.7: pulled back, the default since 2026-12-09)
    bool wide_culling = true; ///< alinkbetweenscreens: the game draws all of a wider view (Presentation::wide_culling)
    float hud_scale = .6f;
    float hud_opacity = 1.f;
    bool show_minimap = true;
    float minimap_size = 1.15f;
    float minimap_opacity = .85f;
    float minimap_brightness = 1.f;
    bool show_counters = true;
    bool show_abilities = true;
    bool hud_within_16_9 = false; ///< Ultrawide: the HUD at the corners of the view's middle 16:9
    bool show_hud = true; ///< The HUD in play (hearts, energy, rupees, the action prompt, counters); off: left out
    float hearts_size = .7f; ///< The hearts and the energy gauge at this size (.5 to 1), toward their corner
    /// The HUD's pieces in play, each in a place of the view (the HUD tab's grid): HudPiece order, a HudPlace each (the
    /// lower right is the action prompt's alone). By default the hearts at the upper left, the rupees at the lower
    /// left, the equipped items at the upper right, the counters at the top's middle, the minimap under the items.
    std::array<int, 5> hud_place{0, 3, 2, 1, 2};
    bool corner_map = false;          ///< The minimap in play (Presentation::corner_map), its size and opacity
    float corner_map_size = .4f, corner_map_opacity = .7f;
    bool touch_controls = true;       ///< Phones and tablets: the 3DS's buttons over the picture (#45), their size and opacity
    float touch_size = 1.f, touch_opacity = .75f;
    bool straight_stick = false;      ///< Link goes exactly where the stick points (Presentation::straight_stick, #44)
    bool map_pauses = true;           ///< The game stopped while the map is up (Presentation::map_pauses)
    float panel_scale = 1.f;
    bool fit_pause = true;  ///< The pause screen laid out over the whole window, its pieces keeping their shape
    float menu_backdrop = .5f; ///< How dark the game behind the touch-screen menus is (albw_overlay_place)
    bool control_hints = true;  ///< Help text beside the pause menu, file select and touch mode
    float menu_scale = 1.34f;
    bool show_fps = false;
    int fps_place = 1;           ///< The FPS counter's place: a HudPlace, HudTopMiddle by default (#16)
    float fps_size = 1.f;        ///< Its size, 1 = as before there was a choice
    bool fps_background = true;  ///< Its dark box; off, the number alone, with an outline
    int frame_rate = 60; ///< One of FrameRate::Choices (albw/frame_rate.h)
    // alinkbetweenscreens's picture (EmulatorSettings::bloom_option, hdr_option)
    float bloom = .75f;    ///< The game's glow, 1 = as the game draws it
    bool hdr = false;      ///< HDR output
    float hdr_peak = 0.f;  ///< HDR: the brightest highlights in nits, 0 = the display's peak
    float hdr_paper = 0.f; ///< HDR: the game's white in nits, 0 = Windows' SDR content brightness
    bool fxaa = false;          ///< FXAA on the game's picture at its internal resolution (#51)
    bool smooth_packs = false;  ///< Texture packs' textures filtered smoothly where the game filters its own sharply (#51)
    float brightness = 1.f;     ///< The picture's brightness, contrast and saturation, 1 = as drawn (#25; 0.5..1.5)
    float contrast = 1.f;
    float saturation = 1.f;
    int stereo = 0;             ///< Stereoscopic 3D (#17): 0 off, 1 side by side at half width, 2 at full width
    float stereo_depth = 1.f;   ///< 3D depth: the 3DS's 3D slider (StereoDepthMin..StereoDepthMax; 1 its top)
    bool stereo_swap = false;   ///< The eyes swapped: the right eye's picture on the left
    // Extras otherwise given by amiibo (albw/cheats.h)
    bool unlock_galleries = true;
    bool unlock_fusion_mode = true;
    bool unlock_hard_mode = true;  ///< Hard Mode from the start: a new file and every New Game offer it
    bool fusion_suit = false;
    // Cheats: inventory items kept at their maximum (albw/cheats.h Refills)
    bool infinite_energy = false;
    bool infinite_missiles = false; ///< Super Missiles and Power Bombs too
    bool infinite_aeion = false;
    bool stop_timer = false;   ///< aLinkBetweenScreens: a course's timer stands still (Cheats::StopTimer)
    bool infinite_lives = false;   ///< aLinkBetweenScreens: no life is lost (Cheats::InfiniteLives)
    bool invincible = false;   ///< aLinkBetweenScreens: Link takes no damage (Cheats::Invincible)
    bool max_rupees = false;   ///< aLinkBetweenScreens: the rupees kept at 9999 (Cheats::MaxRupees)
    std::array<Tunic::Choice, 3> tunics{};   ///< aLinkBetweenScreens: the green, blue and red tunics' colors (albw/tunic_colors.h)
    std::array<Tunic::Choice, 3> caps{{{Tunic::Same}, {Tunic::Same}, {Tunic::Same}}};   ///< ...and the cap's of each
    int damage_taken = 100;   ///< alinkbetweenscreens: percent of a hit's damage Samus takes (Cheats::DamageTakenChoices)
    int damage_dealt = 100;   ///< alinkbetweenscreens: percent of a hit's damage enemies take (Cheats::DamageDealtChoices)
    int language = 1; ///< The game's text: a 3DS system language, one of Languages (alinkbetweenscreens)
    bool discord_presence = true; ///< alinkbetweenscreens: Discord Rich Presence (runtime/albw/discord.cpp)
    /// alinkbetweenscreens (a PC): a Randovania seed's game connection (runtime/soc.c) takes other devices' connections, not
    /// only this computer's. Off by default; the Android app always takes them.
    bool randovania_lan = false;
    /// alinkbetweenscreens: 3DS mode, from the game's next start (Presentation::original). Never on by default, and no preset
    /// turns it on.
    bool original_3ds = false;
    /// alinkbetweenscreens (not the Android app): the launcher's Skip the launcher. Started on its own, the program plays at
    /// once (as alinkbetweenscreens-direct); the launcher still opens when the game can't start, a newer release waits, the game
    /// crashed or its menu's Quit to the launcher asked (native/runtime/albw/launcher.cpp). Off by default.
    bool skip_launcher = false;
    // Online co-op (native/runtime/coop_net.h): the CO-OP tab's
    int online_mode = 0;         ///< How players connect: 0 the private relay, 1 direct when possible, 2 LAN or address
    std::string online_name;     ///< This player's name, as the others see it ("": Player)
    bool online_public = false;  ///< Rooms hosted here are in the public list
    bool online_names = true;    ///< The others' names over their Links
    bool online_save = false;    ///< The game plays the co-op save, whose progress a room shares (from its next start)
    bool online_enemies = true;  ///< With it: the enemies of an area are shared too
    std::string online_code;     ///< The room code last typed
    std::string online_address;  ///< The host's address last typed
    // The video settings the player last set by hand, which no preset makes (the Display tab's Custom): kept when a
    // preset replaces them, so Custom brings them back
    bool custom_video = false; ///< The values below are the player's (none yet: Custom is not offered)
    int custom_resolution = 4;
    int custom_aniso = 1;
    bool custom_fsr = true;
    int custom_frame_rate = 60;
    bool custom_wide_culling = true;
    bool custom_power_saving = false;

#ifdef ALBW_NATIVE
    // alinkbetweenscreens reads and writes settings.ini without Qt (native/runtime/albw/settings.cpp)
    void Load(const std::string& path);
    void Save(const std::string& path) const;
#else
    void Load(const QString& path);
    void Save(const QString& path) const;
#endif
    /// Pushes the values to the renderer (albw/presentation.h).
    void Publish() const;
    /// The values the game plays with: these, or in 3DS mode (Presentation::original) with the 3DS's 5:3 view in place
    /// of widescreen and the zoom (the player's own are kept for when it is off).
    PlayerSettings AsPlayed() const;
};

/// The languages the North American game (revision 1) has text for, by 3DS system language (cfg block 0x000A0002):
/// English, French and Spanish (its LocalizedData: UsEnglish, UsFrench, UsSpanish).
/// The game's languages (3DS system language values): the European game has all five, the North American one those
/// marked `usa` (English, French and Spanish)
struct Language {
    const char* name;
    int value;
    bool usa;
};
inline constexpr std::array<Language, 5> Languages{{
    {"English", 1, true},
    {"Fran\xC3\xA7" "ais", 2, true},
    {"Deutsch", 3, false},
    {"Italiano", 4, false},
    {"Espa\xC3\xB1" "ol", 5, true},
}};

/// Camera zoom range: the widest and the closest view in play (1 is the game's).
inline constexpr float CameraZoomMin = .5f;
inline constexpr float CameraZoomMax = 1.5f;

/// Stereoscopic 3D choices (PlayerSettings::stereo) and the depth's range: the 3DS's slider from its first step, and past
/// its top up to three times as deep (#15: a 3DS's full 3D looks shallow on a large 3D display or in VR)
inline constexpr std::array<const char*, 3> StereoNames = {"Off", "Side by side (half width)",
                                                           "Side by side (full width)"};
inline constexpr float StereoDepthMin = .1f;
inline constexpr float StereoDepthMax = 3.f;

/// Frame rate choices, as FrameRate::Choices: the game's own 60, and 90, 120 and 144 by frame interpolation.
inline constexpr std::array<const char*, 4> FrameRateNames = {"60 FPS (original)", "90 FPS (experimental)", "120 FPS (experimental)",
                                                              "144 FPS (experimental)"};

/// The damage multipliers' choices, as Cheats::DamageTakenChoices and DamageDealtChoices.
inline constexpr std::array<const char*, 6> DamageTakenNames = {"25%", "50%", "75%", "100% (the game's)", "150%", "200%"};
inline constexpr std::array<const char*, 6> DamageDealtNames = {"50%", "100% (the game's)", "150%", "200%", "300%", "400%"};

/// Internal resolution choices, by factor (0 = match the window).
inline constexpr std::array<const char*, 11> ResolutionNames = {
    "Match window", "1x (240p)",  "2x (480p)",  "3x (720p)",      "4x (960p)", "5x (1200p)",
    "6x (1440p)",   "7x (1680p)", "8x (1920p)", "9x (2160p, 4K)", "10x (2400p)"};

/// Anisotropic filtering choices (EmulatorSettings::aniso), as video.c takes them, and their names.
inline constexpr std::array<int, 5> AnisoChoices{1, 2, 4, 8, 16};
inline constexpr std::array<const char*, 5> AnisoNames{"Off", "2x", "4x", "8x", "16x"};

/// The largest anisotropic filtering choice up to `value` (settings.ini may hold anything).
constexpr int AnisoChoice(int value) {
    int choice = AnisoChoices.front();
    for (const int c : AnisoChoices) {
        if (c <= value) choice = c;
    }
    return choice;
}

/// The Display tab's video presets: the internal resolution, anisotropic filtering, upscaling, frame rate and how much
/// of a wider view the game draws, set together; Minimum also turns power-saving waits on. Other values are Custom,
/// which the menu keeps (PlayerSettings::custom_video) while a preset is in use. Bloom only scales the game's glow, and
/// V-Sync and HDR follow the display: presets leave them as they are.
struct VideoPreset {
    const char* name;
    int resolution;     ///< Internal resolution factor (at most EmulatorSettings::max_resolution)
    int aniso;          ///< One of AnisoChoices
    bool fsr;           ///< Upscaling with FSR 1, else linear
    int frame_rate;     ///< At least this, so a faster rate chosen for a faster display stays (Minimum: the game's own 30)
    bool only_3ds_view; ///< (Samus Returns' camera: unused here, false)
    bool power_saving;  ///< Turns power-saving waits on; false leaves them as they are (they follow the processor)
};
inline constexpr std::array<VideoPreset, 4> VideoPresets{{
    {"Minimum", 2, 1, false, 60, false, true},
    {"Medium", 4, 1, true, 60, false, false}, // the launcher's defaults
    {"High", 6, 8, true, 60, false, false},
    {"Ultra", 9, 16, true, 60, false, false},
}};

/// Power-saving waits by default: on a processor with 4 threads or fewer, where the spinning waits take the game's.
inline bool PowerSavingDefault() {
    const unsigned threads = std::thread::hardware_concurrency();
    return threads != 0 && threads <= 4;
}

/// Emulator options shown in the overlay. Read and applied on the Qt thread.
struct EmulatorSettings {
    bool fullscreen = false;
    /// alinkbetweenscreens: the display the game opens on, by name ("": the system's main one); settings.ini [native]
    /// display. The row shows with two displays or more connected, or one chosen that is gone.
    std::string display;
    std::vector<std::pair<std::string, std::string>> displays; ///< Those connected: the name, the name with its size
    int resolution = 9; ///< Internal resolution factor, 0 = match the window
    bool vsync = true;
    int volume = 100;   ///< Percent
    int max_resolution = 10; ///< The largest factor offered
    bool quick_saves = true; ///< Quick save and load
    bool bloom_option = false; ///< The Bloom slider (alinkbetweenscreens)
    bool stereo_option = false; ///< The Stereoscopic 3D rows (alinkbetweenscreens; with Vulkan only: renderer_active)
    bool ultrawide_option = false; ///< The Ultrawide and HUD within 16:9 rows (alinkbetweenscreens)
    bool deck_preset = false;  ///< The Steam Deck preset button (alinkbetweenscreens on a Steam Deck)
    int aniso = 1;             ///< Anisotropic filtering, one of AnisoChoices (1 = off)
    bool aniso_option = false; ///< The Anisotropic filtering row, and the video presets set it (alinkbetweenscreens)
    // alinkbetweenscreens, for slower computers (performance_options): the Upscaling row (the video presets set it too) and the
    // Power-saving waits row
    bool performance_options = false;
    bool fsr = true;           ///< Upscaling with FSR 1, else linear (lighter)
    bool power_saving = false; ///< Waits sleep instead of spinning (alinkbetweenscreens main.c main_set_power_saving)
    // alinkbetweenscreens with a second display (a dual-screen handheld's lower screen): the Bottom screen there row; settings.ini
    // [native] bottom_display. Android: applied at once (video.c's bottom output); Linux: the panel the compositor
    // leases (second_display_lease.c), from the game's next start
    bool bottom_display_option = false;
    bool bottom_display = false;
    int bottom_display_running = -1; ///< Linux: what the running game started with (0, 1); -1: applied at once
    int texture_detail = 1;    ///< Texture pack size: 1 full, 2 half, 4 quarter (alinkbetweenscreens textures.cpp), from the next start
    int texture_detail_running = 1; ///< What the running game loads packs at (in the launcher: the same)
    // alinkbetweenscreens with OpenGL (ALBW_OPENGL): the Graphics API row. 0 automatic (Vulkan with 1.3, else OpenGL), 1 Vulkan,
    // 2 OpenGL, from the next start; settings.ini [native] renderer
    bool renderer_option = false;
    int renderer = 0;
    int renderer_running = 0; ///< The choice the running game started with (in the launcher: the same)
    int renderer_active = 0;  ///< What presents now: 1 Vulkan, 2 OpenGL (0 not known yet)
    int hdr_option = 0;        ///< The HDR rows: 0 none (the emulator build), 1 the display is not in HDR mode, 2 HDR possible
    float display_peak = 1000.f, display_paper = 200.f; ///< The display's peak brightness, Windows' SDR white (nits)
};

/// The controls shown in the overlay's Controls tab. Built and applied on the Qt thread.
struct ControlsSnapshot {
    struct Row {
        int id;              ///< Settings::NativeButton value, or 100 + NativeAnalog value
        std::string label;   ///< The 3DS control
        std::string binding; ///< What it is bound to
    };
    std::string profile;
    std::vector<Row> rows;
    int capturing = -1; ///< Row waiting for a new input, or -1
    bool controller_connected = false;
    bool right_stick_option = false; ///< alinkbetweenscreens: the Aeion abilities can be put on the right stick
    bool right_stick_dpad = false;   ///< The right stick is the D-pad, the pad's D-pad the Circle Pad
    /// aLinkBetweenScreens: the Controls tab's face buttons. Each of the pad's four (SDL's order by position: bottom,
    /// right, left, top) and the control bound to it (C_A...: 0 A, 1 B, 2 X, 3 Y; another control, or -1 none).
    bool face_option = false;
    std::array<int, 4> face{-1, -1, -1, -1};
    bool trigger_option = false;     ///< alinkbetweenscreens: the triggers are buttons with a press point (#35)
    int trigger_press = 50;          ///< How far a trigger is pulled to press it, % of its travel (10..90)
    int stick_deadzone = 5;          ///< aLinkBetweenScreens: the left stick's dead zone, % of its travel (0..30)
    bool rumble_option = false;      ///< aLinkBetweenScreens: the controller rumbles (albw-native's cues)
    int rumble_level = 3;            ///< 0 off, 1 low, 2 medium, 3 high
    bool rumble_heartbeat = false;   ///< A heartbeat while the hearts are low
    /// alinkbetweenscreens: gamepad combos for Quick save and Quick load, rows ComboRow and ComboRow + 1 ("Back + RB", "" for
    /// none). A capture takes whatever is held when its count ends: combo_until (steady clock, seconds).
    static constexpr int ComboRow = 200;
    std::string combos[2];
    double combo_until = 0;
};

/// The Mods and Textures tabs: game mods and texture packs (albw/mods.h). Built and applied on
/// the Qt thread.
struct ModsSnapshot {
    struct Entry {
        std::string name;
        std::string detail; ///< What a mod changes; a pack's texture count and pack.json details
        bool enabled;
    };
    std::vector<Entry> mods; ///< Game mods, highest priority first
    std::string mod_folder;
    std::vector<Entry> packs; ///< Texture packs, highest priority first
    std::string folder;
    bool preload = false;
    bool dump = false;
    bool restart_needed = false; ///< Changed since the game booted
    bool texture_options = true; ///< Preload can be changed
    bool dump_option = true;     ///< Dump can be changed (not on a alinkbetweenscreens without libpng)
    unsigned dumped = 0;         ///< alinkbetweenscreens: the textures dumped this session
    std::string dump_folder;     ///< alinkbetweenscreens: where they go
    /// alinkbetweenscreens: AlonBorodAHub's 60 FPS patch, made into a game mod: 0 not offered, 1 installed from here
    int fps60_option = 0;
    bool fps60_installed = false;    ///< The mod this made is in the game mods folder
    int fps60_state = 0;             ///< 0 none, 1 under way, 2 installed, 3 failed
    std::string fps60_note;          ///< Its step, or what went wrong
};

/// alinkbetweenscreens's launcher: the menu before the game runs (native/runtime/albw/launcher.cpp). Its
/// Game tab starts with Play, the game file and the native code (the game's code recompiled from
/// the player's dump). Built and applied on the launcher's thread.
struct LauncherSnapshot {
    enum class Code { Missing, Ready, Outdated, Building, Failed, OtherGame };
    bool active = false;     ///< The menu is the launcher (no game running)
    std::string version;     ///< "A Link Between Screens 0.1.0"
    std::string game;        ///< The dump's path, empty when none was chosen
    std::string game_note;   ///< What is wrong with it, or empty
    Code code = Code::Missing;
    std::string code_note;   ///< When it was built, the build's step, or what failed
    float progress = -1.f;   ///< The build's progress, 0..1, or -1 when unknown
    bool can_play = false;
    bool can_browse = false; ///< A file dialog is there
    std::string folder;      ///< The user folder (saves, settings, mods)
    /// A newer release (launcher.cpp looks when it starts): offered, being put in place, or failed
    enum class Update { None, Available, Working, Failed };
    Update update = Update::None;
    std::string update_version;      ///< "0.2.0"
    std::string update_note;         ///< Its size, the download's progress, or what failed
    float update_progress = -1.f;    ///< The download's progress, 0..1, or -1
    bool update_installable = false; ///< The launcher can put it in place (else: its download page)
    bool updates_by_recomplauncher = false; ///< RecompLauncher installed it and brings its updates (none looked for here)
    /// The program beside the launcher that starts the game without it (alinkbetweenscreens-direct.exe), once
    /// the native code is built; empty when there is none
    std::string direct;
    /// The game's menu, in a game started without the launcher's window (alinkbetweenscreens-direct, or Skip the
    /// launcher): Quit to the launcher is shown (its Quit ends the program)
    bool quit_to_launcher = false;
    /// The native code can be built here (not in alinkbetweenscreens's Android app: a PC builds it there)
    bool can_build = true;
    /// alinkbetweenscreens on a PC: the Android app's native code can be built too (Build for Android)
    bool android_build = false;
    std::string android_note; ///< The Android build's result: where to copy it, or what failed
    /// alinkbetweenscreens's Android app (#27): the game file (Browse...) or the native code (Import the native code...)
    /// chosen with the system's file picker and copied into the user folder
    bool can_import_code = false;
    int import_what = 0;             ///< 0 the game file, 1 the native code
    float import_progress = -1.f;    ///< The copy's progress, 0..1, or -1 when none is under way
    std::string import_note;         ///< Its progress, or how it ended
    bool import_bad = false;         ///< The note is a failure
    /// Save import (launcher.cpp, the saves section): the saves of a 3DS backup or another emulator,
    /// looked for under a folder the player chooses, then put in place of the ones here once confirmed
    enum class Saves { Idle, Searching, Confirm, Done, Failed };
    Saves saves = Saves::Idle;
    std::string saves_from;   ///< Confirm: the folder holding the saves found
    std::string saves_detail; ///< Confirm: how many files, when last saved, other save folders there
    std::string saves_note;   ///< Searching: where; Done: where the previous saves went; Failed: why
    std::string coop_note;    ///< What Copy my normal save did
    std::string saves_folder; ///< Where the game keeps its saves
    bool albw_native_saves = false; ///< albw-native, another PC port, has saves on this PC: they can be imported (#46)
    /// alinkbetweenscreens: save sync with the player's own save server (native/runtime/albw/save_sync.cpp), the launcher's and
    /// the game's "Save sync" row; Off (no row) unless the user folder has save_server.json. recomp_saves_c.h's order.
    enum class Sync { Off, Checking, Synced, Uploading, Downloading, Conflict, Offline, Failed };
    Sync sync = Sync::Off;
    bool sync_booted = false;     ///< The game has its save: the server's can only come at the next start
    std::string sync_text;        ///< What it did last, or is doing
    std::string sync_local_when;  ///< Conflict: this device's save, last changed
    std::string sync_server;      ///< Conflict: the server's newest ("from steamdeck at 2026-12-07 20:30")
    /// alinkbetweenscreens's Android app on an Adreno GPU: the game's Vulkan driver, the system's or one the
    /// player installed (a driver package as emulators take them: Mesa's Turnip and the like)
    bool gpu_driver_option = false;
    std::vector<std::pair<std::string, std::string>> gpu_drivers; ///< Installed: folder name, name shown
    std::string gpu_driver;      ///< The chosen one's folder name; empty: the system's
    std::string gpu_driver_note; ///< An install's or removal's result, or why the game went back to the system's
    bool gpu_driver_bad = false; ///< The note is a failure
    /// Bug reports (launcher.cpp, the bug reports section; the REPORT tab): sent to the repository's GitHub Issues with
    /// the log of the play session the player chooses, after they sign in to GitHub with a code. The launcher has the
    /// tab, and so has the game's menu (albw_report_game_start), where this session's own log comes first.
    struct SessionLog {
        std::string name;    ///< "alinkbetweenscreens_2026-11-22_13-08-20.log"
        std::string when;    ///< "Today, 13:08:20", or "This session, started 13:08:20"
        std::string detail;  ///< "played 0:01:33, last in Area 4", or how it ended without its last line
        bool ended_badly = false; ///< No "exit:" line: a crash, a freeze, or the game was ended
        bool current = false;     ///< The game's own session: its log is still being written
    };
    enum class Report { Idle, SigningIn, Sending, Sent, Failed };
    bool report_tab = false;             ///< The REPORT tab is shown (the launcher; the game's menu once it has the logs)
    bool report_option = false;          ///< Reports can be sent from here (an app to sign in with; a way to reach GitHub)
    std::vector<SessionLog> report_logs; ///< The play sessions' logs, newest first
    Report report = Report::Idle;
    std::string report_code;      ///< SigningIn: the code to enter on GitHub's page
    std::string report_code_page; ///< SigningIn: that page
    std::string report_note;      ///< The step under way, what failed, or the issue sent
    std::string report_issue;     ///< Sent: the issue's page
    bool report_signed_in = false; ///< Signed in while this launcher (or the game) runs (kept in memory until it closes)
    std::string discord;          ///< The project's Discord invite, empty when there is none
    /// alinkbetweenscreens's Android app: the user folder on the phone's storage or the SD card, and a move between them (#39)
    enum class Place { Idle, Confirm, Moving, Failed };
    bool place_option = false;  ///< The row is shown (the Android app)
    bool place_on_sd = false;   ///< The user folder is on the SD card
    bool place_sd = false;      ///< There is an SD card to move it to
    Place place = Place::Idle;
    std::string place_note;     ///< Confirm: the question; Moving: the progress; Failed: why; Idle: a missing card
    bool place_bad = false;     ///< The note is a failure
    float place_progress = -1.f; ///< Moving: 0..1
};

struct OverlayAction {
    enum class Kind {
        Emulator,         ///< Apply `emulator`
        Player,           ///< The menu closed: save the player settings
        Layout,           ///< Widescreen or the panel size changed: recompute the screen layout
        QuickSave,
        QuickLoad,
        Restart,
        Quit,
        Bind,             ///< Wait for a new input for control `value`
        CancelBind,
        GamepadLayout,    ///< Map every control to the connected gamepad, by position
        KeyboardLayout,   ///< Restore the default keyboard bindings
        RightStickDpad,   ///< alinkbetweenscreens: the Aeion abilities on the right stick (`value` 0 or 1)
        FaceButton,       ///< aLinkBetweenScreens: a face button's control (`value` button << 8 | control; FaceDefault, Face3ds)
        TriggerPress,     ///< alinkbetweenscreens: the triggers' press point (`value` %)
        StickDeadzone,    ///< aLinkBetweenScreens: the left stick's dead zone (`value` %)
        RumbleLevel,      ///< aLinkBetweenScreens: rumble off, low, medium, high (`value` 0..3)
        RumbleHeartbeat,  ///< aLinkBetweenScreens: the low-hearts heartbeat (`value` 0 or 1)
        FrameRate,        ///< The frame rate changed: apply the CPU clock and presentation
        GameMod,          ///< Enable or disable game mod `value` (an index in ModsSnapshot)
        GameModUp,        ///< Raise game mod `value`'s priority
        GameModDown,      ///< Lower game mod `value`'s priority
        GameModsFolder,   ///< Open the game mods folder
        TexturePack,      ///< Enable or disable texture pack `value` (an index in ModsSnapshot)
        TexturePackUp,    ///< Raise texture pack `value`'s priority
        TexturePackDown,  ///< Lower texture pack `value`'s priority
        ModsFolder,       ///< Open the texture packs folder
        DumpFolder,       ///< Open the dumped textures' folder (alinkbetweenscreens)
        PreloadTextures,  ///< Load every pack texture at boot (`value` 0 or 1)
        DumpTextures,     ///< Save the game's textures for making packs (`value` 0 or 1)
        LauncherPlay,     ///< Start the game
        LauncherBuild,    ///< Build the native code from the game file
        LauncherBuildAndroid, ///< alinkbetweenscreens: build the Android app's native code (on a PC)
        LauncherCancel,   ///< Stop the build
        LauncherBrowse,   ///< Choose the game file with a file dialog
        LauncherGame,     ///< The game file typed in: `text`
        LauncherFolder,   ///< Open the user folder
        LauncherUpdate,   ///< Download the newer release and put it in place
        LauncherUpdatePage, ///< Open the newer release's page (what's new; its download)
        LauncherImportSaves,   ///< Choose a folder with saves to import (a folder dialog, then a search)
        LauncherImportAlbwNative, ///< The same, looking in albw-native's own folder (no dialog)
        LauncherImportConfirm, ///< Import the saves found
        LauncherImportCancel,  ///< Leave the saves found
        LauncherSavesFolder,   ///< Open the saves folder
        LauncherCoopCopy,      ///< The normal save copied into the co-op save (the old one kept in its backups)
        LauncherGpuDriver,        ///< alinkbetweenscreens (Android): the game's GPU driver, `text` its folder name ("": the system's)
        LauncherGpuDriverInstall, ///< alinkbetweenscreens (Android): install a GPU driver package (the system's file picker)
        LauncherImportCode,       ///< alinkbetweenscreens (Android): the native code from a PC, its folder chosen with the system's file picker
        LauncherGpuDriverRemove,  ///< alinkbetweenscreens (Android): remove the GPU driver `text`
        LauncherDiscord,          ///< Open the project's Discord invite
        LauncherReportLogs,       ///< Look at the play sessions' logs again (the REPORT tab shown)
        LauncherReportSend,       ///< Sign in if needed, then send the report: `text` its fields, '\x1f' between them
        LauncherReportCancel,     ///< Stop signing in
        LauncherReportCodePage,   ///< Open GitHub's page for the sign-in code
        LauncherReportCopyCode,   ///< The sign-in code to the clipboard
        LauncherReportOpenIssue,  ///< Open the issue just sent
        LauncherReportNew,        ///< Back to an empty report
        LauncherReportLogsFolder, ///< Open the logs folder
        LauncherReportWebForm,    ///< Open the bug report form on GitHub (where reports can't be sent from here)
        LauncherPlaceMove,        ///< alinkbetweenscreens (Android): move the user folder to the other place (asks first)
        LauncherPlaceConfirm,     ///< alinkbetweenscreens (Android): the move confirmed
        LauncherPlaceCancel,      ///< alinkbetweenscreens (Android): the move not wanted
        QuitToLauncher,           ///< alinkbetweenscreens: end the game and open the launcher (a game started without it)
        Fps60Install,             ///< alinkbetweenscreens: make AlonBorodAHub's 60 FPS patch a game mod (`value` 1)
        RandomizerOptions,        ///< alinkbetweenscreens: the randomizer's options: `text` their values, ',' between them (albw/randomizer.h)
        RandomizerMake,           ///< alinkbetweenscreens: make a seed (`text` its number, empty: any)
        RandomizerCancel,         ///< alinkbetweenscreens: stop making it
        RandomizerUse,            ///< alinkbetweenscreens: play the seed in the folder `text` (empty: the normal game)
        RandomizerPage,           ///< alinkbetweenscreens: the randomizer's page
        ArchipelagoAdd,           ///< alinkbetweenscreens: choose the zip of an Archipelago game
        ArchipelagoPage,          ///< alinkbetweenscreens: its add-on's page
        LauncherSyncKeep,         ///< alinkbetweenscreens: save sync's conflict: this device's save goes to the server
        LauncherSyncUseServer,    ///< alinkbetweenscreens: save sync's conflict: the server's save in place of this device's
        LauncherSyncRetry,        ///< alinkbetweenscreens: save sync: ask the server again (it was away, or something failed)
    };
    /// FaceButton's `value` for all four face buttons at once: as by default (Cross / A the game's A), as on the 3DS
    static constexpr int FaceDefault = -1, Face3ds = -2;
    Kind kind;
    EmulatorSettings emulator{};
    int value = 0;
    std::string text{};
};

class Overlay final : public OverlayHook::Interface {
public:
    Overlay();
    ~Overlay() override;

    // Qt thread
    void SetVisible(bool visible);
    bool Visible() const {
        return visible.load();
    }
    /// alinkbetweenscreens: the FPS counter's lower edge in the drawable's pixels as last drawn, 0 when it isn't at the top's middle
    /// (the save states' "Saved" and "Loaded" go below it: #9)
    float FpsBottom() const {
        return fps_bottom.load();
    }
    void Toggle() {
        SetVisible(!Visible());
    }
    /// A text field is being typed in (the last frame's): keys bound to the game (Select is Backspace) are its
    bool Typing() const {
        return visible.load() && typing.load();
    }
    void ShowStartupHint();
    /// A Link Between Worlds' Rename: the 3DS's software keyboard, as a name box over the game (services.c answers the
    /// game with what it gives). Started with the name the game offers and its length; NamePromptResult: 0 open (or
    /// none), 1 confirmed (the name in *name), 2 canceled; each answer given once.
    void StartNamePrompt(const std::string& initial, int max_length);
    int NamePromptResult(std::string* name);
    void SetEmulatorSettings(const EmulatorSettings& settings);
    void SetPlayerSettings(const PlayerSettings& settings);
    void SetControls(const ControlsSnapshot& controls);
    void SetMods(const ModsSnapshot& mods);
    /// alinkbetweenscreens: the randomizer's part of the MODS tab, as it changes
    void SetRandomizer(const Randomizer::Snapshot& snapshot);
    void SetFps60(int state, const std::string& note, bool installed);
    /// alinkbetweenscreens: the launcher's state; while it is active the menu stays open.
    void SetLauncher(const LauncherSnapshot& launcher);
    bool LauncherActive() const {
        return launcher_active.load();
    }
    PlayerSettings GetPlayerSettings();
    /// ImGui key events (ImGuiKey values), mouse in framebuffer pixels.
    void Key(int key, bool down);
    void Analog(int key, bool down, float value);
    void MousePosition(float x, float y);
    void MouseButton(int button, bool down);
    void MouseWheel(float delta);
    /// Typed text (UTF-8), for the text fields (the launcher's game file, its REPORT tab).
    void Text(const char* utf8);
    std::vector<OverlayAction> TakeActions();

    // Renderer (OverlayHook::Interface)
    void Init(const OverlayHook::VulkanContext& context) override;
    void Draw(VkCommandBuffer command, std::uint32_t width, std::uint32_t height) override;
    void Shutdown() override;
    /// alinkbetweenscreens's OpenGL presenter (ALBW_OPENGL): the same menu through Dear ImGui's OpenGL 3 backend, with the
    /// context current; DrawOpenGL draws on the bound framebuffer.
    void InitOpenGL();
    void DrawOpenGL(std::uint32_t width, std::uint32_t height);
    /// alinkbetweenscreens: the menu shows the Mods or Textures tab, so their folders are scanned again for what the player
    /// added or removed meanwhile. Renderer thread.
    bool ModsTabShown() const;

private:
    struct Event {
        enum class Type { Key, Analog, Position, Button, Wheel, Text } type;   ///< Text: `code` a character
        int code;
        bool down;
        float x, y;
    };

    void Push(const Event& event);
    void Act(OverlayAction::Kind kind, int value = 0, std::string text = {});
    /// The launcher's part of the Game tab: Play, the game file, the native code. after_play draws the rows that go
    /// right under Play (how it starts the game).
    void DrawLauncher(const LauncherSnapshot& launcher, float label_width,
                      const std::function<void()>& default_focus, const std::function<void()>& after_play);
    /// The launcher's REPORT tab: a bug report, sent to GitHub with a play session's log.
    void DrawReport(const LauncherSnapshot& launcher, float label_width,
                    const std::function<void()>& default_focus);
    /// alinkbetweenscreens: the Save sync row (the launcher's Game tab and the game's), only while save sync is on.
    void DrawSaveSync(const LauncherSnapshot& launcher, float label_width);
    bool DrawControls(PlayerSettings& p, float scale, float label_width, const std::function<void()>& default_focus);   ///< true: changed
    bool DrawTunics(PlayerSettings& p, float label_width, const std::function<void()>& default_focus);   ///< true: changed
    void DrawRandomizer(float label_width);
    void DrawGameMods(const std::function<void()>& default_focus);
    void DrawTexturePacks(float label_width, const std::function<void()>& default_focus);
    /// The rows of a mod list: enable each one, move it up or down. Returns how many there are.
    int DrawModList(const ModsSnapshot& snapshot,
                    std::vector<ModsSnapshot::Entry> ModsSnapshot::*list, OverlayAction::Kind toggle,
                    OverlayAction::Kind up, OverlayAction::Kind down,
                    const std::function<void()>& default_focus);
    /// A Mods change shows at once; the Qt thread applies it and sends a fresh snapshot.
    void ChangeMods(OverlayAction::Kind kind, int value,
                    const std::function<void(ModsSnapshot&)>& edit);
    /// Below a mod list: the restart offer after a change, else `note`.
    void DrawModsFooter(const ModsSnapshot& snapshot, const char* note);
    ModsSnapshot ModsCopy();
    /// Beside the pause menu and file select: the controls the game only offers by touch, and
    /// how to reach them with touch mode; in touch mode, its own controls.
    void DrawControlHints(float width, float height);
    void DrawCoop(float scale, float width, float height);   ///< Online co-op over the game: the others' names, who came and went, the room's code
    bool DrawCoopTab(PlayerSettings& p, const LauncherSnapshot& launcher, float label_width, float scale, const std::function<void()>& default_focus);
    void DrawMenu(float scale, bool appearing);
    void DrawNamePrompt(float scale, bool appearing);
    void DrawHint(float scale, float width, float height);
    void DrawFps(const PlayerSettings& p, float scale, float width, float height);
    /// One frame of the menu up to ImGui::Render, after the backend's `new_frame`; the backend then draws it.
    void BuildFrame(std::uint32_t width, std::uint32_t height, void (*new_frame)());
    void PlayerChanged(bool layout);
    void EmulatorChanged();

    std::atomic<bool> visible{false};
    std::atomic<bool> typing{false};   ///< ImGui wanted text input in the last frame (Typing)
    std::atomic<int> name_state{0};    ///< the name box: 0 none, 1 open, 2 confirmed, 3 canceled (under `mutex`: name_text)
    std::array<char, 192> name_text{};   ///< (UTF-8: up to three bytes a letter)
    int name_max = 10;
    std::atomic<bool> launcher_active{false};
    std::atomic<double> hint_started{-1.0};

    std::mutex mutex; ///< Guards the queues and the settings snapshots below
    std::vector<Event> events;
    std::vector<OverlayAction> actions;
    PlayerSettings player;
    EmulatorSettings emulator;
    ControlsSnapshot controls;
    ModsSnapshot mods;
    Randomizer::Snapshot randomizer;
    std::array<char, 11> randomizer_seed{};   ///< The seed typed in
    bool randomizer_options = false;          ///< Its options shown
    LauncherSnapshot launcher;

    // Renderer thread only
    ImGuiContext* context{};
    bool backend_ready = false;
    bool opengl = false; ///< The backend is OpenGL's (InitOpenGL), not Vulkan's
    float font_size = 32.f;
    double previous_time = 0.0;
    int tab = 0;
    int requested_tab = -1;
    bool was_visible = false;
    float fps = 0.f;
    std::atomic<float> fps_bottom{0.f};
    std::deque<std::pair<double, std::string>> coop_notices;   ///< Online co-op's news and when each goes (the drawing thread's)
    int hint_set = -1;      ///< Control hints shown (or fading out), an index in the hint sets
    float hint_alpha = 0.f;
    std::uint64_t fps_frames = 0; ///< Game frames when the count started
    double fps_started = 0.0;
    std::array<char, 1024> game_input{}; ///< The launcher's game file field
    std::string game_input_from;         ///< The path it was last filled from
    int sync_confirm = 0;                ///< Save sync's conflict: the answer being asked again (1 keep, 2 the server's)
    // The REPORT tab's fields, kept while the launcher (or the game) is open
    std::string report_log;               ///< The chosen log's file name ("": the newest)
    bool report_logs_pending = false;     ///< The tab opened before the logs were read: focus the list when they come
    std::array<char, 256> report_title{};
    std::array<char, 4096> report_what{};
    std::array<char, 4096> report_where{};
    std::array<char, 2048> report_setup{};
    std::array<char, 1024> report_media{};
    bool report_own_dump = false;
    bool report_log_checked = false;
};

/// The overlay registered with the renderer, created by the frontend.
Overlay& GetOverlay();

} // namespace ALBW
