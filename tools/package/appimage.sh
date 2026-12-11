#!/bin/bash
# Builds the Linux release on a Linux system (here: WSL Ubuntu 24.04): dist/alinkbetweenscreens-<version>-<arch>.AppImage, where
# <arch> is this system's (x86_64 or aarch64; build the aarch64 one on an AArch64 Linux system).
#   tools/package/appimage.sh [build folder] [SDL2 source folder] [zstd source folder]
# Needs: cmake, ninja, g++, the Vulkan headers and loader (libvulkan-dev), glslc or glslangValidator, libpng and zlib
# headers, and SDL2: the system's (libsdl2-dev), or built statically from a source folder (the second argument; the
# emulator-based build's externals/sdl2/SDL is one); zstd the same way (libzstd-dev, or the third argument: the
# emulator-based build's externals/zstd). LINUXDEPLOY: the linuxdeploy AppImage (it collects libpng and
# the others the program links; the system keeps glibc, the Vulkan loader, X11, Wayland and the sound servers).
# ALBW_JOBS: parallel compiles (default 8). The AppImage holds the program, recomp/ (the recompiler: the launcher
# builds the native code from the player's dump with it), recomplauncher.json (RecompLauncher's profile) and the
# licenses. No game code or data.
set -euo pipefail
root="$(cd "$(dirname "$0")/../.." && pwd)"
build="${1:-$HOME/alinkbetweenscreens-build}"
mkdir -p "$build" && build="$(cd "$build" && pwd)"   # (absolute: linuxdeploy runs from inside it)
sdl="${2:-}"
zstd="${3:-}"
jobs="${ALBW_JOBS:-8}"
arch="$(uname -m)"
case "$arch" in x86_64|aarch64) ;; *) echo "no AppImage for $arch (x86_64 or aarch64)" >&2; exit 1 ;; esac
linuxdeploy="${LINUXDEPLOY:-$HOME/samus-build/build/appimage-tools/linuxdeploy-$arch.AppImage}"
version="$(sed -n 's/^set(ALBW_NATIVE_VERSION "\([^"]*\)").*/\1/p' "$root/native/CMakeLists.txt" | tr -d '\r')"
[ -n "$version" ] || { echo "no ALBW_NATIVE_VERSION in native/CMakeLists.txt" >&2; exit 1; }
[ -x "$linuxdeploy" ] || { echo "no linuxdeploy at $linuxdeploy (set LINUXDEPLOY)" >&2; exit 1; }

cmake -S "$root/native" -B "$build" -G Ninja -DCMAKE_BUILD_TYPE=Release ${sdl:+-DALBW_SDL2_SOURCE="$sdl"} \
      ${zstd:+-DALBW_ZSTD_SOURCE="$zstd"}
ninja -C "$build" -j "$jobs" alinkbetweenscreens

appdir="$build/AppDir"
rm -rf "$appdir"
mkdir -p "$appdir/usr/bin" "$appdir/usr/share/alinkbetweenscreens" "$appdir/usr/share/applications" \
         "$appdir/usr/share/icons/hicolor/512x512/apps" "$appdir/usr/share/doc/alinkbetweenscreens"
cp "$build/alinkbetweenscreens" "$appdir/usr/bin/alinkbetweenscreens"
strip -s "$appdir/usr/bin/alinkbetweenscreens"
# the recompiler, where the launcher looks for it: usr/share/alinkbetweenscreens/recomp/tools/albw/recomp/build_module.py
grep -v '^#' "$root/tools/albw/recomp/bundle_files.txt" | tr -d '\r' | while read -r file; do
  [ -n "$file" ] || continue
  mkdir -p "$appdir/usr/share/alinkbetweenscreens/recomp/$(dirname "$file")"
  cp "$root/$file" "$appdir/usr/share/alinkbetweenscreens/recomp/$file"
done
# the open-source 3DS system archives (native/runtime/sysdata.c: sysdata/ beside the program) and their notes
mkdir -p "$appdir/usr/bin/sysdata"
for file in mii.app.romfs bad_word_list.app.romfs shared_font.app.romfs README.md OFL-Montserrat.txt; do
  cp "$root/externals/open_source_archives/$file" "$appdir/usr/bin/sysdata/$file"
done
# RecompLauncher's profile (its Easy Setup), at the AppDir's root, where it reads it from the AppImage
cp "$root/recomplauncher.json" "$appdir/recomplauncher.json"
cp "$root/tools/package/README.txt" "$appdir/usr/share/doc/alinkbetweenscreens/README.txt"
cp "$root/native/LICENSE" "$appdir/usr/share/doc/alinkbetweenscreens/LICENSE-GPL-3.0.txt"
cp "$root/license.txt" "$appdir/usr/share/doc/alinkbetweenscreens/LICENSE-GPL-2.0.txt"
cp "$root/externals/albw-imgui/LICENSE.txt" "$appdir/usr/share/doc/alinkbetweenscreens/LICENSE-Dear-ImGui.txt"
cp "$root/native/runtime/shaders/fsr/LICENSE-AMD-FidelityFX.txt" "$appdir/usr/share/doc/alinkbetweenscreens/"
cp "$root/native/runtime/drm_lease/LICENSE-MHGU-Recomp.txt" "$appdir/usr/share/doc/alinkbetweenscreens/"   # the leased second display, MIT
if [ -n "$zstd" ]; then cp "$zstd/LICENSE" "$appdir/usr/share/doc/alinkbetweenscreens/LICENSE-zstd.txt"   # zstd, BSD
elif [ -f /usr/share/doc/libzstd1/copyright ]; then cp /usr/share/doc/libzstd1/copyright "$appdir/usr/share/doc/alinkbetweenscreens/LICENSE-zstd.txt"; fi
cp "$root/tools/package/alinkbetweenscreens.png" "$appdir/usr/share/icons/hicolor/512x512/apps/alinkbetweenscreens.png"
cat > "$appdir/usr/share/applications/alinkbetweenscreens.desktop" <<EOF
[Desktop Entry]
Type=Application
Name=A Link Between Screens
Comment=A Link Between Screens $version: A Link Between Worlds' code built from your own dump, on one screen, without an emulator
Exec=alinkbetweenscreens
Icon=alinkbetweenscreens
Categories=Game;
Terminal=false
EOF

mkdir -p "$root/dist"
export APPIMAGE_EXTRACT_AND_RUN=1 OUTPUT="$root/dist/alinkbetweenscreens-$version-$arch.AppImage"
rm -f "$OUTPUT"
(cd "$build" && "$linuxdeploy" --appdir "$appdir" --executable "$appdir/usr/bin/alinkbetweenscreens" \
  --desktop-file "$appdir/usr/share/applications/alinkbetweenscreens.desktop" \
  --icon-file "$appdir/usr/share/icons/hicolor/512x512/apps/alinkbetweenscreens.png" \
  --exclude-library "libvulkan.so*" --output appimage)   # the system's Vulkan loader finds its own drivers
ls -la "$OUTPUT"
