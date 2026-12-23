A Link Between Screens - The Legend of Zelda: A Link Between Worlds on PC, on one screen, without an emulator
==========================================================

The game's code runs as native code that is built on your PC from your own copy of the
game. A small 3DS runtime of its own stands in for the console: no emulator is involved.
Nothing of the game comes with this program. The game runs on one screen: the 3DS's top
screen fills yours, and the touch screen's menus are drawn over it.

You need
--------
- A decrypted dump of The Legend of Zelda: A Link Between Worlds, the USA, European or Japanese
  release: a .3ds, .cci or .cxi file, or one compressed by Azahar (.zcci, .zcxi), which is read
  as it is. The European release plays in English, French, German, Italian or Spanish, the
  Japanese one in Japanese.
- A graphics card with Vulkan 1.3.
- About 1 GB of free space and an internet connection for the first build (it downloads
  the build tools: Zig, capstone and, on Windows, Python; about 105 MB).

First start
-----------
1. Windows: unpack the zip anywhere you can write to and start albs.exe.
   Linux / Steam Deck: make the AppImage executable and start it.
   macOS (Apple Silicon, macOS 13 or newer): unzip it and open alinkbetweenscreens.app. It is not
   notarized: the first time, choose "Open Anyway" in System Settings, Privacy & Security.
2. GAME tab, "Game file": choose your dump with Browse... or type its path.
3. "Build the native code". This takes a few minutes the first time, then it is done.
4. Play.

The same menu opens in the game with F1, or Back + Start on a controller. The launcher comes
back when the game closes.

albs-direct.exe, beside albs.exe, starts the game straight away, without the
launcher: use it for a desktop shortcut, Steam or a frontend. When the game cannot start yet
(no game file, or the native code needs building), it opens the launcher. On Linux the
launcher makes alinkbetweenscreens-direct.sh beside the AppImage once the native code is built.

Android
-------
The Android app (alinkbetweenscreens-<version>-android-arm64.apk: Android 10 or newer, a 64-bit
phone or handheld with Vulkan 1.3; a controller, or the touch controls drawn over the game,
on by default) cannot build the native code itself: the PC version builds it for the app.
1. On the PC, with your game file chosen: GAME tab, "Build for Android" (a few minutes).
2. Install the APK and start it once, so it makes its folder.
3. Connect the device to the PC over USB and open its storage. In
   Android/data/io.github.gminustwo.albw/files/user, put your game file, and copy the
   PC's user/albw/recomp-android folder into the user/albw folder there.
4. Start the app: the launcher finds both. Play.

Updates
-------
When a new version is out, the launcher's GAME tab says so when it starts. "Update now"
downloads it and replaces this program's files where they are (the same folder or the same
AppImage), then starts the new version. Your saves, settings, mods and the native code are
kept. "What's new" opens the release's page.

Your files
----------
Everything goes in the user folder ("Open the user folder" on the GAME tab): user\ beside
albs.exe, user/ beside the AppImage on Linux, ~/Library/Application Support/alinkbetweenscreens
on a Mac (or a user folder you make beside alinkbetweenscreens.app). It holds your saves
(native-save/savedata/: SaveCommon.bin and Save_0.bin to Save_2.bin), settings, logs, save states, the native code and its
build tools. To bring saves from a 3DS or an emulator, use "Import saves..." and choose the
folder they are in (a Checkpoint or JKSM backup, or the emulator's folder); your current
saves are kept in albw/save-backups.

Controls
--------
Controller (the face buttons by position, as on the 3DS; the CONTROLS tab rearranges them):
  Move: left stick or D-pad     Action (talk, lift, merge into walls): A     Sword: B
  Items (the game's X, Y): Y, X                    L, R (as the game uses them): LB, RB
  Items screen: RT              Gear screen: LT     Pause: Start
  The touch screen over the view (the map, its pins): Back to show it, Back or B to put it away
  Its pointer: right stick (with the map up, either stick); touch: L3 (with the map up, A)
  With the touch screen up: LB Gear, RB Items
  Settings: Back + Start        Save state: Back + RB     Load state: Back + LB
  Fast-forward: hold the right stick's click
Keyboard (change them in the menu's CONTROLS tab):
  Move WASD or the arrows       Action F            Sword Space         Items R, V
  L, R: Q, E                    Items screen Backspace                  Gear screen N
  The touch screen: M (M or Space puts it away), the mouse points and touches
  Pause Tab                     Settings F1         Save state F5, load state F8
  Fast-forward: hold G          Fullscreen F11
The picture fills 16:10, 21:9 and 32:9 screens with more of the world; the HUD keeps its
shape in the corners.

Licenses
--------
A Link Between Screens is free software under the GNU GPL version 3 or later (LICENSE-GPL-3.0.txt). The
parts from the emulator-based Samus Returns port it grew from are GPL 2.0 or later
(LICENSE-GPL-2.0.txt). zstd, which reads compressed game files, is BSD (LICENSE-zstd.txt).
shaderc, which compiles the game's vertex shaders for the graphics card, is Apache 2.0 (in
the Windows zip: LICENSE-shaderc.txt). Dear ImGui and AMD FidelityFX FSR 1 are MIT. The
system archives in sysdata/ (the Mii data, the bad word list, the font) are free
replacements, described in sysdata/README.md; the font's license is
sysdata/OFL-Montserrat.txt. The Linux AppImage also holds MHGU Recomp's second display code
(MIT, LICENSE-MHGU-Recomp.txt).
The Legend of Zelda: A Link Between Worlds belongs to Nintendo; this program contains none of it.
