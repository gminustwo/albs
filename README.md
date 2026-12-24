# A Link Between Screens

[![release](https://img.shields.io/github/v/release/gminustwo/albs?filter=v%2A&sort=semver&display_name=tag&label=release&color=orange)](https://github.com/gminustwo/albs/releases/latest)
[![downloads](https://img.shields.io/github/downloads/gminustwo/albs/total?label=downloads&color=brightgreen)](https://github.com/gminustwo/albs/releases)
[![Discord](https://img.shields.io/discord/1580835287947411479?label=Discord&logo=discord&logoColor=white&color=5865F2)](https://discord.gg/BYpJfTREwv)
[![Buy Me a Coffee](https://img.shields.io/badge/Buy%20Me%20a%20Coffee-support-FFDD00?logo=buymeacoffee&logoColor=black)](https://buymeacoffee.com/rengar)

*The Legend of Zelda: A Link Between Worlds* (Nintendo 3DS) on PC, made to play on a single
screen, without an emulator: the game's own code, recompiled from your copy into a native
program. The 3DS's top screen fills your display at its shape (16:9, 16:10, 21:9 or 32:9), and
the touch screen is never shown as such: its menus are drawn over the game when they open, the
rupees sit in a corner of the view, and the map comes up over the view on a button.

A Link Between Screens holds nothing from the game. You supply your own decrypted dump of
*A Link Between Worlds*; the launcher builds the native code from it once.

**Status: early.** The game plays from the title to Lorule Castle, on one screen, at up to
144 FPS and 4K, in 16:9, 16:10, 21:9 and 32:9.

## 3DNewLand

[3DNewLand](https://github.com/gminustwo/3DNewLand) is the same kind of port for *Super Mario 3D
Land* (Nintendo 3DS): the game's own code as a native program on one screen, in widescreen and
ultrawide, at up to 144 FPS and 4K, with HDR, texture packs and save states.
[Download the newest release](https://github.com/gminustwo/3DNewLand/releases/latest).

## msr2ds

[msr2ds](https://github.com/gminustwo/msr2ds) is the same kind of port for *Metroid: Samus Returns*
(Nintendo 3DS): one screen in the style of *Metroid Dread*, with the map in the corner, at up to
144 FPS and 4K, with texture packs, game mods and Randovania.
[Download the newest release](https://github.com/gminustwo/msr2ds/releases/latest).

## Features

- **One screen**: the title's "Press A" sits below the logo on a small card, the opening story's
  text runs as captions under its paintings, and the touch
  screen's menus (its dialogs, the file select's screens) are drawn in the middle of the view
  while they're open; Items and Gear sit beside their descriptions (Gear's
  panel at the left with the description beside it, Items the other way round), with the Close
  bar in the middle; the game behind play's menus is left as it is (no darkening, no change of the camera's zoom); the file select's three files over the game's picture, above the panel of
  the chosen file. In play the energy gauge and the hearts run along the view's top at its left
  (70% size), the items on X and Y at the upper right, the rupees at the lower left, the game's
  counters (its own rupee count left out) at the top's middle (each can go to any corner, the
  middle of the top or bottom edge, or be hidden: the HUD tab), and its prompts keep the lower
  right. A cutscene's **Skip** (Start brings it up) shows over the picture, and **A** or **Start**
  takes it. **Back** pulls the touch screen up over the view (the map, its pins and zoom; Irene's
  bell in a ring beside it, the row of buttons under the map left out) and **Back** or **B** puts it
  away (on the weathervanes' map Irene's bell opens, **B** cancels it); **RT** opens Items and **LT** Gear (**RB** and **LB** with the map up). A pointer moved by the right stick touches
  anything there (**L3** to touch; with the map up, either stick and **A**), and so does the mouse: nothing the
  touch screen does is out of reach.
  A new file's **Rename** opens a name box over the game (the 3DS's keyboard, typed on yours).
  **3DS mode** shows the game as the 3DS does instead: both screens, the mouse as the stylus.
- **60 FPS as the game runs it, and 90, 120 or 144 FPS (experimental)** by frame interpolation
  (pictures between the game's frames).
- **Up to 4K internal resolution** (9x, 2160 lines) and beyond, FSR 1 upscaling, FXAA,
  anisotropic filtering, video presets; Vulkan or OpenGL.
- **HDR** (HDR10 or scRGB), with highlight and paper-white levels and a reset.
- **Texture packs** in Azahar's format: put each one in its own folder in `user/mods/textures/`.
- Widescreen, 16:10 and ultrawide views, the whole view drawn (the game culls for it: no
  pop-in at the sides), the HUD kept at its shape in the corners or hidden; a camera zoom (pulled
  back to show more of the world, 0.7 by default and down to 0.5, or closer); past the edge of
  the overworld area you're in, the land of the areas around it is drawn (their terrain: no
  people or enemies), where the 3DS would never show it; a 5:3 mode
  (the shape of the 3DS's top screen) and a 4:3 mode;
  stereoscopic 3D (side by side), V-Sync, an FPS counter. The new game's opening nightmare is shown
  at 16:9 at most: its backdrop doesn't reach further.
- A launcher, a settings menu in the game's colors (F1, or Back + Start on a controller),
  controller rebinding, save states (Back + RB to save, Back + LB to load), fast-forward (held),
  cheats (invincible, infinite energy, max rupees), a log of every play session, in-game updates,
  save sync with your own save server.
- **Touch controls on Android**: the 3DS's buttons and circle pad drawn over the game, so a phone or tablet needs no
  controller; the map, Items, Gear and the other menus are touched directly.
- **Hint ghosts always have a hint for you**: they ask for Play Coins, which a 3DS earns as you walk around
  with it; here they are filled back up to 300 (wear the Hint Glasses to see the ghosts).
- **Link's tunics and caps in any color**, changed as you play (the MODS tab).
- **A randomizer**: every item somewhere else, with 30 options for what gets shuffled (the launcher's
  MODS tab). It is rickfay's [A Link Between Worlds
  Randomizer](https://github.com/rickfay/z17-randomizer), fetched and run for you; each seed has its
  own saves. For the USA game only, on Windows, Linux and Mac.
- **Archipelago multiworlds** ([below](#archipelago-multiworlds)): your items in other players' games,
  and theirs in yours, through Archipelago's own client.
- **Discord Rich Presence**: your Discord profile shows that you're playing and where you are
  (Hyrule near Kakariko Village, a dungeon, the file select). On by default on PC and Mac, with the
  Discord app open on the same computer; a switch on the GAME tab turns it off.

## Play

1. Download the newest release for your system from
   [Releases](https://github.com/gminustwo/albs/releases/latest): the Windows
   zip, the Linux AppImage (Steam Deck too), the macOS zip (Apple Silicon) or the Android APK.
2. Unpack it anywhere you can write to. Your saves, settings and logs go in a `user` folder
   beside the program (beside the AppImage on Linux; on a Mac in
   `~/Library/Application Support/alinkbetweenscreens`, or in a `user` folder you make beside
   `alinkbetweenscreens.app`). The Mac app is not notarized: the first time, choose **Open
   Anyway** in System Settings, Privacy & Security.
3. Start `albs.exe` (or the AppImage). In the launcher's GAME tab, choose your
   decrypted dump of **The Legend of Zelda: A Link Between Worlds**, the USA, European or Japanese
   release: a `.3ds`, `.cci`, `.cxi` or `.zcci` file. The launcher checks it and builds the
   native code (a few minutes, once). On Android, **Browse...** copies the game file into the
   app; the native code is built on a PC (**Build for Android** on its GAME tab), and
   **Import the native code...** takes the `recomp-android` folder it makes.
4. Press **Play**. `albs-direct.exe`, which the launcher writes beside the
   program, starts the game without the launcher; so does **Skip the launcher**.

The European release plays in English, French, German, Italian or Spanish, the USA release in
English, French or Spanish: the launcher's **Language** (GAME tab). The Japanese release (*Zelda no
Densetsu: Kamigami no Triforce 2*) plays in Japanese. All three read the same saves, so a file from one
continues in another; save states load only into the release that made them.

### On Switch (homebrew)

**Very experimental:** it has only been run in an emulator so far, never on a real Switch, and it ran far below full
speed there. It needs a Switch that already runs Atmosphère and the homebrew menu, and a game to start the menu from.

1. Unzip `alinkbetweenscreens-<version>-switch.zip` to the top of the SD card: it makes `switch/alinkbetweenscreens/alinkbetweenscreens.nro`.
2. On a PC, with your game file chosen: GAME tab, **Build for Android** (a few minutes). The Switch runs the same code.
3. Copy your game file to `switch/alinkbetweenscreens/user` on the SD card, and the PC's `user/albw/recomp-android` folder to
   `switch/alinkbetweenscreens/user/albw`.
4. Hold **R** while starting any game, until the homebrew menu opens, and choose A Link Between Screens there. Started from the album,
   the homebrew menu has too little memory for it.

The first start takes a while (it compiles its shaders). It starts at 2x resolution; the settings change it.
Restart and Quit go back to the HOME menu. It has no online co-op, in-app updates or bug report sign-in: for a new
version, copy the new `.nro` over the old one.

## Online co-op (experimental)

Play with up to three friends. Everyone plays their own game, and in the same area you see each other's Link: where they
are, what they do (merged into a wall too), what they hold, shoot, throw and carry, their tunic's colors, and the sounds
they make. The North American, European and Japanese releases can play together.

To share progress, turn on **Co-op save** in the launcher's **CO-OP** tab before Play. The game then plays a save of its own,
apart from your normal one, and with friends who play theirs you share the story, items, keys, opened chests and doors,
hearts and the rupees out of chests. Each player keeps their own wallet, and an item rented from Ravio is lost only by the
player who falls. **Shared enemies** (on with it, experimental) has you fight the same enemies in the same area: each goes
for the player nearest to it, and what one of you takes from it, a boss included, it loses for everyone. Progress adds up: when someone joins, everyone ends up with all that any of you had.
In the same area the things around you are the same too: pots, bushes and rocks one of you breaks or picks up, torches you
light, chests and locked doors you open, levers you pull, gravestones and statues you move, walls you crack open. What you find in them is your own.
Start a new file together, or copy your normal save into the co-op save from the same tab. The co-op save is backed up at
each start (`user/albw/coop/backups`).

In the game, open the menu (F1, or Back + Start) and the **CO-OP** tab:

- **Host a room** gives you a room code. Your friends type it in their CO-OP tab and choose **Join**.
- **Join any public room** puts you in whichever public room has space, the fullest first.
- **Private relay** (the default) needs no router setup, and nobody sees your address. **Direct when possible** connects the
  players' computers to each other where it can, which is faster but shows them each other's address.
- **LAN or address** uses no service: your friends join by the host's address, on your network, over a VPN such as
  Tailscale, or with UDP port 24874 forwarded to the host.

Everyone needs the same version. Frame rate, resolution and screen shape can differ. The Android app has no room codes yet:
it plays by **LAN or address** only.

## Archipelago multiworlds

[Archipelago](https://archipelago.gg) shuffles the items of several games, each with its own player, into one
another. A Link Between Worlds takes part through
[randomsalience's add-on](https://github.com/randomsalience/albw-archipelago), a separate download that isn't on
Archipelago's own list of games. On Windows, Linux, the Steam Deck or a Mac, with the USA game:

1. Install [Archipelago](https://github.com/ArchipelagoMW/Archipelago/releases) and the add-on, as the add-on's
   [setup guide](https://github.com/randomsalience/albw-archipelago/blob/main/docs/setup_en.md) says. Its steps for
   Azahar aren't needed here.
2. Open your `.apalbw` file with Archipelago and choose your game file when it asks. It makes a `.zip` beside it and
   opens its client.
3. In A Link Between Screens' launcher, on the **MODS** tab, press **Add an Archipelago game...** and choose that
   `.zip`. It becomes the game to play, with its own saves; pick the normal game there to go back to it.
4. Press **Play**, begin a new file, and connect to your multiworld in the client. The game says when the client is
   connected, and so does its menu's MODS tab. What you find while it isn't is sent once it is.

To skip step 3, set `mod_path` under `albw_settings` in Archipelago's `host.yaml` to the full path of your
`user/mods/game` folder: the launcher then takes each new game from there by itself.

The client has to run on the same computer, with no emulator open that uses the same port (45987, UDP). The game is
in English in a multiworld, whatever the language setting. Loading a save state makes the client reconnect, which
takes a second or two. Problems with items, logic or the client are for the add-on's page.

## Controls

| Action | Controller | Keyboard |
|---|---|---|
| Move | Left stick (or the D-pad) | W A S D (or the arrows) |
| Action (talk, lift, merge into walls) | A (Cross) | F |
| Sword | B (Circle) | Space |
| Items (the game's X, Y) | Y, X (Triangle, Square) | R, V |
| L, R (as the game uses them) | LB, RB | Q, E |
| Items screen | RT | Backspace |
| Gear screen | LT | N |
| Pause | Start | Tab |
| The touch screen over the view (the map, its pins): show, put away | Back (View, Share, -); Back or B | M; M or Space |
| Its pointer; touch | Right stick (with the map up, either stick); L3 (with the map up, A) | the mouse |
| With the touch screen up: Gear, Items | LB, RB | Q, E |
| Minimap on / off | (yours to set) | H |
| Settings | Back + Start | F1 |
| Save state / load state | Back + RB / Back + LB | F5 / F8 |
| Fast-forward (held, up to 3x) | Right stick click | G |
| Fullscreen | | F11 |

**On an Android phone or tablet** you can play without a controller. A, B, X, Y, L, R and Start are drawn over the game with
buttons for Items, the map and Gear, and the stick is wherever your finger lands at the left. The map, Items, Gear, the file
select and the game's other menus are touched directly, and a tap anywhere starts the game at the title. **Menu** (or Android's
Back) opens the settings. The buttons go away while you use a controller and come back when you touch the screen; the CONTROLS
tab turns them off and sets their size and opacity.

The face buttons are yours to arrange on the CONTROLS tab: a diamond of the controller's four
buttons (its own symbols or letters), each set to the game's A (action; choosing in menus), B
(sword; going back), X or Y (items). The game's menus follow the same layout as play, so the
button that picks things up is the one that chooses. By default A is the bottom button (A, Cross)
and B the right one (B, Circle), or on a Nintendo controller the buttons with those letters; **As on
the 3DS** puts A on the right. The settings menu itself
always chooses with the bottom button (a Nintendo controller's right one). The game's own button
symbols follow the device and the bindings, in its text, on the action prompt and on the X and Y
badges of the map and Items screens, and the file delete prompt names its X, L and R the same way
(L1 and R1, LB and RB, or the keys): an Xbox controller's letters, a PlayStation controller's
symbols, or the keyboard's keys. With a texture pack the pack's font stays (the symbols are drawn
into it). Rebinding every control, the trigger press point, the stick's dead zone (5% by default),
straight movement and rumble are on the same tab. **Straight movement** (off by default) walks Link
exactly where you push: the 3DS game turns the stick about 5 degrees, so up goes a little to the left. The controller rumbles (High by
default; Off, Low or Medium there) when Link is hit, falls or dies, with the camera's shakes,
hammer landings, spin attacks, dashes into walls, wall merging, portals, doors and item gets,
and, if you turn it on, with a heartbeat while the hearts run low.

**The new Steam Controller (2026)** works with or without Steam. Started from Steam, the game gets it with the
layout you set there. Started any other way (RecompLauncher, or on its own) on Windows or Linux, the game
reads the controller itself, except for its gyro; the trackpad moves the mouse pointer while Steam is
running. On Linux the system needs Steam's device rules (often a package called `steam-devices`).

## Settings

The settings menu (F1, Back + Start) has these tabs:

- **GAME**: volume, Discord Rich Presence, 3DS mode (from the next start), quick save and load,
  restart, quit. In the launcher: the game file, the native code, the language, saves import, updates.
- **DISPLAY**: video presets, fullscreen, the display the game opens on (with two or more
  connected), widescreen, ultrawide, fill 16:10, 5:3 mode (the 3DS's shape), 4:3 mode, camera zoom, HDR, stereoscopic 3D
  (its depth up to 300%, three times a 3DS's), FXAA, smooth texture packs, brightness, contrast and saturation, internal resolution,
  anisotropic filtering, upscaling, frame rate (60, 90, 120, 144), V-Sync, the FPS counter (its
  corner or edge of the screen, its size, and its background on or off), the menu's size; for slower computers, power-saving waits, drawing only the 3DS's view and the
  graphics API (Vulkan or OpenGL).
- **HUD**: the HUD shown or hidden; where its pieces go, on a small picture of the view: the
  hearts and the energy gauge, the rupees, the equipped items (the touch screen's X and Y slots,
  with their buttons' symbols) and the game's counters, each at a corner, the middle of the top or
  bottom edge, or hidden (pieces in one place stack from the edge; the lower right stays the
  action prompt's); a see-through **minimap** (off by default: the touch screen's map, small, under
  the equipped items or wherever you put it; its size and opacity); whether the game **pauses while
  the map is up** (on by default, not in online co-op); the hearts' size; the HUD within the middle 16:9 on ultrawide screens; the
  size of the touch-screen menus drawn over the game, how much the picture behind the file
  select's menus is darkened and how dark the card under the title's "Press A" is (menus in play
  leave the game as it is).
- **TEXTURES**: texture packs (in `user/mods/textures/`, the first listed wins), preloading
  (every pack texture loaded from the start, so none pops in; about 2 GB of memory for a full 4K
  pack). **Dump game textures** (off
  by default) saves every texture the game draws as you play (the game's own, for making packs) in
  `user/dump/textures/`.
- **CHEATS**: Invincible (Link takes no damage), Infinite energy (the purple gauge stays full),
  Max rupees (kept at 9999).
- **MODS**: Link's tunics in any color, each with a cap of its own: the green, the blue and the red
  one in the game's color, one of twelve others, a random one or one you mix yourself. It shows at
  once, with texture packs too, on Link, in his paintings on the walls, on the map and the Gear
  screen. Below it, the randomizer (in the launcher): its options, a seed number to share a game or
  any at random, **Make a seed** (about half a minute), [Archipelago](#archipelago-multiworlds) games, and which game to play, the normal one or one
  of your seeds. Begin a new file in a seed: its saves and quick save are its own
  (`user/albw/randomizer/saves/`), and the normal game's are never touched. `spoiler.json` in the
  seed's mod folder tells where everything is. With the European or Japanese game the randomizer is not
  offered, and seeds already made wait for the USA one. Then game mods (in `user/mods/game/`).
- **CONTROLS** (on Android, the touch controls too) and **REPORT** (your session logs, and the bug report form).

## Saves

Saves are in `user/native-save/savedata/` (the game's own files: `SaveCommon.bin` and
`Save_0.bin` to `Save_2.bin`). **Import saves...** in the launcher brings them from a 3DS
backup (Checkpoint, JKSM), a 3DS emulator's folder (Azahar, Citra, Lime3DS) or
[albw-native](https://github.com/spacestate1/albw-native)'s; the saves it replaces go to
`user/albw/save-backups/` first. When albw-native has saves on the PC (in
`.local/share/albw-port/save` in your home folder), **Import from albw-native** finds them by itself;
for its portable mode, use **Import saves...** and choose its `albw-data` folder. Save states are in `user/states/` and load only
into the build that made them.

## Known issues

- In 21:9 and 32:9 the view shows everything the game draws beyond the 3DS's own view: in the
  places tried the land goes on to the edges. Something that appears late, or a gap, at the far
  left or right is worth a report.
- The save import has not been tried yet.

## Reporting a problem

Bugs go on [Issues](https://github.com/gminustwo/albs/issues/new/choose): pick **Bug report**, and
the form asks for what helps. The **REPORT** tab, in the launcher or in the game's menu (F1 or
Back + Start), lists your session logs by date and time, and its button opens the form in your
browser and the logs folder beside it. Please check the open issues first, and report one problem
per issue. What to have at hand:

- **The version**: at the bottom of the launcher's GAME tab and on the log's first line, e.g.
  "A Link Between Screens 0.1.3". Newer versions may already fix it: the launcher offers updates.
- **Your game**: the USA, European or Japanese release (the log's `game:` line names it).
- **What happened and where**: Hyrule or Lorule, the area or dungeon and its floor (or a menu,
  a cutscene, the launcher) and the moment, whether it happens every time, and how to get there.
- **The session log (required)**: a bug report needs the log of the play session where the
  problem happened. Every start of the game writes a new one, named by the date and time it
  started (`alinkbetweenscreens_2026-12-05_09-43-50.log`), and the newest 10 are kept: a later
  start writes a newer log and never overwrites this one. So if you started the game again
  afterwards, the newest log is from that later start: pick the right one by its date and time,
  and drag it into the issue. It's in the `logs` folder of your user folder (**Open the user
  folder** in the launcher opens it):
  - Windows: `user\logs` next to `albs.exe` (or `%LOCALAPPDATA%\alinkbetweenscreens\user\logs` if
    that folder can't be written)
  - Steam Deck / Linux: `user/logs` beside the AppImage (or
    `~/.local/share/alinkbetweenscreens/user/logs` if that folder can't be written)
  - macOS: `~/Library/Application Support/alinkbetweenscreens/user/logs` (or `user/logs` beside
    `alinkbetweenscreens.app` if you made a `user` folder there)
  - Android: `Android/data/io.github.gminustwo.albw/files/user/logs` (over USB from a PC)
  - Switch: `switch/alinkbetweenscreens/user/logs` on the SD card

  It lists your settings, your PC, the frame rate every 30 seconds, where you were, and what
  the game was doing in a freeze or a crash. Your home folder is written as `%USERPROFILE%`
  or `~`, so you can attach it as it is.
- **Your setup**: the controller (and whether you start A Link Between Screens from Steam), your
  display and aspect ratio, the frame rate, a texture pack or mods if you use them, your PC's CPU
  and graphics card.
- **A screenshot or a short video** for anything you can see.

Ideas and feature requests go on
[Discussions > Feature Requests](https://github.com/gminustwo/albs/discussions/categories/feature-requests)
instead, where others can upvote them; if someone asked already, upvote theirs.

## How it works

`tools/albw/recomp/` translates the game's ARM code (its `code.bin`, from your dump) into C++,
built into a library the program loads. `native/` runs it: the 3DS's operating system
services, the graphics chip (PICA200) on Vulkan or OpenGL, the DSP's audio, the touch screen
and buttons, all in the program, with no 3DS system files. The touch screen's draws are
recorded and drawn again over the top screen when they hold a menu, and the game's frames are
blended for the faster frame rates.

## Build

No dump is needed to build: the program holds nothing from the game. It needs CMake, Ninja,
GCC or Clang, SDL2, the Vulkan headers and loader, glslc (or glslangValidator), zstd, and
libpng with zlib. The version is `ALBW_NATIVE_VERSION` in `native/CMakeLists.txt`.

Online co-op's room codes need libdatachannel: `tools/build_netdeps.sh <folder>` builds it (pinned sources), and
`-DALBW_NETDEPS=<folder>` gives it to CMake. Without it, co-op connects by address only.

### Windows (MSYS2 UCRT64)

```sh
pacman -S --needed mingw-w64-ucrt-x86_64-{gcc,cmake,ninja,SDL2,zstd,libpng,vulkan-headers,vulkan-loader,shaderc}
cmake -S native -B build -G Ninja && cmake --build build -j 8
build/albs.exe                      # from the UCRT64 shell; its user folder is build/user
python tools/package/windows.py build    # -> dist/alinkbetweenscreens-<version>-windows-x64.zip
```

### Linux and the Steam Deck AppImage

```sh
sudo apt install cmake ninja-build g++ libsdl2-dev libvulkan-dev glslc libzstd-dev libpng-dev
cmake -S native -B build -G Ninja && cmake --build build
LINUXDEPLOY=<linuxdeploy AppImage> bash tools/package/appimage.sh build   # -> dist/alinkbetweenscreens-<version>-x86_64.AppImage
```

### Android

The Android SDK with NDK 27.3.13750724, and JDK 17 or newer:

```sh
cd native/android
./gradlew assembleRelease -Palbw.sdl2=<SDL 2 source> -Palbw.zstd=<zstd source> -Palbw.png=<libpng source>
```

`ALBW_ANDROID_KEYSTORE`, `ALBW_ANDROID_KEYSTORE_PASS` and `ALBW_ANDROID_KEY_ALIAS` sign it with your
key.

### Switch

devkitPro's devkitA64, libnx, switch-mesa, switch-sdl2, switch-libpng and switch-zstd, and the Vulkan SDK (its headers and `glslc`):

```sh
cmake -S native -B build-switch -G Ninja -DCMAKE_TOOLCHAIN_FILE=$DEVKITPRO/cmake/Switch.cmake -DCMAKE_BUILD_TYPE=Release
cmake --build build-switch
python tools/package/switch.py build-switch   # -> dist/alinkbetweenscreens-<version>-switch.zip
```

### The native code by hand

```sh
python tools/albw/recomp/build_module.py --dump <dump.cci> --user <user folder> [--cxx clang++]
```

It needs Python 3 with capstone, and a C++ compiler. The library goes into
`<user>/albw/recomp/`. It is code translated from the game: keep it for your own use.

## Credits

A Link Between Screens is built on [3DNewLand](https://github.com/gminustwo/3DNewLand) and
[msr2ds](https://github.com/gminustwo/msr2ds), the native *Super Mario 3D Land* and *Metroid:
Samus Returns* ports: their recompiler, 3DS runtime, renderer, launcher and menus. The randomizer
is the [A Link Between Worlds Randomizer](https://github.com/rickfay/z17-randomizer) by rickfay and
its contributors, built on Tocapa's original (GPL-2.0): a program of its own that the launcher
downloads from its releases, not part of A Link Between Screens. Problems with a seed's items or
logic are for its page; problems with running it here are for ours. Archipelago games are made and followed by
[randomsalience's add-on](https://github.com/randomsalience/albw-archipelago) and its client, also programs of their own. The controller rumble is by
[@AbstractMonkey](https://github.com/AbstractMonkey), from
[albw-native](https://github.com/spacestate1/albw-native)
([PR #49](https://github.com/spacestate1/albw-native/pull/49), MIT). Online co-op connects the players with
[libdatachannel](https://github.com/paullouisageneau/libdatachannel).

## License

`native/` is GPL-3.0-or-later (`native/LICENSE`); `src/` and `tools/` are GPL-2.0-or-later
(`license.txt`). Dear ImGui, AMD FidelityFX FSR 1 and albw-native's rumble
(`native/third_party/albw-native/LICENSE`) are MIT. *The Legend of Zelda: A Link Between Worlds*
belongs to Nintendo; this project contains none of it and is not affiliated with
Nintendo.
