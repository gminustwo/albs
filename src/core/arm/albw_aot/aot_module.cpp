// Copyright 2026 Samus Returns port
// Licensed under GPLv2 or any later version
// Refer to the license.txt file included.

// Compiled with the generated code: the registry as one Module. A library built from the
// player's dump (ALBW_AOT_SHARED, tools/albw/recomp/build_module.py) exports it; a recompiled
// build links it in. ALBW_AOT_RUNTIME_SHA256 is the hash of aot_runtime.h (see aot_generated.h).

#include "aot_generated.h"

#ifndef ALBW_AOT_RUNTIME_SHA256
#error "ALBW_AOT_RUNTIME_SHA256 must be defined (the SHA-256 of aot_runtime.h)"
#endif

#if defined(ALBW_AOT_SHARED) && defined(_WIN32)
#define ALBW_AOT_EXPORT __declspec(dllexport)
#elif defined(ALBW_AOT_SHARED)
#define ALBW_AOT_EXPORT __attribute__((visibility("default")))
#else
#define ALBW_AOT_EXPORT
#endif

extern "C" ALBW_AOT_EXPORT const AlbwAot::Module* albw_aot_module() {
    // Filled on each call rather than initialized once: no guard variable, so the library
    // needs nothing from the C++ runtime.
    static AlbwAot::Module module;
    module = AlbwAot::Module{
        AlbwAot::kModuleVersion,
        static_cast<AlbwAot::u32>(sizeof(AlbwAot::Ctx)),
        ALBW_AOT_RUNTIME_SHA256,
        AlbwAot::kShards,
        AlbwAot::kShardCount,
        AlbwAot::kCodeSha256,
        AlbwAot::kTextBase,
        AlbwAot::kTextSize,
        AlbwAot::kPatchable,
        AlbwAot::kPatchableCount,
    };
    return &module;
}

#ifdef ALBW_AOT_SHARED
// Not part of Module, so libraries built before it still load: alinkbetweenscreens looks this up when a game mod changes
// the code, and asks for a rebuild without it. (A recompiled build links code generated earlier, without spans.)
extern "C" ALBW_AOT_EXPORT const AlbwAot::RegionSpan* albw_aot_region_spans(AlbwAot::u32* count) {
    *count = AlbwAot::kRegionSpanCount;
    return AlbwAot::kRegionSpans;
}
#endif
