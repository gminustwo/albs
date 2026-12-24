// The player's settings for alinkbetweenscreens: the emulator-based build's PlayerSettings (src/albw/overlay.h) in the same file
// and keys (user/albw/settings.ini [General], written by the launcher and the overlay), held by the same overlay
// (overlay_host.cpp) and published to the same shared state (src/albw/presentation.h, cheats.h, frame_rate.h).
#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <string>
#include "dump.h"
#include "ini.h"
#include "log.h"
#include "albw.h"
#include "archipelago.h"
#include "albw/cheats.h"
#include "albw/frame_rate.h"
#include "albw/overlay.h"
#include "albw/presentation.h"

std::string AlbwHideHome(const std::string& s);   // launcher.cpp: the home folder as ~ or %USERPROFILE% (launcher.log has no log writer to hide it)

namespace ALBW {

void PlayerSettings::Load(const std::string& path) {
    const AlbwIni::File file(path);
    const auto flag = [&](const char* key, bool& value) { value = file.Bool("General", key, value); };
    const auto number = [&](const char* key, float& value) {
        value = static_cast<float>(file.Number("General", key, value));
    };
    flag("widescreen", widescreen);
    flag("ultrawide", ultrawide);
    ultrawide = ultrawide && widescreen;   // it widens the 16:9 view: never on without it (the Display tab keeps to that)
    flag("fill_16_10", fill_16_10);
    fill_16_10 = fill_16_10 && widescreen;   // the same: it keeps 16:9's width
    flag("aspect_4_3", aspect_4_3);
    flag("aspect_5_3", aspect_5_3);
    aspect_4_3 = aspect_4_3 && !aspect_5_3;   // one or the other
    flag("straight_stick", straight_stick);
    number("camera_zoom", camera_zoom);
    camera_zoom = std::clamp(camera_zoom, CameraZoomMin, CameraZoomMax);
    flag("wide_culling", wide_culling);
    number("hud_scale", hud_scale);
    number("hud_opacity", hud_opacity);
    flag("show_minimap", show_minimap);
    number("minimap_size", minimap_size);
    number("minimap_opacity", minimap_opacity);
    number("minimap_brightness", minimap_brightness);
    flag("show_counters", show_counters);
    flag("show_abilities", show_abilities);
    flag("hud_within_16_9", hud_within_16_9);
    flag("show_hud", show_hud);
    flag("corner_map", corner_map);
    number("corner_map_size", corner_map_size);
    corner_map_size = std::clamp(corner_map_size, .25f, .8f);
    number("corner_map_opacity", corner_map_opacity);
    corner_map_opacity = std::clamp(corner_map_opacity, .2f, 1.f);
    flag("map_pauses", map_pauses);
    flag("touch_controls", touch_controls);
    number("touch_size", touch_size);
    touch_size = std::clamp(touch_size, .7f, 1.3f);
    number("touch_opacity", touch_opacity);
    touch_opacity = std::clamp(touch_opacity, .15f, 1.f);
    number("hearts_size", hearts_size);
    hearts_size = std::clamp(hearts_size, .5f, 1.f);
    {   // the HUD's places (the HUD tab's grid). Until the playtest build 0.1.0z the hearts went to the upper or lower left (hearts_top),
        // the rupees to the other corner on the left, the items to the upper right or nowhere (show_items) and the
        // counters to the top's middle, the upper left or the upper right (counters_place): a file of then keeps those
        using namespace Presentation;   // (HudTopLeft...)
        const bool top = file.Bool("General", "hearts_top", true), items = file.Bool("General", "show_items", true);
        const int counters = std::clamp(static_cast<int>(file.Number("General", "counters_place", 0)), 0, 2);
        const std::array<int, 5> before{top ? HudTopLeft : HudBottomLeft, top ? HudBottomLeft : HudTopLeft,
                                        items ? HudTopRight : HudHidden,
                                        counters == 1 ? HudTopLeft : counters == 2 ? HudTopRight : HudTopMiddle, HudTopRight};
        static const char* const keys[5] = {"hud_hearts", "hud_rupees", "hud_items", "hud_counters", "hud_minimap"};
        for (int i = 0; i < 5; i++) {
            const int v = static_cast<int>(file.Number("General", keys[i], before[static_cast<std::size_t>(i)]));
            hud_place[static_cast<std::size_t>(i)] = v >= HudHidden && v < HudBottomRight ? v : before[static_cast<std::size_t>(i)];
        }
    }
    for (std::size_t i = 0; i < tunics.size(); i++) {
        tunics[i] = Tunic::Parse(file.String("General", Tunic::Keys[i], "Default"));
        if (tunics[i].pick == Tunic::Same) tunics[i].pick = Tunic::Default;
        caps[i] = Tunic::Parse(file.String("General", Tunic::CapKeys[i], "Same"), Tunic::Same);
    }
    number("panel_scale", panel_scale);
    flag("fit_pause", fit_pause);
    number("menu_backdrop", menu_backdrop);
    flag("control_hints", control_hints);
    number("menu_scale", menu_scale);
    flag("show_fps", show_fps);
    fps_place = std::clamp(static_cast<int>(file.Number("General", "fps_place", fps_place)), 0, 5);
    number("fps_size", fps_size);
    fps_size = std::clamp(fps_size, .5f, 2.f);
    flag("fps_background", fps_background);
    frame_rate = static_cast<int>(file.Number("General", "frame_rate", frame_rate));
    if (std::find(FrameRate::Choices.begin(), FrameRate::Choices.end(), frame_rate) == FrameRate::Choices.end()) {
        frame_rate = 60;
    }
    number("bloom", bloom);
    bloom = std::clamp(bloom, 0.f, 1.f);
    flag("hdr", hdr);
    number("hdr_peak", hdr_peak);
    number("hdr_paper", hdr_paper);
    flag("fxaa", fxaa);
    flag("smooth_packs", smooth_packs);
    number("brightness", brightness);
    number("contrast", contrast);
    number("saturation", saturation);
    brightness = std::clamp(brightness, .5f, 1.5f);
    contrast = std::clamp(contrast, .5f, 1.5f);
    saturation = std::clamp(saturation, .5f, 1.5f);
    stereo = std::clamp(static_cast<int>(file.Number("General", "stereo", stereo)), 0, static_cast<int>(StereoNames.size()) - 1);
    number("stereo_depth", stereo_depth);
    stereo_depth = std::clamp(stereo_depth, StereoDepthMin, StereoDepthMax);
    flag("stereo_swap", stereo_swap);
    flag("unlock_galleries", unlock_galleries);
    flag("unlock_fusion_mode", unlock_fusion_mode);
    flag("unlock_hard_mode", unlock_hard_mode);
    flag("fusion_suit", fusion_suit);
    flag("infinite_energy", infinite_energy);
    flag("stop_timer", stop_timer);
    flag("infinite_lives", infinite_lives);
    flag("invincible", invincible);
    flag("max_rupees", max_rupees);
    flag("infinite_missiles", infinite_missiles);
    flag("infinite_aeion", infinite_aeion);
    damage_taken = Cheats::DamageChoice(Cheats::DamageTakenChoices,
                                        static_cast<int>(file.Number("General", "damage_taken", damage_taken)));
    damage_dealt = Cheats::DamageChoice(Cheats::DamageDealtChoices,
                                        static_cast<int>(file.Number("General", "damage_dealt", damage_dealt)));
    language = static_cast<int>(file.Number("General", "language", language));
    if (std::none_of(Languages.begin(), Languages.end(), [&](const Language& l) { return l.value == language; })) {
        language = 1;   // English
    }
    flag("discord_presence", discord_presence);
    flag("randovania_lan", randovania_lan);
    flag("original_3ds", original_3ds);
    flag("skip_launcher", skip_launcher);
    online_mode = std::clamp(static_cast<int>(file.Number("General", "online_mode", online_mode)), 0, 2);
    online_name = file.String("General", "online_name", "");
    flag("online_public", online_public);
    flag("online_names", online_names);
    flag("online_save", online_save);
    flag("online_enemies", online_enemies);
    online_code = file.String("General", "online_code", "");
    online_address = file.String("General", "online_address", "");
    flag("custom_video", custom_video);
    custom_resolution =std::clamp(static_cast<int>(file.Number("General", "custom_resolution", custom_resolution)), 0, 10);
    custom_aniso = AnisoChoice(static_cast<int>(file.Number("General", "custom_aniso", custom_aniso)));
    flag("custom_fsr", custom_fsr);
    flag("custom_wide_culling", custom_wide_culling);
    flag("custom_power_saving", custom_power_saving);
    custom_frame_rate = static_cast<int>(file.Number("General", "custom_frame_rate", custom_frame_rate));
    if (std::find(FrameRate::Choices.begin(), FrameRate::Choices.end(), custom_frame_rate) == FrameRate::Choices.end()) {
        custom_frame_rate = 60;
    }
}

void PlayerSettings::Save(const std::string& path) const {
    AlbwIni::File file(path);
    const auto flag = [&](const char* key, bool value) { file.SetBool("General", key, value); };
    const auto number = [&](const char* key, double value) { file.SetNumber("General", key, value); };
    flag("widescreen", widescreen);
    flag("ultrawide", ultrawide);
    flag("fill_16_10", fill_16_10);
    flag("aspect_4_3", aspect_4_3);
    flag("aspect_5_3", aspect_5_3);
    flag("straight_stick", straight_stick);
    number("camera_zoom", camera_zoom);
    flag("wide_culling", wide_culling);
    number("hud_scale", hud_scale);
    number("hud_opacity", hud_opacity);
    flag("show_minimap", show_minimap);
    number("minimap_size", minimap_size);
    number("minimap_opacity", minimap_opacity);
    number("minimap_brightness", minimap_brightness);
    flag("show_counters", show_counters);
    flag("show_abilities", show_abilities);
    flag("hud_within_16_9", hud_within_16_9);
    flag("show_hud", show_hud);
    flag("corner_map", corner_map);
    number("corner_map_size", corner_map_size);
    number("corner_map_opacity", corner_map_opacity);
    flag("map_pauses", map_pauses);
    flag("touch_controls", touch_controls);
    number("touch_size", touch_size);
    number("touch_opacity", touch_opacity);
    number("hearts_size", hearts_size);
    {
        static const char* const keys[5] = {"hud_hearts", "hud_rupees", "hud_items", "hud_counters", "hud_minimap"};
        for (int i = 0; i < 5; i++) file.SetNumber("General", keys[i], hud_place[static_cast<std::size_t>(i)]);
    }
    number("panel_scale", panel_scale);
    flag("fit_pause", fit_pause);
    number("menu_backdrop", menu_backdrop);
    flag("control_hints", control_hints);
    number("menu_scale", menu_scale);
    flag("show_fps", show_fps);
    number("fps_place", fps_place);
    number("fps_size", fps_size);
    flag("fps_background", fps_background);
    for (std::size_t i = 0; i < tunics.size(); i++) {
        file.SetString("General", Tunic::Keys[i], Tunic::Format(tunics[i]));
        file.SetString("General", Tunic::CapKeys[i], Tunic::Format(caps[i]));
    }
    number("frame_rate", frame_rate);
    number("bloom", bloom);
    flag("hdr", hdr);
    number("hdr_peak", hdr_peak);
    number("hdr_paper", hdr_paper);
    flag("fxaa", fxaa);
    flag("smooth_packs", smooth_packs);
    number("brightness", brightness);
    number("contrast", contrast);
    number("saturation", saturation);
    number("stereo", stereo);
    number("stereo_depth", stereo_depth);
    flag("stereo_swap", stereo_swap);
    flag("unlock_galleries", unlock_galleries);
    flag("unlock_fusion_mode", unlock_fusion_mode);
    flag("unlock_hard_mode", unlock_hard_mode);
    flag("fusion_suit", fusion_suit);
    flag("infinite_energy", infinite_energy);
    flag("stop_timer", stop_timer);
    flag("infinite_lives", infinite_lives);
    flag("invincible", invincible);
    flag("max_rupees", max_rupees);
    flag("infinite_missiles", infinite_missiles);
    flag("infinite_aeion", infinite_aeion);
    number("damage_taken", damage_taken);
    number("damage_dealt", damage_dealt);
    number("language", language);
    flag("discord_presence", discord_presence);
    flag("randovania_lan", randovania_lan);
    flag("original_3ds", original_3ds);
    flag("skip_launcher", skip_launcher);
    number("online_mode", online_mode);
    file.SetString("General", "online_name", online_name);
    flag("online_public", online_public);
    flag("online_names", online_names);
    flag("online_save", online_save);
    flag("online_enemies", online_enemies);
    file.SetString("General", "online_code", online_code);
    file.SetString("General", "online_address", online_address);
    flag("custom_video", custom_video);
    number("custom_resolution", custom_resolution);
    number("custom_aniso", custom_aniso);
    flag("custom_fsr", custom_fsr);
    number("custom_frame_rate", custom_frame_rate);
    flag("custom_wide_culling", custom_wide_culling);
    flag("custom_power_saving", custom_power_saving);
    if (!file.Save()) std::fprintf(stderr, "albw: could not write %s\n", AlbwHideHome(path).c_str());
}

} // namespace ALBW

namespace {
std::string settings_path;
}

extern "C" int albw_settings_load(const char* path) {
    settings_path = path ? path : "";
    std::FILE* f = path ? std::fopen(path, "rb") : nullptr;
    if (f) std::fclose(f);
    ALBW::PlayerSettings p;
    if (f) p.Load(settings_path);
    ALBW::GetOverlay().SetPlayerSettings(p);   // publishes them (presentation, extras, frame rate)
    std::fprintf(stderr, "albw: settings %s%s (extras %#x)\n", path ? AlbwHideHome(path).c_str() : "(none)", f ? "" : " not found, defaults",
                 ALBW::Cheats::enabled.load());
    if (f) log_settings_file(path);   // all of them, for the log (log.c)
    return f ? 0 : -1;
}

extern "C" int albw_settings_frame_rate(void) {
    return ALBW::GetOverlay().GetPlayerSettings().AsPlayed().frame_rate;
}

extern "C" int albw_settings_randovania_lan(void) {   // (soc.c: read when the game's server binds)
    return ALBW::GetOverlay().GetPlayerSettings().randovania_lan;
}

extern "C" int albw_settings_wide_culling(void) {
    return ALBW::GetOverlay().GetPlayerSettings().AsPlayed().wide_culling;
}

// main.c: 4:3 or 5:3 mode as the game starts (not in 3DS mode): its window opens in that shape; NULL: neither
extern "C" const char* albw_settings_window_aspect(void) {
    const ALBW::PlayerSettings p = ALBW::GetOverlay().GetPlayerSettings().AsPlayed();
    return p.aspect_4_3 ? "4:3" : p.aspect_5_3 ? "5:3" : nullptr;
}

// main.c, once the settings are read: 3DS mode when the player's setting has it. Published again as played
// (PlayerSettings::AsPlayed: the 3DS's 5:3 view); main.c then gives video.c the two screens. The player's own settings
// stay as they are, and are saved as they are; the video and texture settings apply as usual.
extern "C" int albw_original_3ds_start(void) {
    auto& overlay = ALBW::GetOverlay();
    const ALBW::PlayerSettings p = overlay.GetPlayerSettings();
    if (!p.original_3ds) return 0;
    ALBW::Presentation::original.store(true, std::memory_order_relaxed);
    overlay.SetPlayerSettings(p);   // (publishes them as played)
    std::fprintf(stderr, "albw: 3DS mode: both screens (top above bottom) in the 3DS's 5:3 view, the HUD on the touch "
                         "screen (widescreen, ultrawide, 16:10 and the camera zoom left off)\n");
    return 1;
}

extern "C" int albw_settings_language(void) {
    if (g_release == ALBW_JAPAN) return 0;   // the Japanese game: Japanese, its one language (the setting is the others')
    if (Archipelago::On()) return 1;   // (its patch has the English texts only)
    const int language = ALBW::GetOverlay().GetPlayerSettings().language;
    if (g_release == ALBW_EUROPE) return language;   // (the European game has every one of Languages)
    for (const auto& l : ALBW::Languages) {
        if (l.value == language && l.usa) return language;
    }
    return 1;   // the North American game without the language chosen for the European one: English
}

extern "C" int albw_settings_region(void) {
    if (g_release == ALBW_EUROPE) return 2;   // each game its own region (cfg's codes)
    if (g_release == ALBW_JAPAN) return 0;
    return 1;
}

extern "C" int albw_settings_save(void) {
    if (settings_path.empty()) return -1;
    char* before = log_read_text(settings_path.c_str());   // what this save changed, for the log (log.c)
    ALBW::GetOverlay().GetPlayerSettings().Save(settings_path);
    char* after = log_read_text(settings_path.c_str());
    log_settings_changes(before, after);
    std::free(before);
    std::free(after);
    return 0;
}

/// The renderer's view of the player's picture settings (pica_vk.c, video.c).
extern "C" float albw_bloom(void) {
    return 1.f;   // (aLinkBetweenScreens: msr2ds's Bloom row is not offered, and its glow pass is Samus Returns': the game's own)
}

/// FXAA on the game's picture (video.c, video_gl.c)
extern "C" int albw_fxaa(void) {
    return ALBW::Presentation::fxaa.load(std::memory_order_relaxed);
}

/// Texture packs' textures filtered smoothly (pica_vk.c, pica_gl.c sampler_for)
extern "C" int albw_smooth_packs(void) {
    return ALBW::Presentation::smooth_packs.load(std::memory_order_relaxed);
}

/// The picture's brightness, contrast and saturation (1 = as drawn); 1 when all three are as drawn
extern "C" int albw_grade(float* v) {
    namespace P = ALBW::Presentation;
    v[0] = P::brightness.load(std::memory_order_relaxed);
    v[1] = P::contrast.load(std::memory_order_relaxed);
    v[2] = P::saturation.load(std::memory_order_relaxed);
    v[3] = 0.f;
    return v[0] == 1.f && v[1] == 1.f && v[2] == 1.f ? 0 : 1;
}

/// Stereoscopic 3D (#17): the mode (0 off), the 3DS's 3D slider and the eyes swapped (gsp.c, video.c)
extern "C" int albw_stereo(float* depth, int* swap) {
    namespace P = ALBW::Presentation;
    *depth = P::stereo_depth.load(std::memory_order_relaxed);
    *swap = P::stereo_swap.load(std::memory_order_relaxed);
    return P::stereo.load(std::memory_order_relaxed);
}

extern "C" int albw_hdr(float* peak, float* paper) {
    namespace P = ALBW::Presentation;
    *peak = P::hdr_peak.load(std::memory_order_relaxed);
    *paper = P::hdr_paper.load(std::memory_order_relaxed);
    return P::hdr.load(std::memory_order_relaxed);
}

extern "C" const char* albw_settings_file(void) {
    return settings_path.c_str();
}
