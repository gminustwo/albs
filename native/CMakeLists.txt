# alinkbetweenscreens: Super Mario 3D Land on a Woohoo! Flight School-style runtime (no emulator). The game's code is the module
# the launcher builds from the player's dump (tools/albw/recomp/build_module.py); this program contains none of it.
#   cmake -S native -B build-native -G Ninja && cmake --build build-native
# Compilers: GCC or Clang (MinGW-w64 on Windows). Needs SDL2, Vulkan headers and loader, glslc.
cmake_minimum_required(VERSION 3.16)
project(albw_native C CXX)
set(ALBW_NATIVE_VERSION "0.1.2e")   # the launcher shows it; the native code's module.json records it
# Where the launcher looks for newer releases (GitHub owner/repository; its releases must be public): their packages,
# as tools/package names them, update the installation in place (launcher.cpp). A plain variable, not a cache entry: a build
# folder configured under the project's first name kept that one, and the Windows releases through 0.0.3 asked GitHub for
# the releases of gminustwo/aLinkBetweenScreens (404): no update was ever offered there, and the report links led nowhere.
set(ALBW_UPDATE_REPO "gminustwo/albs")
# Discord Rich Presence (runtime/albw/discord.cpp): the project's application on Discord's developer portal (empty: none),
# and its server's invite (the Join the Discord buttons of the launcher's GAME tab and the game's menu). Both are plain
# variables, not cache entries, so a build folder configured before they were set (with "") still gets them.
set(ALBW_DISCORD_APP_ID "1581418773766873243")
set(ALBW_DISCORD_INVITE "https://discord.gg/BYpJfTREwv")
# Bug reports from the launcher (launcher.cpp, the bug reports section): the client ID of the project's GitHub App the
# player signs in to (GitHub's device sign-in; it opens issues on ALBW_UPDATE_REPO and makes the log's gist). Empty: the
# REPORT tab opens the repository's bug report form instead.
set(ALBW_REPORT_CLIENT_ID "" CACHE STRING "GitHub App client ID for the launcher's bug reports (empty: the web form)")
set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 20)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()
# Paths in the builder's home folder stay out of the program: a dependency built from source there names its files in
# its assert messages (SDL's did: the AppImages through 2.2.0's first build held /home/<name>/.../SDL/src/...). Linux and
# macOS; Windows and Android builds take their dependencies from elsewhere.
if(NOT CMAKE_HOST_WIN32 AND NOT "$ENV{HOME}" STREQUAL "" AND NOT "$ENV{HOME}" STREQUAL "/" AND CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
  add_compile_options("-ffile-prefix-map=$ENV{HOME}=~")
endif()

set(ALBW_AOT_DIR ${CMAKE_CURRENT_SOURCE_DIR}/../src/core/arm/albw_aot)
# The module is accepted only when it was compiled against the same aot_runtime.h (as src/core/CMakeLists.txt checks).
file(READ ${ALBW_AOT_DIR}/aot_runtime.h ALBW_AOT_RUNTIME_TEXT)
string(REPLACE "\r" "" ALBW_AOT_RUNTIME_TEXT "${ALBW_AOT_RUNTIME_TEXT}")
# On AArch64 (the Android app) aot_runtime.h's SSE intrinsics are a64/albw_sse_a64.h's: that header is part of the
# runtime the native code must match, as build_module.py --target android-arm64 hashes it.
set(ALBW_A64 OFF)
if (CMAKE_SYSTEM_PROCESSOR MATCHES "^(aarch64|arm64|ARM64)$")
    set(ALBW_A64 ON)
    file(READ ${ALBW_AOT_DIR}/a64/albw_sse_a64.h ALBW_A64_TEXT)
    string(REPLACE "\r" "" ALBW_A64_TEXT "${ALBW_A64_TEXT}")
    string(APPEND ALBW_AOT_RUNTIME_TEXT "${ALBW_A64_TEXT}")
endif()
string(SHA256 ALBW_AOT_RUNTIME_SHA256 "${ALBW_AOT_RUNTIME_TEXT}")
if (CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)   # inside the main build, src/core already depends on it
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${ALBW_AOT_DIR}/aot_runtime.h)
endif()

find_package(Threads REQUIRED)
# The Switch (homebrew, an .nro run by Atmosphere's homebrew loader; devkitPro's Switch.cmake): no Vulkan there, so the
# renderer is OpenGL (Mesa, through SDL 2's EGL); the Vulkan code still compiles against the headers alone, its functions
# loaded at run time as on Android (none are found). ALBW_VULKAN_HEADERS: a folder holding vulkan/vulkan.h (the Vulkan SDK's
# Include).
if (NINTENDO_SWITCH)
    set(CMAKE_DL_LIBS "")   # (dlopen and dlsym are nx.c's)
    set(ALBW_VULKAN_HEADERS "$ENV{VULKAN_SDK}/Include" CACHE PATH "The Vulkan headers for the Switch build (a folder holding vulkan/vulkan.h)")
    if (NOT EXISTS ${ALBW_VULKAN_HEADERS}/vulkan/vulkan.h)
        message(FATAL_ERROR "alinkbetweenscreens: the Switch build needs the Vulkan headers: ALBW_VULKAN_HEADERS (${ALBW_VULKAN_HEADERS})")
    endif()
    add_library(Vulkan::Headers INTERFACE IMPORTED)
    set_target_properties(Vulkan::Headers PROPERTIES INTERFACE_INCLUDE_DIRECTORIES ${ALBW_VULKAN_HEADERS})
    add_library(Vulkan::Vulkan ALIAS Vulkan::Headers)
else()
    find_package(Vulkan REQUIRED)
endif()
# Windows (MinGW): vulkan-1.dll delay-loaded, loaded at the first Vulkan call instead of when the program starts. A PC
# whose graphics have no Vulkan driver often has no vulkan-1.dll at all (Intel HD 4600, #57), and Windows then refused to
# start the program ("vulkan-1.dll was not found") before it could present with OpenGL. Without the DLL, SDL makes no
# Vulkan window and vk_open returns before any Vulkan call (video.c). The delay-load import library is made from the
# Vulkan import library's functions (dlltool; __delayLoadHelper2 is MinGW's libdelayimp). Elsewhere, linked as usual.
set(ALBW_VULKAN_LIB Vulkan::Vulkan)
if (WIN32 AND MINGW)
    execute_process(COMMAND ${CMAKE_NM} -g ${Vulkan_LIBRARY} OUTPUT_VARIABLE ALBW_VK_NM RESULT_VARIABLE ALBW_VK_R)
    string(REGEX MATCHALL "[ \t]T[ \t]vk[A-Za-z0-9_]+" ALBW_VK_SYMS "${ALBW_VK_NM}")
    if (ALBW_VK_R OR NOT ALBW_VK_SYMS)
        message(FATAL_ERROR "alinkbetweenscreens: no Vulkan functions listed in ${Vulkan_LIBRARY} (${CMAKE_NM})")
    endif()
    list(TRANSFORM ALBW_VK_SYMS REPLACE "^[ \t]T[ \t]" "")
    list(REMOVE_DUPLICATES ALBW_VK_SYMS)
    list(JOIN ALBW_VK_SYMS "\n" ALBW_VK_DEF)
    file(WRITE ${CMAKE_CURRENT_BINARY_DIR}/vulkan-1.def "LIBRARY vulkan-1.dll\nEXPORTS\n${ALBW_VK_DEF}\n")
    execute_process(COMMAND ${CMAKE_DLLTOOL} --input-def vulkan-1.def --dllname vulkan-1.dll --output-delaylib libvulkan-1-delay.a
                    WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR} RESULT_VARIABLE ALBW_VK_R)
    if (ALBW_VK_R)
        message(FATAL_ERROR "alinkbetweenscreens: ${CMAKE_DLLTOOL} could not make vulkan-1.dll's delay-load library")
    endif()
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${Vulkan_LIBRARY})
    add_library(albw_vulkan_delay INTERFACE)
    target_link_libraries(albw_vulkan_delay INTERFACE Vulkan::Headers ${CMAKE_CURRENT_BINARY_DIR}/libvulkan-1-delay.a delayimp)
    set(ALBW_VULKAN_LIB albw_vulkan_delay)
endif()
# The Android app: Vulkan through volk (externals/volk), every Vulkan function a pointer loaded at run time (runtime/vk_load.c),
# from the system's libvulkan.so or from a GPU driver the player installed (libadrenotools, below). Elsewhere linked as above;
# -DALBW_VOLK=ON takes the Android app's way on a PC (a check of it where the game can be run).
if (ANDROID OR NINTENDO_SWITCH)
    set(ALBW_VOLK_DEFAULT ON)
else()
    set(ALBW_VOLK_DEFAULT OFF)
endif()
option(ALBW_VOLK "Vulkan's functions loaded at run time (volk), not linked" ${ALBW_VOLK_DEFAULT})
if (ALBW_VOLK)
    set(ALBW_VULKAN_LIB Vulkan::Headers)
endif()
# SDL2 built from a source folder (static: nothing to ship), e.g. for an AppImage on a system without SDL2's headers
set(ALBW_SDL2_SOURCE "" CACHE PATH "Build SDL2 statically from this source folder instead of using the system's")
if (ANDROID AND NOT ALBW_SDL2_SOURCE)
    message(FATAL_ERROR "alinkbetweenscreens: the Android app needs ALBW_SDL2_SOURCE (SDL 2's source; its Java side is the app's)")
endif()
if (ALBW_SDL2_SOURCE AND ANDROID AND NOT TARGET SDL2::SDL2)
    # Android: libSDL2.so beside the program's libmain.so, as SDL's Java side (SDLActivity) loads them
    set(SDL_SHARED ON CACHE BOOL "" FORCE)
    set(SDL_STATIC OFF CACHE BOOL "" FORCE)
    set(SDL_TEST OFF CACHE BOOL "" FORCE)
    set(SDL2_DISABLE_SDL2MAIN ON CACHE BOOL "" FORCE)
    add_subdirectory(${ALBW_SDL2_SOURCE} ${CMAKE_CURRENT_BINARY_DIR}/sdl2 EXCLUDE_FROM_ALL)
    add_library(SDL2::SDL2 ALIAS SDL2)
elseif (ALBW_SDL2_SOURCE AND NOT TARGET SDL2::SDL2)
    set(SDL_SHARED OFF CACHE BOOL "" FORCE)
    set(SDL_STATIC ON CACHE BOOL "" FORCE)
    set(SDL_TEST OFF CACHE BOOL "" FORCE)
    set(SDL2_DISABLE_SDL2MAIN ON CACHE BOOL "" FORCE)
    set(SDL_STATIC_PIC ON CACHE BOOL "" FORCE)
    add_subdirectory(${ALBW_SDL2_SOURCE} ${CMAKE_CURRENT_BINARY_DIR}/sdl2 EXCLUDE_FROM_ALL)
    add_library(SDL2::SDL2 ALIAS SDL2-static)
endif()
if (NINTENDO_SWITCH AND NOT TARGET SDL2::SDL2)
    # devkitPro's SDL 2 (switch-sdl2), with Mesa's EGL and OpenGL for its windows
    add_library(SDL2::SDL2 INTERFACE IMPORTED)
    set_target_properties(SDL2::SDL2 PROPERTIES
        INTERFACE_INCLUDE_DIRECTORIES ${DEVKITPRO}/portlibs/switch/include/SDL2
        INTERFACE_LINK_LIBRARIES "${DEVKITPRO}/portlibs/switch/lib/libSDL2.a;${DEVKITPRO}/portlibs/switch/lib/libEGL.a;${DEVKITPRO}/portlibs/switch/lib/libglapi.a;${DEVKITPRO}/portlibs/switch/lib/libdrm_nouveau.a;stdc++")
endif()
if (NOT TARGET SDL2::SDL2)   # inside the main build the system SDL2 may already be found
    find_package(SDL2 REQUIRED)
endif()
if (ANDROID AND NOT GLSLC)   # the Android app: the NDK's own (shader-tools/<host>/glslc)
    file(GLOB ALBW_NDK_GLSLC ${ANDROID_NDK}/shader-tools/*/glslc ${ANDROID_NDK}/shader-tools/*/glslc.exe)
    if (ALBW_NDK_GLSLC)
        list(GET ALBW_NDK_GLSLC 0 ALBW_NDK_GLSLC)
        set(GLSLC ${ALBW_NDK_GLSLC} CACHE FILEPATH "glslc")
    endif()
endif()
find_program(GLSLC glslc)
if (NOT GLSLC)
    # glslangValidator instead (Linux build environments often have only glslang-tools): SPIR-V, then the same C
    # initializer glslc -mfmt=c writes (cmake/spv2inc.cmake)
    find_program(GLSLANG glslangValidator REQUIRED)
endif()

set(SH ${CMAKE_CURRENT_SOURCE_DIR}/runtime/shaders)
set(SHO ${CMAKE_CURRENT_BINARY_DIR}/shaders)
# out: the .inc name; src: the shader; env: the Vulkan version it is for (vulkan1.3, vulkan1.1); extra: defines
function(albw_shader out src env)
  if (GLSLC)
    add_custom_command(OUTPUT ${SHO}/${out}
      COMMAND ${CMAKE_COMMAND} -E make_directory ${SHO}
      COMMAND ${GLSLC} --target-env=${env} -O ${ARGN} -mfmt=c -o ${SHO}/${out} ${SH}/${src}
      DEPENDS ${SH}/${src} ${SH}/fsr/ffx_a.h ${SH}/fsr/ffx_fsr1.h)
  else()
    add_custom_command(OUTPUT ${SHO}/${out}
      COMMAND ${CMAKE_COMMAND} -E make_directory ${SHO}
      COMMAND ${GLSLANG} -V --target-env ${env} ${ARGN} -o ${SHO}/${out}.spv ${SH}/${src}
      COMMAND ${CMAKE_COMMAND} -DIN=${SHO}/${out}.spv -DOUT=${SHO}/${out} -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/spv2inc.cmake
      DEPENDS ${SH}/${src} ${SH}/fsr/ffx_a.h ${SH}/fsr/ffx_fsr1.h ${CMAKE_CURRENT_SOURCE_DIR}/cmake/spv2inc.cmake)
  endif()
endfunction()
# The PICA renderer's shaders twice: for Vulkan 1.3 (SPIR-V 1.6; pica.frag's discard becomes a demote to helper
# invocation) and for the Vulkan 1.1 mode (SPIR-V 1.3, *.11.inc; runtime/vk_rp.h). The presenter's are the same for both
# (SPIR-V 1.3: they use nothing newer).
# On Macs pica.frag's generic pipeline makes its selections with selects (pica.frag GENERIC_SELECTS: Apple's GPUs ran it
# about 13 times as long as a specialized pipeline); elsewhere its SPIR-V is as before.
if (APPLE)
  set(ALBW_FRAG_DEFS -DGENERIC_SELECTS)
else()
  set(ALBW_FRAG_DEFS "")
endif()
foreach(sh pica.vert pica_vs.vert)
  albw_shader(${sh}.inc ${sh} vulkan1.3)
  albw_shader(${sh}.11.inc ${sh} vulkan1.1)
endforeach()
albw_shader(pica.frag.inc pica.frag vulkan1.3 ${ALBW_FRAG_DEFS})
albw_shader(pica.frag.11.inc pica.frag vulkan1.1 ${ALBW_FRAG_DEFS})
albw_shader(pica_nd.frag.inc pica.frag vulkan1.3 -DNO_FRAG_DEPTH ${ALBW_FRAG_DEFS})
albw_shader(pica_nd.frag.11.inc pica.frag vulkan1.1 -DNO_FRAG_DEPTH ${ALBW_FRAG_DEFS})
albw_shader(pica_simple.frag.inc pica_simple.frag vulkan1.1)   # PWR_VK_DBG=simplefs (a GPU cost test), for both modes
foreach(sh present.vert present.frag fsr_easu.frag fsr_rcas.frag albw.vert albw.frag hdr.frag)
  albw_shader(${sh}.inc ${sh} vulkan1.1)
endforeach()

# OpenGL 3.3 (runtime/video_gl.c, pica_gl.c, gl_load.c): presentation and the PICA renderer where Vulkan has no 1.3 device
# (--renderer=auto, or opengl), with the shaders as GLSL text (cmake/glsl2inc.cmake) the driver compiles. Windows and Linux.
if (WIN32 OR NINTENDO_SWITCH OR (UNIX AND NOT APPLE AND NOT ANDROID))
    set(ALBW_OPENGL_DEFAULT ON)
else()
    set(ALBW_OPENGL_DEFAULT OFF)
endif()
option(ALBW_OPENGL "OpenGL presentation as well as Vulkan's" ${ALBW_OPENGL_DEFAULT})
set(ALBW_GL_SOURCES "")
if (ALBW_OPENGL)
    foreach(sh present.vert present.frag albw.vert albw.frag fsr_easu.frag fsr_rcas.frag pica.vert pica.frag pica_vs.vert)
        add_custom_command(OUTPUT ${SHO}/${sh}.glsl.inc
          COMMAND ${CMAKE_COMMAND} -E make_directory ${SHO}
          COMMAND ${CMAKE_COMMAND} -DIN=${SH}/${sh} -DOUT=${SHO}/${sh}.glsl.inc -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/glsl2inc.cmake
          DEPENDS ${SH}/${sh} ${SH}/fsr/ffx_a.h ${SH}/fsr/ffx_fsr1.h ${CMAKE_CURRENT_SOURCE_DIR}/cmake/glsl2inc.cmake)
        list(APPEND ALBW_GL_SOURCES ${SHO}/${sh}.glsl.inc)
    endforeach()
    list(APPEND ALBW_GL_SOURCES runtime/video_gl.c runtime/gl_load.c runtime/pica_gl.c)
endif()

set(ALBW_NATIVE_SOURCES
  runtime/main.c runtime/frame_interp.c runtime/kernel.c runtime/services.c runtime/sysdata.c runtime/fs.c runtime/dump.c runtime/gsp.c runtime/pica.c runtime/video.c
  runtime/dsp.c runtime/pica_sw.c runtime/input.c runtime/pica_vk.c runtime/pica_vsgen.c runtime/runtime.c
  runtime/stubs.c runtime/interp.c runtime/interp_full.c runtime/dispatch.cpp runtime/state.c runtime/state_saves.cpp runtime/vk_push.c runtime/vk_rp.c runtime/vk_diag.c
  runtime/log.c runtime/release.c runtime/soc.c runtime/steam_pads.c runtime/steam_controller.c
  runtime/albw/settings.cpp runtime/albw/patches.cpp runtime/albw/gx_trace.cpp runtime/albw/sound_fixes.cpp runtime/albw/screen.cpp runtime/albw/font_glyphs.cpp runtime/albw/cheats.cpp runtime/albw/camera_fov.cpp runtime/albw/draw_lists.cpp runtime/albw/glyphs.cpp runtime/albw/rumble_glue.cpp runtime/albw/touch_controls.cpp runtime/albw/neighbours.cpp runtime/albw/tunic_colors.cpp
  runtime/albw/coop.cpp runtime/albw/coop_share.cpp runtime/albw/coop_foes.cpp runtime/albw/coop_objects.cpp runtime/albw/archipelago.cpp runtime/coop_net.cpp runtime/netrelay.cpp
  third_party/albw-native/rumble.c third_party/albw-native/rumble_hooks.c third_party/albw-native/bch.c third_party/albw-native/texture_size.c
  runtime/albw/textures.cpp ${CMAKE_CURRENT_SOURCE_DIR}/../src/common/cityhash.cpp
  runtime/albw/ini.cpp runtime/albw/user_move.cpp runtime/albw/mods.cpp runtime/albw/patch.cpp runtime/albw/layered_fs.cpp runtime/albw/overlay_host.cpp
  runtime/albw/music.cpp runtime/albw/music_decoders.c
  runtime/albw/launcher.cpp runtime/albw/discord.cpp
  runtime/albw/save_sync.cpp runtime/recomp_saves/recomp_saves_client.cpp runtime/recomp_saves/recomp_saves_sync.cpp
  ${CMAKE_CURRENT_SOURCE_DIR}/../src/albw/overlay.cpp
  ${SHO}/pica.vert.inc ${SHO}/pica_vs.vert.inc ${SHO}/pica.frag.inc
  ${SHO}/present.vert.inc ${SHO}/present.frag.inc
  ${SHO}/fsr_easu.frag.inc ${SHO}/fsr_rcas.frag.inc ${SHO}/pica_nd.frag.inc ${SHO}/albw.vert.inc ${SHO}/albw.frag.inc
  ${SHO}/hdr.frag.inc ${SHO}/pica.vert.11.inc ${SHO}/pica_vs.vert.11.inc ${SHO}/pica.frag.11.inc ${SHO}/pica_nd.frag.11.inc ${SHO}/pica_simple.frag.inc
  ${ALBW_GL_SOURCES})
if (ANDROID)
    # The Android app (native/android): this program as libmain.so, which SDL's Java side loads and runs (SDL_main);
    # runtime/android.c is what it asks of the app's Java side (AlbwActivity)
    add_library(alinkbetweenscreens SHARED ${ALBW_NATIVE_SOURCES} runtime/android.c)
    set_target_properties(alinkbetweenscreens PROPERTIES OUTPUT_NAME main)
    target_link_libraries(alinkbetweenscreens PRIVATE android log)
    # The guest's floating point as the 3DS computes it: no fused multiply-adds (AArch64 compilers fuse by default)
    target_compile_options(alinkbetweenscreens PRIVATE -ffp-contract=off)
    if (ANDROID)   # the program's own functions and variables without a table lookup each (its library, the game's code, still finds them)
        target_link_options(alinkbetweenscreens PRIVATE "LINKER:-Bsymbolic")
    endif()
elseif (NINTENDO_SWITCH)
    # The Switch: alinkbetweenscreens.nro, which Atmosphere's homebrew menu starts (runtime/nx.c: the user folder beside it,
    # the native code built on a PC for Android loaded as it is, the start again with other arguments for Play)
    add_executable(alinkbetweenscreens ${ALBW_NATIVE_SOURCES} runtime/nx.c)
    target_compile_options(alinkbetweenscreens PRIVATE -ffp-contract=off)
    # every thread may run on each of the program's cores (nx.c __wrap_pthread_create)
    # (--wrap=rename: over a file that is there, which the Switch's own refuses: nx.c __wrap_rename)
    target_link_options(alinkbetweenscreens PRIVATE "LINKER:--wrap=pthread_create" "LINKER:--wrap=rename" "LINKER:--wrap=fchmod" "LINKER:--wrap=chmod")
    # OpenGL contexts that share their objects: devkitPro's EGL drops eglCreateContext's share_context (nx.c)
    target_link_options(alinkbetweenscreens PRIVATE "LINKER:--wrap=st_create_context")
    # its RomFS: the open-source 3DS system data (externals/open_source_archives), romfs:/sysdata/ (SDL's base path)
    foreach(f mii.app.romfs bad_word_list.app.romfs shared_font.app.romfs)
        configure_file(${CMAKE_CURRENT_SOURCE_DIR}/../externals/open_source_archives/${f} ${CMAKE_BINARY_DIR}/romfs/sysdata/${f} COPYONLY)
    endforeach()
    nx_generate_nacp(OUTPUT alinkbetweenscreens.nacp NAME "A Link Between Screens" AUTHOR "gminustwo" VERSION "${ALBW_NATIVE_VERSION}")
    nx_create_nro(alinkbetweenscreens NACP alinkbetweenscreens.nacp ROMFS ${CMAKE_BINARY_DIR}/romfs)
else()
    add_executable(alinkbetweenscreens ${ALBW_NATIVE_SOURCES})
    # The open-source 3DS system data (externals/open_source_archives: the Mii data, the bad word list, the system font)
    # in sysdata/ beside the program, where the packages put them (sysdata.c looks there after the player's user/sysdata/)
    foreach(f mii.app.romfs bad_word_list.app.romfs shared_font.app.romfs)
        configure_file(${CMAKE_CURRENT_SOURCE_DIR}/../externals/open_source_archives/${f} ${CMAKE_BINARY_DIR}/sysdata/${f} COPYONLY)
    endforeach()
    if (ALBW_A64 AND CMAKE_SYSTEM_NAME STREQUAL "Linux")
        # AArch64 Linux: the guest's floating point without fused multiply-adds, as on Android
        target_compile_options(alinkbetweenscreens PRIVATE -ffp-contract=off)
    endif()
endif()
if (ALBW_VOLK)
    # Every source sees volk's function pointers in place of the Vulkan library's functions (a later vulkan.h adds
    # nothing); vk_load.c loads them, and Vulkan 1.3's from the device under their extensions' names where needed
    set(ALBW_VOLK_DIR ${CMAKE_CURRENT_SOURCE_DIR}/../externals/volk)
    target_sources(alinkbetweenscreens PRIVATE ${ALBW_VOLK_DIR}/volk.c runtime/vk_load.c)
    target_include_directories(alinkbetweenscreens PRIVATE ${ALBW_VOLK_DIR})
    target_compile_definitions(alinkbetweenscreens PRIVATE ALBW_VOLK VK_NO_PROTOTYPES ALBW_VK13_FROM_DEVICE)
    target_compile_options(alinkbetweenscreens PRIVATE "$<$<COMPILE_LANGUAGE:C,CXX>:SHELL:-include ${ALBW_VOLK_DIR}/volk.h>")
elseif (ANDROID OR WIN32)
    # Vulkan 1.3's functions from the device, not the Vulkan library (runtime/vk13_load.c): Android's has none of them,
    # and Windows' may be older than 1.3, where the program must still start (and render on the CPU)
    target_sources(alinkbetweenscreens PRIVATE runtime/vk13_load.c)
    target_compile_definitions(alinkbetweenscreens PRIVATE ALBW_VK13_FROM_DEVICE)
endif()
if (ANDROID)
    # libadrenotools (externals/libadrenotools, BSD 2-Clause): a GPU driver the player installed (an Adreno driver package,
    # as Azahar and Eden take them: Mesa's Turnip and the like) loaded in place of the phone's own. Its loader is a library
    # of its own, which vk_load.c opens only for such a driver: liblinkernsbypass, inside it, patches the system's linker
    # as it loads. Its two hooks keep the names it opens them by (libhook_impl.so, libmain_hook.so), beside libmain.so
    # in the app's native library folder (the app is packaged with its libraries unpacked: native/android/app).
    set(ALBW_ADRENOTOOLS_DIR ${CMAKE_CURRENT_SOURCE_DIR}/../externals/libadrenotools)
    add_library(albw_linkernsbypass STATIC ${ALBW_ADRENOTOOLS_DIR}/lib/linkernsbypass/android_linker_ns.cpp
                ${ALBW_ADRENOTOOLS_DIR}/lib/linkernsbypass/elf_soname_patcher.cpp)
    set_target_properties(albw_linkernsbypass PROPERTIES POSITION_INDEPENDENT_CODE ON)
    target_include_directories(albw_linkernsbypass PUBLIC ${ALBW_ADRENOTOOLS_DIR}/lib/linkernsbypass)
    target_link_libraries(albw_linkernsbypass PUBLIC android dl log)
    add_library(albw_adrenotools SHARED ${ALBW_ADRENOTOOLS_DIR}/src/driver.cpp)
    target_include_directories(albw_adrenotools PRIVATE ${ALBW_ADRENOTOOLS_DIR}/include)
    target_link_libraries(albw_adrenotools PRIVATE albw_linkernsbypass)
    # (their static C++ runtime and liblinkernsbypass kept to themselves: only their own functions are seen)
    target_link_options(albw_adrenotools PRIVATE "LINKER:--exclude-libs,ALL")
    add_library(albw_hook_impl SHARED ${ALBW_ADRENOTOOLS_DIR}/src/hook/hook_impl.cpp)
    set_target_properties(albw_hook_impl PROPERTIES OUTPUT_NAME hook_impl CXX_VISIBILITY_PRESET hidden)
    target_include_directories(albw_hook_impl PRIVATE ${ALBW_ADRENOTOOLS_DIR}/include)
    target_link_libraries(albw_hook_impl PRIVATE albw_linkernsbypass)
    target_link_options(albw_hook_impl PRIVATE "LINKER:--exclude-libs,ALL")
    add_library(albw_main_hook SHARED ${ALBW_ADRENOTOOLS_DIR}/src/hook/main_hook.c)
    set_target_properties(albw_main_hook PROPERTIES OUTPUT_NAME main_hook)
    target_link_options(albw_main_hook PRIVATE "LINKER:-z,global")
    target_link_libraries(albw_main_hook PRIVATE albw_hook_impl)
    add_dependencies(alinkbetweenscreens albw_adrenotools albw_hook_impl albw_main_hook)
endif()
if (ALBW_A64)
    target_include_directories(alinkbetweenscreens BEFORE PRIVATE ${ALBW_AOT_DIR}/a64)   # <emmintrin.h>, <xmmintrin.h>
endif()
# Samus Returns' features share src/albw's headers with the emulator-based build (albw/compat: the types they use).
target_include_directories(alinkbetweenscreens PRIVATE runtime/albw/compat runtime ${SHO} ${ALBW_AOT_DIR}
                           ${CMAKE_CURRENT_SOURCE_DIR}/../src)
# The music mods' decoders (runtime/albw/music.cpp; externals/audio-decoders, unmodified: their warnings left out)
target_include_directories(alinkbetweenscreens PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../externals/audio-decoders)
set_source_files_properties(runtime/albw/music_decoders.c PROPERTIES COMPILE_OPTIONS "-w")
target_compile_definitions(alinkbetweenscreens PRIVATE _FILE_OFFSET_BITS=64 ALBW_AOT_RUNTIME_SHA256="${ALBW_AOT_RUNTIME_SHA256}" ALBW_NATIVE
                           ALBW_NATIVE_VERSION="${ALBW_NATIVE_VERSION}" ALBW_UPDATE_REPO="${ALBW_UPDATE_REPO}")
# Only the two files that use them, so changing an ID rebuilds those two and not the whole game
set_source_files_properties(runtime/albw/launcher.cpp runtime/albw/discord.cpp PROPERTIES COMPILE_DEFINITIONS
                            "ALBW_DISCORD_APP_ID=\"${ALBW_DISCORD_APP_ID}\";ALBW_DISCORD_INVITE=\"${ALBW_DISCORD_INVITE}\";ALBW_REPORT_CLIENT_ID=\"${ALBW_REPORT_CLIENT_ID}\"")
# The log's first line names the build's commit and date (runtime/log.c): build_info.h, brought up to date before each build
add_custom_target(albw-build-info
    COMMAND ${CMAKE_COMMAND} -DSRC=${CMAKE_CURRENT_SOURCE_DIR}/.. -DOUT=${CMAKE_CURRENT_BINARY_DIR}/build_info.h
            -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/build_info.cmake
    BYPRODUCTS ${CMAKE_CURRENT_BINARY_DIR}/build_info.h VERBATIM)
add_dependencies(alinkbetweenscreens albw-build-info)
target_include_directories(alinkbetweenscreens PRIVATE ${CMAKE_CURRENT_BINARY_DIR})
# Saved vertex shaders (pwr_shaders.bin) stay valid while their generator is the same: its source's hash, not the build time
file(READ ${CMAKE_CURRENT_SOURCE_DIR}/runtime/pica_vsgen.c ALBW_VSGEN_TEXT)
string(REPLACE "\r" "" ALBW_VSGEN_TEXT "${ALBW_VSGEN_TEXT}")
string(SHA256 ALBW_VSGEN_SHA256 "${ALBW_VSGEN_TEXT}")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/runtime/pica_vsgen.c)
set_source_files_properties(runtime/pica_vsgen.c PROPERTIES COMPILE_DEFINITIONS ALBW_VSGEN_SHA256="${ALBW_VSGEN_SHA256}")
# The settings overlay is the emulator-based build's (src/albw/overlay.cpp) on Dear ImGui (externals/albw-imgui, unmodified
# upstream, MIT), its Vulkan functions loaded at run time as there.
set(ALBW_IMGUI_DIR ${CMAKE_CURRENT_SOURCE_DIR}/../externals/albw-imgui)
add_library(albw_native_imgui STATIC ${ALBW_IMGUI_DIR}/imgui.cpp ${ALBW_IMGUI_DIR}/imgui_draw.cpp ${ALBW_IMGUI_DIR}/imgui_tables.cpp
            ${ALBW_IMGUI_DIR}/imgui_widgets.cpp ${ALBW_IMGUI_DIR}/backends/imgui_impl_vulkan.cpp)
target_include_directories(albw_native_imgui SYSTEM PUBLIC ${ALBW_IMGUI_DIR})
target_compile_definitions(albw_native_imgui PUBLIC IMGUI_IMPL_VULKAN_NO_PROTOTYPES)
target_link_libraries(albw_native_imgui PUBLIC ${ALBW_VULKAN_LIB})
if (ALBW_OPENGL)   # its loader opens the system's OpenGL library itself
    target_sources(albw_native_imgui PRIVATE ${ALBW_IMGUI_DIR}/backends/imgui_impl_opengl3.cpp)
    target_link_libraries(albw_native_imgui PUBLIC ${CMAKE_DL_LIBS})
    target_compile_definitions(alinkbetweenscreens PRIVATE ALBW_OPENGL)
endif()
if (NINTENDO_SWITCH)   # what the Switch's C library lacks (runtime/switch/include: dlfcn.h, implemented in nx.c)
    target_include_directories(albw_native_imgui BEFORE PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/runtime/switch/include)
    target_compile_definitions(albw_native_imgui PRIVATE IMGUI_DISABLE_DEFAULT_SHELL_FUNCTIONS)   # (no other programs to open)
endif()
target_link_libraries(alinkbetweenscreens PRIVATE albw_native_imgui)
target_compile_options(alinkbetweenscreens PRIVATE $<$<COMPILE_LANGUAGE:C>:-Wno-unused-result>)
target_link_libraries(alinkbetweenscreens PRIVATE Threads::Threads ${ALBW_VULKAN_LIB} SDL2::SDL2 m ${CMAKE_DL_LIBS})
# zstd's decoder, for compressed game files (.zcci, .zcxi: runtime/dump.c): built statically from a zstd source folder
# (ALBW_ZSTD_SOURCE: the emulator-based build's externals/zstd; the Linux release, whose build system has no zstd
# headers), else the system's libzstd (MSYS2: mingw-w64-ucrt-x86_64-zstd; Linux: libzstd-dev)
set(ALBW_ZSTD_SOURCE "" CACHE PATH "Build zstd's decoder statically from this source folder instead of using the system's")
if (ALBW_ZSTD_SOURCE)
    file(GLOB ALBW_ZSTD_FILES ${ALBW_ZSTD_SOURCE}/lib/common/*.c ${ALBW_ZSTD_SOURCE}/lib/decompress/*.c)
    add_library(albw_zstd STATIC ${ALBW_ZSTD_FILES})
    target_include_directories(albw_zstd SYSTEM PUBLIC ${ALBW_ZSTD_SOURCE}/lib)
    target_compile_definitions(albw_zstd PRIVATE ZSTD_DISABLE_ASM ZSTD_LEGACY_SUPPORT=0 XXH_NAMESPACE=ZSTD_)
    set_target_properties(albw_zstd PROPERTIES POSITION_INDEPENDENT_CODE ON)
    target_link_libraries(alinkbetweenscreens PRIVATE albw_zstd)
else()
    find_path(ALBW_ZSTD_INCLUDE zstd.h)
    find_library(ALBW_ZSTD_LIBRARY NAMES zstd)
    if (NOT ALBW_ZSTD_INCLUDE OR NOT ALBW_ZSTD_LIBRARY)
        message(FATAL_ERROR "alinkbetweenscreens: zstd is needed (libzstd, or ALBW_ZSTD_SOURCE=<a zstd source folder>)")
    endif()
    target_include_directories(alinkbetweenscreens SYSTEM PRIVATE ${ALBW_ZSTD_INCLUDE})
    target_link_libraries(alinkbetweenscreens PRIVATE ${ALBW_ZSTD_LIBRARY})
endif()
# Save states are compressed with zlib when it is there (it comes with libpng)
find_package(ZLIB)
if (ZLIB_FOUND)
    target_compile_definitions(alinkbetweenscreens PRIVATE ALBW_HAVE_ZLIB)
    target_link_libraries(alinkbetweenscreens PRIVATE ZLIB::ZLIB)
endif()
# Texture packs need libpng (MSYS2: mingw-w64-ucrt-x86_64-libpng; Linux: libpng-dev); without it they are left out.
# ALBW_PNG_SOURCE: built statically from a libpng source folder (the Android app, whose NDK has zlib but no libpng)
set(ALBW_PNG_SOURCE "" CACHE PATH "Build libpng statically from this source folder instead of using the system's")
if (ALBW_PNG_SOURCE AND ZLIB_FOUND AND NOT TARGET PNG::PNG)
    set(PNG_SHARED OFF CACHE BOOL "" FORCE)
    set(PNG_STATIC ON CACHE BOOL "" FORCE)
    set(PNG_TESTS OFF CACHE BOOL "" FORCE)
    set(PNG_TOOLS OFF CACHE BOOL "" FORCE)
    set(PNG_FRAMEWORK OFF CACHE BOOL "" FORCE)
    set(SKIP_INSTALL_ALL ON CACHE BOOL "" FORCE)
    add_subdirectory(${ALBW_PNG_SOURCE} ${CMAKE_CURRENT_BINARY_DIR}/libpng EXCLUDE_FROM_ALL)
    set_target_properties(png_static PROPERTIES POSITION_INDEPENDENT_CODE ON)
    target_include_directories(png_static PUBLIC ${ALBW_PNG_SOURCE} ${CMAKE_CURRENT_BINARY_DIR}/libpng)
    add_library(PNG::PNG ALIAS png_static)
    set(PNG_FOUND TRUE)
else()
    find_package(PNG)
endif()
if (PNG_FOUND)
    target_compile_definitions(alinkbetweenscreens PRIVATE ALBW_HAVE_PNG)
    target_link_libraries(alinkbetweenscreens PRIVATE PNG::PNG)
else()
    message(STATUS "alinkbetweenscreens: no libpng, texture packs are left out")
endif()
# Online co-op's rooms (runtime/coop_net.cpp, netrelay.cpp): libdatachannel over Mbed TLS, static, built by
# tools/build_netdeps.sh into ALBW_NETDEPS. Without them the program still builds: co-op then joins by address only.
set(ALBW_NETDEPS "" CACHE PATH "tools/build_netdeps.sh's prefix: online co-op's room codes (empty: left out)")
if (ALBW_NETDEPS AND EXISTS "${ALBW_NETDEPS}/lib/libdatachannel.a")
    set_source_files_properties(runtime/netrelay.cpp PROPERTIES COMPILE_DEFINITIONS "NET_WEBRTC;RTC_STATIC"
                                INCLUDE_DIRECTORIES "${ALBW_NETDEPS}/include")
    set(ALBW_NET_LIBS ${ALBW_NETDEPS}/lib/libdatachannel.a ${ALBW_NETDEPS}/lib/libjuice.a ${ALBW_NETDEPS}/lib/libusrsctp.a
                      ${ALBW_NETDEPS}/lib/libmbedtls.a ${ALBW_NETDEPS}/lib/libmbedx509.a ${ALBW_NETDEPS}/lib/libmbedcrypto.a)
    if (WIN32)
        list(APPEND ALBW_NET_LIBS ws2_32 iphlpapi bcrypt crypt32)
    endif()
    target_link_libraries(alinkbetweenscreens PRIVATE ${ALBW_NET_LIBS})
    message(STATUS "online co-op's room codes: yes (${ALBW_NETDEPS})")
else()
    message(STATUS "online co-op's room codes: no (no ALBW_NETDEPS: tools/build_netdeps.sh)")
endif()
# Linux: the bottom screen on a panel the compositor leases (drm-lease-v1: a dual-screen handheld's second panel in
# gamescope), runtime/second_display_lease.c and runtime/drm_lease (Azahar's code, GPLv2 or later). Needs wayland-scanner
# and the wayland-client and libdrm headers to build (Debian: libwayland-dev, libwayland-bin, libdrm-dev; Fedora:
# wayland-devel, libdrm-devel). Both libraries are opened when the game runs, so the program
# still starts where they are missing. Without the headers it is left out.
if (UNIX AND NOT APPLE AND NOT ANDROID AND NOT NINTENDO_SWITCH)
    find_package(PkgConfig)
    if (PKG_CONFIG_FOUND)
        pkg_check_modules(ALBW_LEASE_DEPS wayland-client libdrm)
    endif()
    find_program(ALBW_WAYLAND_SCANNER wayland-scanner)
    if (ALBW_LEASE_DEPS_FOUND AND ALBW_WAYLAND_SCANNER)
        set(ALBW_LEASE_DIR ${CMAKE_CURRENT_SOURCE_DIR}/runtime/drm_lease)
        set(ALBW_LEASE_GEN ${CMAKE_CURRENT_BINARY_DIR}/drm_lease)
        file(MAKE_DIRECTORY ${ALBW_LEASE_GEN})
        add_custom_command(OUTPUT ${ALBW_LEASE_GEN}/drm-lease-v1-client-protocol.h
            COMMAND ${ALBW_WAYLAND_SCANNER} client-header ${ALBW_LEASE_DIR}/drm-lease-v1.xml ${ALBW_LEASE_GEN}/drm-lease-v1-client-protocol.h
            DEPENDS ${ALBW_LEASE_DIR}/drm-lease-v1.xml)
        add_custom_command(OUTPUT ${ALBW_LEASE_GEN}/drm-lease-v1-protocol.c
            COMMAND ${ALBW_WAYLAND_SCANNER} private-code ${ALBW_LEASE_DIR}/drm-lease-v1.xml ${ALBW_LEASE_GEN}/drm-lease-v1-protocol.c
            DEPENDS ${ALBW_LEASE_DIR}/drm-lease-v1.xml)
        target_sources(alinkbetweenscreens PRIVATE runtime/second_display_lease.c
            ${ALBW_LEASE_DIR}/drm_display_surface.cpp ${ALBW_LEASE_DIR}/drm_lease_client.cpp ${ALBW_LEASE_DIR}/drm_lease_dl.cpp
            ${ALBW_LEASE_DIR}/drm_lease_touch.cpp ${ALBW_LEASE_DIR}/drm_lease_window.cpp
            ${ALBW_LEASE_GEN}/drm-lease-v1-client-protocol.h ${ALBW_LEASE_GEN}/drm-lease-v1-protocol.c)
        target_include_directories(alinkbetweenscreens PRIVATE ${ALBW_LEASE_GEN})
        target_include_directories(alinkbetweenscreens SYSTEM PRIVATE ${ALBW_LEASE_DEPS_INCLUDE_DIRS})
        target_compile_definitions(alinkbetweenscreens PRIVATE ALBW_DRM_LEASE)
    else()
        message(STATUS "alinkbetweenscreens: no wayland-scanner, wayland-client or libdrm headers, the leased second display is left out")
    endif()
endif()
if(WIN32)
  enable_language(RC)
  if(MINGW AND CMAKE_HOST_WIN32)
    set(CMAKE_RC_FLAGS "${CMAKE_RC_FLAGS} --preprocessor=gcc --preprocessor-arg=-E --preprocessor-arg=-xc --preprocessor-arg=-DRC_INVOKED")
  endif()
  target_sources(alinkbetweenscreens PRIVATE runtime/win/pwr.rc runtime/win/hdr_win.c)
  set_source_files_properties(runtime/win/pwr.rc PROPERTIES OBJECT_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/runtime/win/pwr.manifest;${CMAKE_CURRENT_SOURCE_DIR}/runtime/win/alinkbetweenscreens.ico")
  target_link_libraries(alinkbetweenscreens PRIVATE winmm shell32 dxgi dwmapi comdlg32 ole32 uuid ws2_32 iphlpapi)   # ws2_32: soc.c   # ole32, uuid: the folder dialog
  # a window program: no console opens with it (the launcher logs to user/launcher.log, the game to the file it is given)
  set_target_properties(alinkbetweenscreens PROPERTIES WIN32_EXECUTABLE TRUE)
  # the program is albs.exe on Windows (A Link Between Screens; 2026-12-10, the user), its direct start albs-direct.exe
  set_target_properties(alinkbetweenscreens PROPERTIES OUTPUT_NAME albs)
  # albs-direct.exe (runtime/win/direct.c): the game without the launcher. It is inside albs.exe (resource
  # 200), and the launcher writes it beside the program once the native code is built. Windows' libraries only.
  add_executable(alinkbetweenscreens-direct WIN32 runtime/win/direct.c runtime/win/direct.rc)
  set_target_properties(alinkbetweenscreens-direct PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/direct OUTPUT_NAME albs-direct)
  set_source_files_properties(runtime/win/direct.rc PROPERTIES OBJECT_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/runtime/win/pwr.manifest;${CMAKE_CURRENT_SOURCE_DIR}/runtime/win/alinkbetweenscreens.ico")
  target_link_options(alinkbetweenscreens-direct PRIVATE -static -s)
  set(ALBW_DIRECT_EXE ${CMAKE_CURRENT_BINARY_DIR}/direct/albs-direct.exe)
  configure_file(runtime/win/direct_embed.rc.in ${CMAKE_CURRENT_BINARY_DIR}/direct_embed.rc @ONLY)
  target_sources(alinkbetweenscreens PRIVATE ${CMAKE_CURRENT_BINARY_DIR}/direct_embed.rc)
  set_source_files_properties(${CMAKE_CURRENT_BINARY_DIR}/direct_embed.rc PROPERTIES OBJECT_DEPENDS ${ALBW_DIRECT_EXE})
  add_dependencies(alinkbetweenscreens alinkbetweenscreens-direct)
endif()
