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
- **Texture packs** in Azahar's format, and Henriko Magnifico's **ALBW 4K** pack a click away:
  the TEXTURES tab downloads its 4K or its 1080p version and puts it in place.
- Widescreen, 16:10 and ultrawide views, the whole view drawn (the game culls for it: no
  pop-in at the sides), the HUD kept at its shape in the corners or hidden; a camera zoom (pulled
  back to show more of the world, 0.7 by default and down to 0.5, or closer); past the edge of
  the overworld area you're in, the land of the areas around it is drawn (their terrain: no
  people or enemies), where the 3DS would never show it; a 4:3 mode;
  stereoscopic 3D (side by side), V-Sync, an FPS counter. The new game's opening nightmare is shown
  at 16:9 at most: its backdrop doesn't reach further.
- A launcher, a settings menu in the game's colors (F1, or Back + Start on a controller),
  controller rebinding, save states (Back + RB to save, Back + LB to load), fast-forward (held),
  cheats (invincible, infinite energy, max rupees), a log of every play session, in-game updates,
  save sync with your own save server.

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
   decrypted dump of **The Legend of Zelda: A Link Between Worlds**, the USA or the European
   release: a `.3ds`, `.cci`, `.cxi` or `.zcci` file. The launcher checks it and builds the
   native code (a few minutes, once).
4. Press **Play**. `albs-direct.exe`, which the launcher writes beside the
   program, starts the game without the launcher; so does **Skip the launcher**.

The European release plays in English, French, German, Italian or Spanish, the USA release in
English, French or Spanish: the launcher's **Language** (GAME tab). Both read the same saves, so
a file from one continues in the other; save states load only into the release that made them.
The Japanese release is not supported yet: the launcher says so when it sees it.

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
| Settings | Back + Start | F1 |
| Save state / load state | Back + RB / Back + LB | F5 / F8 |
| Fast-forward (held, up to 3x) | Right stick click | G |
| Fullscreen | | F11 |

The face buttons are yours to arrange on the CONTROLS tab: a diamond of the controller's four
buttons (its own symbols or letters), each set to the game's A (action; choosing in menus), B
(sword; going back), X or Y (items). The game's menus follow the same layout as play, so the
button that picks things up is the one that chooses. By default A is the bottom button (A, Cross)
and B the right one (B, Circle); **As on the 3DS** puts A on the right. The settings menu itself
always chooses with the bottom button (a Nintendo controller's right one). The game's own button
symbols follow the device and the bindings, in its text, on the action prompt and on the X and Y
badges of the map and Items screens, and the file delete prompt names its X, L and R the same way
(L1 and R1, LB and RB, or the keys): an Xbox controller's letters, a PlayStation controller's
symbols, or the keyboard's keys. With a texture pack the pack's font stays (the symbols are drawn
into it). Rebinding every control, the trigger press point, the stick's dead zone (5% by default)
and rumble are on the same tab. The controller rumbles (High by
default; Off, Low or Medium there) when Link is hit, falls or dies, with the camera's shakes,
hammer landings, spin attacks, dashes into walls, wall merging, portals, doors and item gets,
and, if you turn it on, with a heartbeat while the hearts run low.

## Settings

The settings menu (F1, Back + Start) has these tabs:

- **GAME**: volume, 3DS mode (from the next start), quick save and load, restart, quit. In the
  launcher: the game file, the native code, the language, saves import, updates.
- **DISPLAY**: video presets, fullscreen, widescreen, ultrawide, fill 16:10, 4:3 mode, camera zoom, HDR,
  stereoscopic 3D, FXAA, smooth texture packs, brightness, contrast and saturation, internal
  resolution, anisotropic filtering, upscaling, frame rate (60, 90, 120, 144), V-Sync, the FPS
  counter, the menu's size; for slower computers, power-saving waits, drawing only the 3DS's
  view and the graphics API (Vulkan or OpenGL).
- **HUD**: the HUD shown or hidden; where its pieces go, on a small picture of the view: the
  hearts and the energy gauge, the rupees, the equipped items (the touch screen's X and Y slots,
  with their buttons' symbols) and the game's counters, each at a corner, the middle of the top or
  bottom edge, or hidden (pieces in one place stack from the edge; the lower right stays the
  action prompt's); the hearts' size; the HUD within the middle 16:9 on ultrawide screens; the
  size of the touch-screen menus drawn over the game, how much the picture behind the file
  select's menus is darkened and how dark the card under the title's "Press A" is (menus in play
  leave the game as it is).
- **TEXTURES**: texture packs (in `user/mods/textures/`, the first listed wins), the ALBW 4K
  download (4K, 526 MB, or 1080p, 192 MB) into that folder, preloading (every pack texture loaded
  from the start, so none pops in; about 2 GB of memory for ALBW 4K). **Dump game textures** (off
  by default) saves every texture the game draws as you play (the game's own, for making packs) in
  `user/dump/textures/`.
- **CHEATS**: Invincible (Link takes no damage), Infinite energy (the purple gauge stays full),
  Max rupees (kept at 9999).
- **CONTROLS**, **MODS** and **REPORT** (your session logs, and the bug report form).

## Saves

Saves are in `user/native-save/savedata/` (the game's own files: `SaveCommon.bin` and
`Save_0.bin` to `Save_2.bin`). **Import saves...** in the launcher brings them from a 3DS
backup (Checkpoint, JKSM) or a 3DS emulator's folder (Azahar, Citra, Lime3DS); the saves it
replaces go to `user/albw/save-backups/` first. Save states are in `user/states/` and load only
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
  "A Link Between Screens 0.0.3". Newer versions may already fix it: the launcher offers updates.
- **Your game**: the USA or the European release (the log's `game:` line names it).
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

### The native code by hand

```sh
python tools/albw/recomp/build_module.py --dump <dump.cci> --user <user folder> [--cxx clang++]
```

It needs Python 3 with capstone, and a C++ compiler. The library goes into
`<user>/albw/recomp/`. It is code translated from the game: keep it for your own use.

## Credits

A Link Between Screens is built on [3DNewLand](https://github.com/gminustwo/3DNewLand) and
[msr2ds](https://github.com/gminustwo/msr2ds), the native *Super Mario 3D Land* and *Metroid:
Samus Returns* ports: their recompiler, 3DS runtime, renderer, launcher and menus. The ALBW 4K
texture pack the TEXTURES tab downloads is Henriko Magnifico's; it comes from their server and is
not part of A Link Between Screens. The controller rumble is by
[@AbstractMonkey](https://github.com/AbstractMonkey), from
[albw-native](https://github.com/spacestate1/albw-native)
([PR #49](https://github.com/spacestate1/albw-native/pull/49), MIT).

## License

`native/` is GPL-3.0-or-later (`native/LICENSE`); `src/` and `tools/` are GPL-2.0-or-later
(`license.txt`). Dear ImGui, AMD FidelityFX FSR 1 and albw-native's rumble
(`native/third_party/albw-native/LICENSE`) are MIT. *The Legend of Zelda: A Link
Between Worlds* belongs to Nintendo; this project contains none of it and is not affiliated with
Nintendo.
