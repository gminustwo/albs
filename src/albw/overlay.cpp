// Copyright 2026 aLinkBetweenScreens
// Licensed under GPLv2 or any later version
// Refer to the license.txt file included.

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <span>
#include <utility>
#ifndef ALBW_NATIVE
#include <QSettings>
#endif
#include <imgui.h>
#include <imgui_internal.h>
#include <backends/imgui_impl_vulkan.h>
#ifdef ALBW_OPENGL
#include <backends/imgui_impl_opengl3.h>
#endif
#include "common/logging/log.h"
#include "dump.h"   // (native/runtime: the game file's release)
#include "albw/button_glyphs.h"
#include "albw/cheats.h"
#include "albw/frame_rate.h"
#include "albw/overlay.h"
#include "coop_net.h"
#include "../../native/runtime/albw/coop.h"

extern "C" void albw_touchpad_draw(void* draw_list, void* font);   // the touch controls (native/runtime/albw/touch_controls.cpp, #45)
extern "C" int albw_touchpad_here(void);                            // ...on a phone or a tablet
#include "../../native/runtime/albw/coop_share.h"
#include "albw/presentation.h"

namespace ALBW {
namespace {

double Now() {
    using namespace std::chrono;
    return duration<double>(steady_clock::now().time_since_epoch()).count();
}

struct LoaderData {
    VkInstance instance;
    PFN_vkGetInstanceProcAddr get_instance_proc_addr;
};

PFN_vkVoidFunction LoadVulkanFunction(const char* name, void* user_data) {
    const auto* data = static_cast<const LoaderData*>(user_data);
    return data->get_instance_proc_addr(data->instance, name);
}

void CheckResult(VkResult result) {
    if (result != VK_SUCCESS) {
        LOG_ERROR(Frontend, "Settings overlay Vulkan error {}", static_cast<int>(result));
    }
}

/// A control reminder: the game's buttons and the port's controls as tokens ({A}, {Touch}...),
/// named for the device in use (albw/button_glyphs.h Keys: the pad's labels or the keyboard's keys;
/// in the emulator-based build the 3DS names as the game's icons show them, and both devices').
struct ControlHint {
    const char* keys;
    const char* action;
};

// The game offers the map tools, file copy and delete only by touch (its buttons do nothing
// there); touch mode reaches them. (alinkbetweenscreens shows no help text beside its menus, 2026-11-17, the user: "we no longer
// need but I do want them to be re-worked": its D-pad works their touch buttons, and the pause map shows its buttons'
// icons on it, compositor.cpp PauseExtras; only touch mode's own controls are named.)
constexpr ControlHint PauseMapHints[] = {
    {"{R}", "Samus page"},
    {"{B}", "Back to the game"},
    {"{Touch}", "Touch mode: scan, map pins, info, settings"},
};
constexpr ControlHint PauseSamusHints[] = {
    {"{Stick}", "Choose an item"},
    {"{A}", "Read more"},
    {"{L}", "Map"},
    {"{B}", "Back to the game"},
};
constexpr ControlHint MapPinsHints[] = {
    {"{Touch}", "Touch mode: move the pins"},
    {"{B}", "Back to the map"},
};
constexpr ControlHint FileListHints[] = {
    {"{A}", "Open a file"},
    {"{Touch}", "Touch mode: copy or delete an open file"},
};
constexpr ControlHint FileOpenHints[] = {
    {"{Touch}", "Touch mode: copy or delete"},
    {"{B}", "Back to the files"},
};
constexpr ControlHint TouchHints[] = {
    {"{Move}", "Move"},
    {"{Tap}", "Tap; hold to drag"},
    {"{Leave}", "Leave touch mode"},
};
constexpr ControlHint MapPinsTouchHints[] = {
    {"{Move}", "Move"},
    {"Up", "The pins on the map (down: the buttons again)"},
    {"Hold {Tap} on a pin", "Drag it to the map, or to the bin to remove it"},
    {"{Leave}", "Leave touch mode"},
};
constexpr std::span<const ControlHint> HintSets[] = {
    PauseMapHints, PauseSamusHints, MapPinsHints, FileListHints,
    FileOpenHints, TouchHints,      MapPinsTouchHints,
};
enum HintSet { PauseMap, PauseSamus, MapPins, FileList, FileOpen, Touch, MapPinsTouch };

/// The menu's look, after A Link Between Worlds' own menus (the touch screen's dark wood, its gold-rimmed buttons and
/// cream text, the red of the game's ZELDA): a warm dark panel with rounded corners and a soft gold edge, gold for
/// headings, lines and what is on, red marking what is chosen or focused, Bahnschrift, and switches for the on/off rows.
/// (`Cyan` and `Orange` keep their names from the menu it grew from: they are this theme's accent and focus colors.)
/// Every color here is multiplied by `alpha`: the menu fades in (DrawMenu).
namespace Theme {
constexpr ImU32 Cyan = IM_COL32(238, 198, 96, 255);     // the accent: the gold of the game's button rims
constexpr ImU32 Orange = IM_COL32(222, 58, 48, 255);    // what is chosen: the red of the game's ZELDA
constexpr ImU32 TextDim = IM_COL32(236, 220, 186, 255); // the cream of its text
constexpr ImU32 PanelTop = IM_COL32(68, 42, 24, 255);   // its wood (opaque: in HDR the game behind is far brighter than a glass)
constexpr ImU32 PanelBottom = IM_COL32(32, 19, 11, 255);
ImFont* title_font = nullptr;   // the UI font again at twice the size: the header stays sharp at 4K (Overlay())

ImU32 Fade(ImU32 col, float alpha) {
    const float a = static_cast<float>((col >> IM_COL32_A_SHIFT) & 0xFF) * std::clamp(alpha, 0.f, 1.f);
    return (col & ~IM_COL32_A_MASK) | (static_cast<ImU32>(a + .5f) << IM_COL32_A_SHIFT);
}
/// The six corners of a box from `a` to `b` with its top-left and bottom-right corners cut by `cut`.
void ChamferPoints(ImVec2 a, ImVec2 b, float cut, ImVec2 out[6]) {
    cut = std::min(cut, std::min(b.x - a.x, b.y - a.y) * .5f);
    out[0] = {a.x + cut, a.y};
    out[1] = {b.x, a.y};
    out[2] = {b.x, b.y - cut};
    out[3] = {b.x - cut, b.y};
    out[4] = {a.x, b.y};
    out[5] = {a.x, a.y + cut};
}
/// A panel of that shape: a vertical gradient, an edge with a soft glow outside it.
void Panel(ImDrawList* draw, ImVec2 a, ImVec2 b, float cut, ImU32 top, ImU32 bottom, ImU32 edge, float thickness) {
    if (b.x - a.x < 2.f || b.y - a.y < 2.f) return;
    const float r = std::min(cut * .7f, std::min(b.x - a.x, b.y - a.y) * .5f);   // rounded, as the game's menus are
    const int start = draw->VtxBuffer.Size;
    draw->AddRectFilled(a, b, top, r);
    ImGui::ShadeVertsLinearColorGradientKeepAlpha(draw, start, draw->VtxBuffer.Size, a, {a.x, b.y}, top, bottom);
    for (int i = 3; i >= 1; --i) {   // a soft glow: wider and fainter outward
        const float o = thickness * 1.2f * static_cast<float>(i);
        draw->AddRect({a.x - o, a.y - o}, {b.x + o, b.y + o}, Fade(edge, .06f * static_cast<float>(4 - i)), r + o, 0, thickness * 1.5f);
    }
    draw->AddRect(a, b, edge, r, 0, thickness * 1.6f);
}
/// Horizontal lines every `step` pixels inside such a panel: the visor's scan lines.
void Scanlines(ImDrawList* draw, ImVec2 a, ImVec2 b, float cut, float step, ImU32 col) {
    step = std::max(2.f, step);
    for (float y = std::floor(a.y) + .5f; y < b.y; y += step) {
        const float l = a.x + std::max(0.f, cut - (y - a.y)), r = b.x - std::max(0.f, cut - (b.y - y));
        if (r > l) draw->AddLine({l, y}, {r, y}, col, 1.f);
    }
}
/// L-shaped brackets just outside the panel's whole corners (top right, bottom left).
void CornerBrackets(ImDrawList* draw, ImVec2 a, ImVec2 b, float length, ImU32 col, float thickness) {
    const float o = thickness * 2.5f;
    const ImVec2 tr[3] = {{b.x - length, a.y - o}, {b.x + o, a.y - o}, {b.x + o, a.y + length}};
    const ImVec2 bl[3] = {{a.x - o, b.y - length}, {a.x - o, b.y + o}, {a.x + length, b.y + o}};
    draw->AddPolyline(tr, 3, col, ImDrawFlags_None, thickness);
    draw->AddPolyline(bl, 3, col, ImDrawFlags_None, thickness);
}
/// Text `px` high with `tracking` pixels between letters, its left middle at `pos`; a `glow` haloes it. Its width.
float Text(ImDrawList* draw, ImFont* font, float px, ImVec2 pos, ImU32 col, const char* text, float tracking,
           ImU32 glow = 0) {
    if (!font) font = ImGui::GetFont();
    const float h = font->CalcTextSizeA(px, FLT_MAX, 0.f, "A").y;
    const auto run = [&](ImVec2 at, ImU32 c) {
        float x = at.x;
        for (const char* p = text; *p; ++p) {
            draw->AddText(font, px, {std::floor(x + .5f), std::floor(at.y - h * .5f + .5f)}, c, p, p + 1);
            x += font->CalcTextSizeA(px, FLT_MAX, 0.f, p, p + 1).x + tracking;
        }
        return x - tracking - at.x;
    };
    if (glow) {
        const float r = std::max(1.f, px * .07f);
        for (int i = 0; i < 8; ++i) {
            const float t = static_cast<float>(i) * .7854f;
            run({pos.x + std::cos(t) * r, pos.y + std::sin(t) * r}, glow);
        }
    }
    return run(pos, col);
}
/// The width Text would draw.
float Measure(ImFont* font, float px, const char* text, float tracking) {
    if (!font) font = ImGui::GetFont();
    float w = 0.f;
    for (const char* p = text; *p; ++p) w += font->CalcTextSizeA(px, FLT_MAX, 0.f, p, p + 1).x + (p[1] ? tracking : 0.f);
    return w;
}
/// A line fading out to both ends, `y` high, from `x0` to `x1`.
void Rule(ImDrawList* draw, float x0, float x1, float y, ImU32 col) {
    const float mid = (x0 + x1) * .5f;
    const ImU32 clear = Fade(col, 0.f);
    draw->AddRectFilledMultiColor({x0, y}, {mid, y + 1.f}, clear, col, col, clear);
    draw->AddRectFilledMultiColor({mid, y}, {x1, y + 1.f}, col, clear, clear, col);
}
} // namespace Theme

/// The menu's ImGui colors, in Theme's scheme: dark glass, cyan lines, orange for what is chosen or focused.
void ApplyStyle() {
    ImGui::StyleColorsDark();
    auto& style = ImGui::GetStyle();
    style.WindowRounding = 0.f;   // (the menu draws its own panel: Theme::Panel)
    style.ChildRounding = 0.f;
    style.FrameRounding = 2.f;
    style.PopupRounding = 2.f;
    style.GrabRounding = 2.f;
    style.ScrollbarRounding = 2.f;
    style.TabRounding = 0.f;
    style.WindowBorderSize = 0.f;
    style.FrameBorderSize = 0.f;
    style.PopupBorderSize = 1.f;
    style.TabBarBorderSize = 1.f;
    style.TabBarOverlineSize = 2.f;
    style.WindowPadding = {26.f, 18.f};
    style.FramePadding = {12.f, 7.f};
    style.ItemSpacing = {10.f, 9.f};
    style.ItemInnerSpacing = {10.f, 6.f};
    style.ScrollbarSize = 10.f;
    style.GrabMinSize = 14.f;
    auto* c = style.Colors;
    const ImVec4 cyan{1.f, .82f, .16f, 1.f}, orange{.93f, .24f, .20f, 1.f};   // (the theme's yellow and red: Theme)
    const auto a = [](ImVec4 v, float alpha) { v.w = alpha; return v; };
    c[ImGuiCol_Text] = {1.f, .97f, .90f, 1.f};
    c[ImGuiCol_TextDisabled] = {.78f, .68f, .52f, 1.f};
    c[ImGuiCol_WindowBg] = {0.f, 0.f, 0.f, 0.f};
    c[ImGuiCol_ChildBg] = {0.f, 0.f, 0.f, 0.f};
    c[ImGuiCol_PopupBg] = {.16f, .09f, .05f, 1.f};
    c[ImGuiCol_Border] = a(cyan, .45f);
    c[ImGuiCol_BorderShadow] = {0.f, 0.f, 0.f, 0.f};
    c[ImGuiCol_FrameBg] = {.33f, .20f, .11f, .85f};
    c[ImGuiCol_FrameBgHovered] = a(cyan, .25f);
    c[ImGuiCol_FrameBgActive] = a(cyan, .40f);
    c[ImGuiCol_TitleBg] = c[ImGuiCol_TitleBgActive] = {.25f, .15f, .08f, 1.f};
    c[ImGuiCol_ScrollbarBg] = {.10f, .06f, .03f, .40f};
    c[ImGuiCol_ScrollbarGrab] = a(cyan, .30f);
    c[ImGuiCol_ScrollbarGrabHovered] = a(cyan, .50f);
    c[ImGuiCol_ScrollbarGrabActive] = a(cyan, .70f);
    c[ImGuiCol_CheckMark] = orange;
    c[ImGuiCol_SliderGrab] = a(cyan, .80f);
    c[ImGuiCol_SliderGrabActive] = orange;
    c[ImGuiCol_Button] = {.42f, .26f, .13f, .90f};
    c[ImGuiCol_ButtonHovered] = a(cyan, .40f);
    c[ImGuiCol_ButtonActive] = a(orange, .70f);
    c[ImGuiCol_Header] = a(cyan, .22f);
    c[ImGuiCol_HeaderHovered] = a(cyan, .38f);
    c[ImGuiCol_HeaderActive] = a(cyan, .55f);
    c[ImGuiCol_Separator] = a(cyan, .35f);
    c[ImGuiCol_Tab] = {0.f, 0.f, 0.f, 0.f};
    c[ImGuiCol_TabHovered] = a(cyan, .22f);
    c[ImGuiCol_TabSelected] = a(cyan, .14f);
    c[ImGuiCol_TabSelectedOverline] = orange;
    c[ImGuiCol_TabDimmed] = {0.f, 0.f, 0.f, 0.f};
    c[ImGuiCol_TabDimmedSelected] = a(cyan, .10f);
    c[ImGuiCol_TabDimmedSelectedOverline] = a(orange, .6f);
    c[ImGuiCol_NavCursor] = orange;
    c[ImGuiCol_PlotHistogram] = cyan;   // the launcher's build progress
    c[ImGuiCol_TextSelectedBg] = a(cyan, .35f);
    c[ImGuiCol_ModalWindowDimBg] = {.06f, .03f, .01f, .60f};
}

/// A switch in place of a checkbox (the menu's on/off rows), as ImGui::Checkbox is called: a pill whose knob slides
/// right and lights it cyan when on; text before a "##" follows it, wrapped to the width there is.
bool OnOff(const char* label, bool* value) {
    ImGuiWindow* window = ImGui::GetCurrentWindow();
    if (window->SkipItems) return false;
    const ImGuiStyle& style = ImGui::GetStyle();
    const ImGuiID id = window->GetID(label);
    const float h = ImGui::GetFrameHeight(), w = h * 1.75f;
    const ImVec2 pos = window->DC.CursorPos;
    const char* label_end = ImGui::FindRenderedTextEnd(label);
    const float wrap = std::max(1.f, ImGui::GetContentRegionAvail().x - w - style.ItemInnerSpacing.x);
    const ImVec2 label_size = ImGui::CalcTextSize(label, label_end, false, wrap);
    const float height = std::max(h, label_size.y + style.FramePadding.y * 2.f);
    const ImRect bb(pos, {pos.x + w + (label_size.x > 0.f ? style.ItemInnerSpacing.x + label_size.x : 0.f), pos.y + height});
    ImGui::ItemSize(bb, style.FramePadding.y);
    if (!ImGui::ItemAdd(bb, id)) return false;
    bool hovered = false, held = false;
    const bool pressed = ImGui::ButtonBehavior(bb, id, &hovered, &held);
    if (pressed) {
        *value = !*value;
        ImGui::MarkItemEdited(id);
    }
    // the knob's place, eased toward on or off (kept with the switch's other state in ImGui's storage)
    float* t = ImGui::GetStateStorage()->GetFloatRef(id ^ 0x70661eu, *value ? 1.f : 0.f);
    *t += ((*value ? 1.f : 0.f) - *t) * std::min(1.f, ImGui::GetIO().DeltaTime * 16.f);
    ImDrawList* draw = window->DrawList;
    const float th = h * .64f, r = th * .5f;
    const ImVec2 a{pos.x + 1.f, pos.y + (h - th) * .5f}, b{pos.x + w - 1.f, a.y + th};
    const ImVec4 off = ImGui::GetStyleColorVec4(hovered ? ImGuiCol_FrameBgHovered : ImGuiCol_FrameBg);
    const ImVec4 on{1.f, .82f, .16f, hovered ? .95f : .85f};
    const ImVec4 track{off.x + (on.x - off.x) * *t, off.y + (on.y - off.y) * *t, off.z + (on.z - off.z) * *t,
                       off.w + (on.w - off.w) * *t};
    draw->AddRectFilled(a, b, ImGui::GetColorU32(track), r);
    draw->AddRect(a, b, ImGui::GetColorU32({1.f, .82f, .16f, .35f + .3f * *t}), r, 0, 1.f);
    const ImVec2 knob{a.x + r + (b.x - a.x - 2.f * r) * *t, a.y + r};
    draw->AddCircleFilled(knob, r - 2.5f, ImGui::GetColorU32(ImVec4{1.f, .97f - .1f * *t, .9f - .5f * *t, .8f + .2f * *t}));
    ImGui::RenderNavCursor(bb, id);
    if (label_size.x > 0.f) {
        ImGui::RenderTextWrapped({pos.x + w + style.ItemInnerSpacing.x, pos.y + style.FramePadding.y}, label, label_end, wrap);
    }
    return pressed;
}

/// A heading inside a page: its title in small spaced capitals, a rule running on to the right edge.
void Section(const char* title) {
    const float px = ImGui::GetFontSize() * .72f, tracking = px * .18f, h = ImGui::GetFontSize() * 1.6f;
    if (ImGui::GetCursorPosY() > ImGui::GetStyle().ItemSpacing.y * 2.f) ImGui::Dummy({0.f, ImGui::GetFontSize() * .35f});
    const ImVec2 at = ImGui::GetCursorScreenPos();
    const float right = at.x + ImGui::GetContentRegionAvail().x, mid = at.y + h * .5f;
    ImDrawList* draw = ImGui::GetWindowDrawList();
    const float w = Theme::Text(draw, Theme::title_font, px, {at.x, mid}, ImGui::GetColorU32(ImVec4{1.f, .82f, .16f, .9f}), title, tracking);
    const ImU32 line = ImGui::GetColorU32(ImVec4{1.f, .82f, .16f, .35f}), clear = ImGui::GetColorU32(ImVec4{1.f, .82f, .16f, 0.f});
    draw->AddRectFilledMultiColor({at.x + w + px, mid}, {right, mid + 1.f}, line, clear, clear, line);   // fading out to the right
    ImGui::Dummy({0.f, h});
}

/// A row's label, wrapped before `column` (window local) so no font runs it under the row's
/// control, which follows at `column`.
void Label(const char* text, float column) {
    ImGui::AlignTextToFramePadding();
    ImGui::PushTextWrapPos(column - ImGui::GetStyle().ItemSpacing.x);
    ImGui::TextUnformatted(text);
    ImGui::PopTextWrapPos();
    ImGui::SameLine(column);
}

// A finger drawn up or down over the page scrolls it (msr2ds's: on a phone the rows below the fold could only be reached
// by the scrollbar, a few pixels wide there). What the finger came down on is let go of, so that a row dragged is not
// pressed; a slider and the scrollbar keep it. Called inside the page, each frame.
void DragScroll(bool touch, float scale) {
    ImGuiContext& g = *ImGui::GetCurrentContext();
    static ImGuiWindow* window = nullptr;   // what it scrolls: a mod list of its own, else the page
    static bool scrolling = false;
    if (!g.IO.MouseDown[0] || !touch) {
        window = nullptr;
        scrolling = false;
        return;
    }
    if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
        window = g.HoveredWindow;
        while (window && window->ScrollMax.y <= 0.f) window = (window->Flags & ImGuiWindowFlags_ChildWindow) ? window->ParentWindow : nullptr;
    }
    if (!window) return;
    if (!scrolling) {
        const float dx = g.IO.MousePos.x - g.IO.MouseClickedPos[0].x, dy = g.IO.MousePos.y - g.IO.MouseClickedPos[0].y;
        // (on nothing, the press holds the window itself, which claims every key as a slider does its arrows)
        const bool held = g.ActiveId && !(g.ActiveIdWindow && g.ActiveId == g.ActiveIdWindow->MoveId) && !g.MovingWindow;
        const bool slider = held && (g.ActiveIdUsingNavDirMask & (1 << ImGuiDir_Left)) != 0;
        if (slider || std::abs(dy) < 10.f * scale || std::abs(dy) < std::abs(dx)) return;
        if (g.ActiveId && g.ActiveId == ImGui::GetWindowScrollbarID(window, ImGuiAxis_Y)) return;
        scrolling = true;
        ImGui::SetScrollY(window, window->Scroll.y - dy);
    } else {
        ImGui::SetScrollY(window, window->Scroll.y - g.IO.MouseDelta.y);
    }
    if (g.ActiveId) ImGui::ClearActiveID();
}

/// Explanatory text, dimmed and wrapped to the width available.
void Note(const char* text) {
    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
    ImGui::TextWrapped("%s", text);
    ImGui::PopStyleColor();
}

/// The HUD tab's grid (2026-12-10, the user: "the HUD element locations should be user defined ... make a grid in the
/// launcher where you can define what goes where. the bottom right will always be the accept button"): the view in
/// small, with its corners and the middles of its top and bottom edges, each holding the HUD's pieces placed there, a
/// button each, and a Hidden tray under it. A piece is picked up (its button), then put down where it goes (any place
/// but the lower right, the action prompt's; the tray leaves it out); pieces in one place stack from its edge in
/// HudPiece order. With a pad: the D-pad moves between them, A picks up and puts down. Returns whether a place changed.
bool HudGrid(std::array<int, 5>& place) {
    static constexpr std::array<const char*, 5> names{"Hearts and energy", "Rupees", "Equipped items", "Counters", "Minimap"};
    constexpr int count = static_cast<int>(names.size());
    static int moving = -1;      // the piece picked up (-1: none)
    static int focus_next = -9;  // the button to focus as the grid next draws: a place (0-4), the tray (-1), a piece (10 + i)
    static int drawn = -1;       // the frame it last drew: a piece still picked up as the tab was left is put back
    if (drawn != ImGui::GetFrameCount() - 1) moving = -1, focus_next = -9;
    drawn = ImGui::GetFrameCount();
    bool changed = false;
    ImGuiWindow* window = ImGui::GetCurrentWindow();
    ImDrawList* draw = window->DrawList;
    const float font = ImGui::GetFontSize();
    const float w = std::min(ImGui::GetContentRegionAvail().x, font * 40.f), h = std::round(w * 9.f / 16.f);
    const ImVec2 at = ImGui::GetCursorScreenPos();
    const ImU32 gold = ImGui::GetColorU32(ImVec4{1.f, .82f, .16f, .6f}), faint = ImGui::GetColorU32(ImVec4{1.f, .82f, .16f, .22f});
    const ImU32 red = ImGui::GetColorU32(ImVec4{.93f, .24f, .20f, 1.f});
    // the view: a dark field in a gold frame, "The view" faint in its middle
    draw->AddRectFilled(at, {at.x + w, at.y + h}, ImGui::GetColorU32(ImVec4{.07f, .11f, .06f, .92f}), 6.f);
    draw->AddRect(at, {at.x + w, at.y + h}, gold, 6.f, 0, 2.f);
    {
        const char* text = moving >= 0 ? "Where does it go?" : "The view";
        const ImVec2 size = ImGui::CalcTextSize(text);
        draw->AddText({at.x + (w - size.x) * .5f, at.y + (h - size.y) * .5f},
                      ImGui::GetColorU32(ImVec4{1.f, .97f, .9f, moving >= 0 ? .85f : .3f}), text);
    }
    const float pad = std::round(font * .45f), cw = (w - pad * 4.f) / 3.f, ch = std::round(h * .38f);
    const float gap = std::round(font * .25f), chip_h = std::min(ImGui::GetFrameHeight(), (ch - 6.f * gap) / 5.f);
    const auto cell = [&](int c) {
        const ImVec2 a{at.x + pad + static_cast<float>(c % 3) * (cw + pad), c < 3 ? at.y + pad : at.y + h - pad - ch};
        return ImRect(a, {a.x + cw, a.y + ch});
    };
    // a piece's button (or, while one is picked up, its label in a frame) in its place, the stack's next slot
    const auto chip = [&](int piece, ImVec2 pos, float width, bool button) {
        const ImVec2 size{width, chip_h};
        if (button) {
            ImGui::SetCursorScreenPos(pos);
            ImGui::PushID(100 + piece);
            ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, {ImGui::GetStyle().FramePadding.x * .6f, 0.f});
            const bool hit = ImGui::Button(names[static_cast<std::size_t>(piece)], size);
            ImGui::PopStyleVar();
            // (the focus moved on to the button that now does what comes next: FocusItem, the one just drawn;
            // SetKeyboardFocusHere tabs to the next tab stop, which a place, an InvisibleButton, is not)
            if (focus_next == 10 + piece) { ImGui::FocusItem(); focus_next = -9; }
            if (hit) {
                moving = piece;
                focus_next = place[static_cast<std::size_t>(piece)];
            }
            ImGui::PopID();
            return;
        }
        const bool picked = piece >= 0 && piece == moving;
        draw->AddRectFilled(pos, {pos.x + size.x, pos.y + size.y},
                            ImGui::GetColorU32(picked ? ImVec4{.93f, .24f, .20f, .8f} : ImVec4{.42f, .26f, .13f, .75f}), 2.f);
        const char* text = piece < 0 ? "Action prompt" : names[static_cast<std::size_t>(piece)];
        const ImVec2 ts = ImGui::CalcTextSize(text);
        ImGui::PushClipRect(pos, {pos.x + size.x, pos.y + size.y}, true);
        draw->AddText({pos.x + std::max(4.f, (size.x - ts.x) * .5f), pos.y + (size.y - ts.y) * .5f},
                      ImGui::GetColorU32(piece < 0 ? ImGuiCol_TextDisabled : ImGuiCol_Text), text);
        ImGui::PopClipRect();
    };
    for (int c = 0; c < 6; c++) {
        const ImRect r = cell(c);
        const bool target = moving >= 0 && c != 5;
        if (target) {   // while a piece is picked up: each place a button that puts it there
            ImGui::SetCursorScreenPos(r.Min);
            ImGui::PushID(200 + c);
            const bool hit = ImGui::InvisibleButton("place", r.GetSize(), ImGuiButtonFlags_EnableNav);
            if (focus_next == c) { ImGui::FocusItem(); focus_next = -9; }
            if (hit) {
                changed |= place[static_cast<std::size_t>(moving)] != c;
                place[static_cast<std::size_t>(moving)] = c;
                focus_next = 10 + moving;
                moving = -1;
            }
            const bool lit = ImGui::IsItemHovered() || ImGui::IsItemFocused();
            ImGui::PopID();
            draw->AddRectFilled(r.Min, r.Max, ImGui::GetColorU32(ImVec4{1.f, .82f, .16f, lit ? .30f : .08f}), 4.f);
            draw->AddRect(r.Min, r.Max, lit ? red : gold, 4.f, 0, lit ? 3.f : 1.5f);
        } else {
            draw->AddRect(r.Min, r.Max, faint, 4.f, 0, 1.f);
        }
        // its pieces, stacked from the view's edge (the top's down, the bottom's up)
        std::vector<int> here;
        if (c == 5) here.push_back(-1);
        for (int i = 0; i < count; i++) if (place[static_cast<std::size_t>(i)] == c) here.push_back(i);
        for (std::size_t k = 0; k < here.size(); k++) {
            const float y = c < 3 ? r.Min.y + gap + static_cast<float>(k) * (chip_h + gap)
                                  : r.Max.y - gap - chip_h - static_cast<float>(k) * (chip_h + gap);
            chip(here[k], {r.Min.x + gap, y}, cw - 2.f * gap, moving < 0 && here[k] >= 0);
        }
    }
    // the tray: the pieces left out
    const float tray_y = at.y + h + pad, tray_h = chip_h + 2.f * gap;
    const ImRect tray({at.x, tray_y}, {at.x + w, tray_y + tray_h});
    {
        const char* label = "Hidden:";
        const ImVec2 ls = ImGui::CalcTextSize(label);
        draw->AddText({tray.Min.x + pad, tray.Min.y + (tray_h - ls.y) * .5f}, ImGui::GetColorU32(ImGuiCol_TextDisabled), label);
        float x = tray.Min.x + pad * 2.f + ls.x;
        const float tw = (w - (x - tray.Min.x) - pad - 4.f * gap) / 5.f;
        if (moving >= 0) {
            ImGui::SetCursorScreenPos({x, tray.Min.y});
            ImGui::PushID(299);
            const bool hit = ImGui::InvisibleButton("hide", {tray.Max.x - x, tray_h}, ImGuiButtonFlags_EnableNav);
            if (focus_next == -1) { ImGui::FocusItem(); focus_next = -9; }
            if (hit) {
                changed |= place[static_cast<std::size_t>(moving)] != -1;
                place[static_cast<std::size_t>(moving)] = -1;
                focus_next = 10 + moving;
                moving = -1;
            }
            const bool lit = ImGui::IsItemHovered() || ImGui::IsItemFocused();
            ImGui::PopID();
            draw->AddRectFilled({x, tray.Min.y}, tray.Max, ImGui::GetColorU32(ImVec4{1.f, .82f, .16f, lit ? .30f : .08f}), 4.f);
            draw->AddRect({x, tray.Min.y}, tray.Max, lit ? red : gold, 4.f, 0, lit ? 3.f : 1.5f);
        } else {
            draw->AddRect({x, tray.Min.y}, tray.Max, faint, 4.f, 0, 1.f);
        }
        bool any = false;
        for (int i = 0; i < count; i++) {
            if (place[static_cast<std::size_t>(i)] != -1) continue;
            chip(i, {x + gap, tray.Min.y + gap}, tw, moving < 0);
            x += tw + gap;
            any = true;
        }
        if (!any && moving < 0) {
            const char* none = "(none)";
            draw->AddText({x + gap * 2.f, tray.Min.y + (tray_h - ImGui::CalcTextSize(none).y) * .5f},
                          ImGui::GetColorU32(ImGuiCol_TextDisabled), none);
        }
    }
    ImGui::SetCursorScreenPos({at.x, tray.Max.y + ImGui::GetStyle().ItemSpacing.y});
    ImGui::Dummy({w, 0.f});
    return changed;
}

/// The height Note(text) takes, spacing included.
float NoteHeight(const char* text) {
    return ImGui::CalcTextSize(text, nullptr, false, ImGui::GetContentRegionAvail().x).y +
           ImGui::GetStyle().ItemSpacing.y;
}

/// A video preset's internal resolution, within what the menu offers.
int PresetResolution(const VideoPreset& preset, const EmulatorSettings& e) {
    return std::clamp(preset.resolution, 1, std::max(e.max_resolution, 1));
}

/// The video preset (VideoPresets) the Display tab's settings make, or -1: Custom.
int VideoPresetOf(const PlayerSettings& p, const EmulatorSettings& e) {
    for (std::size_t i = 0; i < VideoPresets.size(); ++i) {
        const auto& preset = VideoPresets[i];
        const bool rate = preset.frame_rate <= 30 ? p.frame_rate == preset.frame_rate
                                                  : p.frame_rate >= preset.frame_rate;
        // power-saving waits count only for the preset that turns them on (Minimum); the others leave them
        if (rate && e.resolution == PresetResolution(preset, e) &&
            (!e.aniso_option || e.aniso == preset.aniso) &&
            (!e.performance_options ||
             (e.fsr == preset.fsr && p.wide_culling != preset.only_3ds_view &&
              (!preset.power_saving || e.power_saving)))) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

void ApplyVideoPreset(const VideoPreset& preset, PlayerSettings& p, EmulatorSettings& e) {
    e.resolution = PresetResolution(preset, e);
    if (e.aniso_option) {
        e.aniso = preset.aniso;
    }
    if (e.performance_options) {
        e.fsr = preset.fsr;
        p.wide_culling = !preset.only_3ds_view;
        e.power_saving = e.power_saving || preset.power_saving;
    }
    if (preset.frame_rate <= 30 || p.frame_rate < preset.frame_rate) {
        p.frame_rate = preset.frame_rate;
    }
}

/// What a video preset sets, for the note under the Video preset row.
std::string VideoPresetNote(const VideoPreset& preset, const EmulatorSettings& e) {
    std::string note = std::string(ResolutionNames[PresetResolution(preset, e)]) + " internal resolution";
    if (e.aniso_option) {
        const auto aniso = std::find(AnisoChoices.begin(), AnisoChoices.end(), preset.aniso);
        note += preset.aniso > 1 ? std::string(", ") + AnisoNames[aniso - AnisoChoices.begin()] +
                                       " anisotropic filtering"
                                 : ", no anisotropic filtering";
    }
    if (e.performance_options) {
        note += preset.fsr ? ", FSR 1 upscaling" : ", linear upscaling";
    }
    note += ", " + std::to_string(preset.frame_rate) + " FPS (a faster rate you chose stays)";
    if (e.performance_options && preset.only_3ds_view) {
        note += preset.power_saving ? "; only the 3DS's view drawn, power-saving waits (below)"
                                    : "; only the 3DS's view drawn (below)";
    }
    return note + ".";
}

} // namespace

#ifndef ALBW_NATIVE
void PlayerSettings::Load(const QString& path) {
    QSettings file(path, QSettings::IniFormat);
    widescreen = file.value(QStringLiteral("widescreen"), widescreen).toBool();
    ultrawide = file.value(QStringLiteral("ultrawide"), ultrawide).toBool() && widescreen;   // never on without 16:9
    camera_zoom = std::clamp(file.value(QStringLiteral("camera_zoom"), camera_zoom).toFloat(),
                             CameraZoomMin, CameraZoomMax);
    hud_scale = file.value(QStringLiteral("hud_scale"), hud_scale).toFloat();
    hud_opacity = file.value(QStringLiteral("hud_opacity"), hud_opacity).toFloat();
    show_minimap = file.value(QStringLiteral("show_minimap"), show_minimap).toBool();
    minimap_size = file.value(QStringLiteral("minimap_size"), minimap_size).toFloat();
    minimap_opacity = file.value(QStringLiteral("minimap_opacity"), minimap_opacity).toFloat();
    minimap_brightness = file.value(QStringLiteral("minimap_brightness"), minimap_brightness).toFloat();
    show_counters = file.value(QStringLiteral("show_counters"), show_counters).toBool();
    show_abilities = file.value(QStringLiteral("show_abilities"), show_abilities).toBool();
    hud_within_16_9 = file.value(QStringLiteral("hud_within_16_9"), hud_within_16_9).toBool();
    show_hud = file.value(QStringLiteral("show_hud"), show_hud).toBool();
    hearts_size = std::clamp(file.value(QStringLiteral("hearts_size"), hearts_size).toFloat(), .5f, 1.f);
    {   // (as the native build's, native/runtime/albw/settings.cpp)
        const bool top = file.value(QStringLiteral("hearts_top"), true).toBool();
        const bool items = file.value(QStringLiteral("show_items"), true).toBool();
        const int counters = std::clamp(file.value(QStringLiteral("counters_place"), 0).toInt(), 0, 2);
        const std::array<int, 4> before{top ? 0 : 3, top ? 3 : 0, items ? 2 : -1, counters == 1 ? 0 : counters == 2 ? 2 : 1};
        static constexpr std::array<const char*, 4> keys{"hud_hearts", "hud_rupees", "hud_items", "hud_counters"};
        for (std::size_t i = 0; i < 4; i++) {
            const int v = file.value(QString::fromLatin1(keys[i]), before[i]).toInt();
            hud_place[i] = v >= -1 && v < 5 ? v : before[i];
        }
    }
    panel_scale = file.value(QStringLiteral("panel_scale"), panel_scale).toFloat();
    fit_pause = file.value(QStringLiteral("fit_pause"), fit_pause).toBool();
    menu_backdrop = file.value(QStringLiteral("menu_backdrop"), menu_backdrop).toFloat();
    control_hints = file.value(QStringLiteral("control_hints"), control_hints).toBool();
    menu_scale = file.value(QStringLiteral("menu_scale"), menu_scale).toFloat();
    show_fps = file.value(QStringLiteral("show_fps"), show_fps).toBool();
    frame_rate = file.value(QStringLiteral("frame_rate"), frame_rate).toInt();
    bloom = std::clamp(file.value(QStringLiteral("bloom"), bloom).toFloat(), 0.f, 1.f);
    hdr = file.value(QStringLiteral("hdr"), hdr).toBool();
    hdr_peak = file.value(QStringLiteral("hdr_peak"), hdr_peak).toFloat();
    hdr_paper = file.value(QStringLiteral("hdr_paper"), hdr_paper).toFloat();
    fxaa = file.value(QStringLiteral("fxaa"), fxaa).toBool();
    smooth_packs = file.value(QStringLiteral("smooth_packs"), smooth_packs).toBool();
    brightness = std::clamp(file.value(QStringLiteral("brightness"), brightness).toFloat(), .5f, 1.5f);
    contrast = std::clamp(file.value(QStringLiteral("contrast"), contrast).toFloat(), .5f, 1.5f);
    saturation = std::clamp(file.value(QStringLiteral("saturation"), saturation).toFloat(), .5f, 1.5f);
    stereo = std::clamp(file.value(QStringLiteral("stereo"), stereo).toInt(), 0, static_cast<int>(StereoNames.size()) - 1);
    stereo_depth = std::clamp(file.value(QStringLiteral("stereo_depth"), stereo_depth).toFloat(), StereoDepthMin, StereoDepthMax);
    stereo_swap = file.value(QStringLiteral("stereo_swap"), stereo_swap).toBool();
    if (std::find(FrameRate::Choices.begin(), FrameRate::Choices.end(), frame_rate) ==
        FrameRate::Choices.end()) {
        frame_rate = 60;
    }
    unlock_galleries = file.value(QStringLiteral("unlock_galleries"), unlock_galleries).toBool();
    unlock_fusion_mode =
        file.value(QStringLiteral("unlock_fusion_mode"), unlock_fusion_mode).toBool();
    unlock_hard_mode = file.value(QStringLiteral("unlock_hard_mode"), unlock_hard_mode).toBool();
    fusion_suit = file.value(QStringLiteral("fusion_suit"), fusion_suit).toBool();
    infinite_energy = file.value(QStringLiteral("infinite_energy"), infinite_energy).toBool();
    stop_timer = file.value(QStringLiteral("stop_timer"), stop_timer).toBool();
    infinite_lives = file.value(QStringLiteral("infinite_lives"), infinite_lives).toBool();
    invincible = file.value(QStringLiteral("invincible"), invincible).toBool();
    max_rupees = file.value(QStringLiteral("max_rupees"), max_rupees).toBool();
    infinite_missiles = file.value(QStringLiteral("infinite_missiles"), infinite_missiles).toBool();
    infinite_aeion = file.value(QStringLiteral("infinite_aeion"), infinite_aeion).toBool();
}

void PlayerSettings::Save(const QString& path) const {
    QSettings file(path, QSettings::IniFormat);
    file.setValue(QStringLiteral("widescreen"), widescreen);
    file.setValue(QStringLiteral("ultrawide"), ultrawide);
    file.setValue(QStringLiteral("camera_zoom"), camera_zoom);
    file.setValue(QStringLiteral("hud_scale"), hud_scale);
    file.setValue(QStringLiteral("hud_opacity"), hud_opacity);
    file.setValue(QStringLiteral("show_minimap"), show_minimap);
    file.setValue(QStringLiteral("minimap_size"), minimap_size);
    file.setValue(QStringLiteral("minimap_opacity"), minimap_opacity);
    file.setValue(QStringLiteral("minimap_brightness"), minimap_brightness);
    file.setValue(QStringLiteral("show_counters"), show_counters);
    file.setValue(QStringLiteral("show_abilities"), show_abilities);
    file.setValue(QStringLiteral("hud_within_16_9"), hud_within_16_9);
    file.setValue(QStringLiteral("show_hud"), show_hud);
    file.setValue(QStringLiteral("hearts_size"), hearts_size);
    file.setValue(QStringLiteral("hud_hearts"), hud_place[0]);
    file.setValue(QStringLiteral("hud_rupees"), hud_place[1]);
    file.setValue(QStringLiteral("hud_items"), hud_place[2]);
    file.setValue(QStringLiteral("hud_counters"), hud_place[3]);
    file.setValue(QStringLiteral("panel_scale"), panel_scale);
    file.setValue(QStringLiteral("fit_pause"), fit_pause);
    file.setValue(QStringLiteral("menu_backdrop"), menu_backdrop);
    file.setValue(QStringLiteral("control_hints"), control_hints);
    file.setValue(QStringLiteral("menu_scale"), menu_scale);
    file.setValue(QStringLiteral("show_fps"), show_fps);
    file.setValue(QStringLiteral("frame_rate"), frame_rate);
    file.setValue(QStringLiteral("bloom"), bloom);
    file.setValue(QStringLiteral("hdr"), hdr);
    file.setValue(QStringLiteral("hdr_peak"), hdr_peak);
    file.setValue(QStringLiteral("hdr_paper"), hdr_paper);
    file.setValue(QStringLiteral("fxaa"), fxaa);
    file.setValue(QStringLiteral("smooth_packs"), smooth_packs);
    file.setValue(QStringLiteral("brightness"), brightness);
    file.setValue(QStringLiteral("contrast"), contrast);
    file.setValue(QStringLiteral("saturation"), saturation);
    file.setValue(QStringLiteral("stereo"), stereo);
    file.setValue(QStringLiteral("stereo_depth"), stereo_depth);
    file.setValue(QStringLiteral("stereo_swap"), stereo_swap);
    file.setValue(QStringLiteral("unlock_galleries"), unlock_galleries);
    file.setValue(QStringLiteral("unlock_fusion_mode"), unlock_fusion_mode);
    file.setValue(QStringLiteral("unlock_hard_mode"), unlock_hard_mode);
    file.setValue(QStringLiteral("fusion_suit"), fusion_suit);
    file.setValue(QStringLiteral("infinite_energy"), infinite_energy);
    file.setValue(QStringLiteral("stop_timer"), stop_timer);
    file.setValue(QStringLiteral("infinite_lives"), infinite_lives);
    file.setValue(QStringLiteral("invincible"), invincible);
    file.setValue(QStringLiteral("max_rupees"), max_rupees);
    file.setValue(QStringLiteral("infinite_missiles"), infinite_missiles);
    file.setValue(QStringLiteral("infinite_aeion"), infinite_aeion);
}
#endif

PlayerSettings PlayerSettings::AsPlayed() const {
    PlayerSettings s = *this;
    if (s.aspect_5_3) s.aspect_4_3 = false;
    if (s.aspect_4_3 || s.aspect_5_3) {   // 4:3 mode: the 3DS's width; 5:3 mode: the 3DS's view (the player's widescreen settings kept for when it is off)
        s.widescreen = s.ultrawide = s.fill_16_10 = false;
    }
    if (!Presentation::original.load(std::memory_order_relaxed)) return s;
    // 3DS mode: the 3DS's 5:3 view at the game's own camera (the screens are video.c's, set by main.c at the start). The
    // two-screen layouts neither squeeze nor zoom the world's draws (albw_single), so a wider view or a zoom would only
    // widen the camera there. The video and texture settings stay the player's.
    s.widescreen = s.ultrawide = s.fill_16_10 = s.aspect_4_3 = false;
    s.camera_zoom = 1.f;
    return s;
}

void PlayerSettings::Publish() const {
    namespace P = Presentation;
    const PlayerSettings s = AsPlayed();
    P::widescreen = s.widescreen;
    P::ultrawide = s.ultrawide;
    P::fill_16_10 = s.fill_16_10;
    P::aspect_4_3 = s.aspect_4_3;
    P::zoom = s.camera_zoom;
    P::wide_culling = s.wide_culling;
    P::hud_scale = s.hud_scale;
    P::hud_opacity = s.hud_opacity;
    P::show_minimap = s.show_minimap;
    P::minimap_size = s.minimap_size;
    P::minimap_opacity = s.minimap_opacity;
    P::minimap_brightness = s.minimap_brightness;
    P::show_counters = s.show_counters;
    P::show_abilities = s.show_abilities;
    P::hud_within_16_9 = s.hud_within_16_9;
    P::show_hud = s.show_hud;
    P::hearts_size = s.hearts_size;
    P::corner_map = s.corner_map;
    P::corner_map_size = s.corner_map_size;
    P::corner_map_opacity = s.corner_map_opacity;
    P::map_pauses = s.map_pauses;
    P::straight_stick = s.straight_stick;
    P::touch_controls = s.touch_controls;
    P::touch_size = s.touch_size;
    P::touch_opacity = s.touch_opacity;
    for (std::size_t i = 0; i < s.hud_place.size(); i++) P::hud_place[i] = s.hud_place[i];
    for (std::size_t i = 0; i < s.tunics.size(); i++) {
        P::tunic_color[i] = Tunic::Target(s.tunics[i], static_cast<int>(i));
        P::cap_color[i] = Tunic::CapTarget(s.caps[i], s.tunics[i], static_cast<int>(i));
    }
    P::coop_enemies = s.online_enemies;
    P::panel_scale = s.panel_scale;
    P::fit_pause = s.fit_pause;
    P::menu_backdrop = s.menu_backdrop;
    P::bloom = s.bloom;
    P::hdr = s.hdr;
    P::hdr_peak = s.hdr_peak;
    P::hdr_paper = s.hdr_paper;
    P::fxaa = s.fxaa;
    P::smooth_packs = s.smooth_packs;
    P::brightness = s.brightness;
    P::contrast = s.contrast;
    P::saturation = s.saturation;
    P::stereo = s.stereo;
    P::stereo_depth = s.stereo_depth;
    P::stereo_swap = s.stereo_swap;
    FrameRate::target = s.frame_rate;
    Cheats::enabled = (s.unlock_galleries ? Cheats::Galleries : 0u) |
                      (s.unlock_fusion_mode ? Cheats::FusionMode : 0u) |
                      (s.unlock_hard_mode ? Cheats::HardMode : 0u) |
                      (s.fusion_suit ? Cheats::FusionSuit : 0u) |
                      (s.infinite_energy ? Cheats::InfiniteEnergy : 0u) |
                      (s.infinite_missiles ? Cheats::InfiniteMissiles : 0u) |
                      (s.infinite_aeion ? Cheats::InfiniteAeion : 0u) |
                      (s.stop_timer ? Cheats::StopTimer : 0u) |
                      (s.infinite_lives ? Cheats::InfiniteLives : 0u) |
                      (s.invincible ? Cheats::Invincible : 0u) |
                      (s.max_rupees ? Cheats::MaxRupees : 0u);
    Cheats::damage_taken = Cheats::DamageChoice(Cheats::DamageTakenChoices, s.damage_taken);
    Cheats::damage_dealt = Cheats::DamageChoice(Cheats::DamageDealtChoices, s.damage_dealt);
}

namespace {
// The Japanese game's letters for the name box (a new file's Rename, which offers the name in kana), from the system's own
// Japanese font, added to the font just loaded. With that game only: they are a few thousand. Windows (Yu Gothic, MS
// Gothic), a Mac, SteamOS and Arch, Debian and Ubuntu, Fedora, Android.
void AddJapaneseLetters(ImGuiIO& io, float size) {
    if (g_release != ALBW_JAPAN) return;
    for (const char* path : {"C:/Windows/Fonts/YuGothM.ttc", "C:/Windows/Fonts/msgothic.ttc", "/System/Library/Fonts/Supplemental/Arial Unicode.ttf",
                             "/usr/share/fonts/noto-cjk/NotoSansCJK-Regular.ttc", "/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc",
                             "/usr/share/fonts/google-noto-sans-cjk-fonts/NotoSansCJK-Regular.ttc", "/system/fonts/NotoSansCJK-Regular.ttc"}) {
        std::error_code error;
        if (!std::filesystem::exists(path, error)) continue;
        ImFontConfig config;
        config.MergeMode = true;
        config.OversampleH = config.OversampleV = 1;
        if (io.Fonts->AddFontFromFileTTF(path, size, &config, io.Fonts->GetGlyphRangesJapanese())) return;
    }
}
}  // namespace

Overlay::Overlay() {
    context = ImGui::CreateContext();
    ImGui::SetCurrentContext(context);
    auto& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.LogFilename = nullptr;
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad;
    io.BackendFlags |= ImGuiBackendFlags_HasGamepad;
    // The game's layout, Nintendo's: its A is the right face button (Xbox B) and chooses, its B
    // the bottom one (Xbox A) and goes back. alinkbetweenscreens gives the pad's choosing button as the
    // right one (overlay_host.cpp PadKeyOf: an Xbox or PlayStation pad chooses with the bottom one).
    io.ConfigNavSwapGamepadButtons = true;
    io.ConfigNavCursorVisibleAuto = true;
    ApplyStyle();

    // A large font, scaled down per frame, stays sharp from 720p to 4K. Bahnschrift first (Windows 10 and later), the
    // menus' face in the other ports (Theme). Linux distributions keep the same fonts in different folders: SteamOS and
    // Arch, Debian and Ubuntu, then Fedora.
    const char* const fonts[] = {"C:/Windows/Fonts/bahnschrift.ttf",
                                 "C:/Windows/Fonts/segoeui.ttf",
                                 "C:/Windows/Fonts/arial.ttf",
                                 "/usr/share/fonts/noto/NotoSans-Regular.ttf",
                                 "/usr/share/fonts/truetype/noto/NotoSans-Regular.ttf",
                                 "/usr/share/fonts/google-noto/NotoSans-Regular.ttf",
                                 "/usr/share/fonts/TTF/DejaVuSans.ttf",
                                 "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
                                 "/usr/share/fonts/dejavu-sans-fonts/DejaVuSans.ttf",
                                 "/system/fonts/Roboto-Regular.ttf"};   // (Android)
    ImFont* font = nullptr;
    for (const char* path : fonts) {
        std::error_code error;
        if (std::filesystem::exists(path, error)) {
            font = io.Fonts->AddFontFromFileTTF(path, font_size);
            if (font) {
                AddJapaneseLetters(io, font_size);
                Theme::title_font = io.Fonts->AddFontFromFileTTF(path, font_size * 2.f);   // the menu's header
                break;
            }
        }
    }
    if (!font) {
        ImFontConfig config;
        config.SizePixels = font_size;
        io.Fonts->AddFontDefault(&config);
        AddJapaneseLetters(io, font_size);
    }
}

Overlay::~Overlay() {
    if (context) {
        ImGui::DestroyContext(context);
    }
}

void Overlay::SetVisible(bool show) {
    if (!show && launcher_active.load()) {
        return;   // the launcher is this menu: it stays open
    }
    visible = show;
    // Input goes back to the game only once the closing button is released (InputBridge).
    if (show) {
        Presentation::block_game_input = true;
    }
    if (!show) {
        // Persist anything changed while the menu was open.
        Act(OverlayAction::Kind::Player);
    }
}

void Overlay::ShowStartupHint() {
    hint_started = Now();
}

void Overlay::StartNamePrompt(const std::string& initial, int max_length) {
    {
        std::scoped_lock lock{mutex};
        name_text.fill(0);
        std::snprintf(name_text.data(), name_text.size(), "%s", initial.c_str());
        name_max = std::clamp(max_length, 1, static_cast<int>(name_text.size()) / 3 - 1);
    }
    name_state = 1;
    SetVisible(true);
}

int Overlay::NamePromptResult(std::string* name) {
    const int state = name_state.load();
    if (state < 2) return 0;
    {
        std::scoped_lock lock{mutex};
        if (name) *name = name_text.data();
    }
    name_state = 0;
    return state == 2 ? 1 : 2;
}

// The name box: the game's question in the menu's look, a field holding the name the game offered (typed with the
// keyboard; on a Steam Deck, Steam + X brings up Steam's keyboard), OK (Enter, A) and Cancel (Esc, B)
void Overlay::DrawNamePrompt(float scale, bool appearing) {
    ImGuiIO& io = ImGui::GetIO();
    const ImVec2 size{560.f * scale, 250.f * scale};
    ImGui::SetNextWindowPos({io.DisplaySize.x * .5f, io.DisplaySize.y * .5f}, ImGuiCond_Always, {.5f, .5f});
    ImGui::SetNextWindowSize(size, ImGuiCond_Always);
    ImGui::Begin("##nameprompt", nullptr, ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoTitleBar |
                 ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings |
                 ImGuiWindowFlags_NoScrollbar);
    {
        ImDrawList* draw = ImGui::GetWindowDrawList();
        const ImVec2 a = ImGui::GetWindowPos(), b{a.x + size.x, a.y + size.y};
        draw->PushClipRectFullScreen();
        Theme::Panel(draw, a, b, 22.f * scale, Theme::PanelTop, Theme::PanelBottom, Theme::Fade(Theme::Cyan, .75f), 1.5f * scale);
        draw->PopClipRect();
    }
    ImGui::PushStyleColor(ImGuiCol_Text, Theme::Cyan);
    ImGui::TextUnformatted("Your name");
    ImGui::PopStyleColor();
    ImGui::Spacing();
    bool ok = false, cancel = false;
    {
        std::scoped_lock lock{mutex};
        if (appearing) ImGui::SetKeyboardFocusHere();
        ImGui::SetNextItemWidth(-FLT_MIN);
        // (name_max counts letters, as the game does: an accented one or a kana takes two or three bytes)
        const auto fit = [](ImGuiInputTextCallbackData* data) {
            int at = 0, letters = 0;
            const int most = *static_cast<const int*>(data->UserData);
            while (at < data->BufTextLen) {
                if ((data->Buf[at] & 0xC0) != 0x80 && ++letters > most) { data->DeleteChars(at, data->BufTextLen - at); break; }
                at++;
            }
            return 0;
        };
        if (ImGui::InputText("##name", name_text.data(), name_text.size(), ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_CallbackEdit, fit, &name_max)) ok = true;
    }
    ImGui::Spacing();
    ImGui::PushStyleColor(ImGuiCol_Text, Theme::TextDim);
    ImGui::TextWrapped("Up to %d letters. Enter or OK keeps it, Esc or Cancel goes back. On a Steam Deck, Steam + X opens a keyboard.", name_max);
    ImGui::PopStyleColor();
    ImGui::Spacing();
    const float half = (ImGui::GetContentRegionAvail().x - ImGui::GetStyle().ItemSpacing.x) * .5f;
    if (ImGui::Button("OK", {half, 0.f})) ok = true;
    ImGui::SameLine();
    if (ImGui::Button("Cancel", {-FLT_MIN, 0.f})) cancel = true;
    if (ImGui::IsKeyPressed(ImGuiKey_Escape) || ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight)) cancel = true;
    ImGui::End();
    if (ok || cancel) {
        {
            std::scoped_lock lock{mutex};
            if (ok && !name_text[0]) ok = false, cancel = true;   // (an empty name: as Cancel)
        }
        name_state = ok ? 2 : 3;
        visible = false;   // (as SetVisible(false), without saving settings: nothing of them changed)
    }
}

void Overlay::SetEmulatorSettings(const EmulatorSettings& settings) {
    std::scoped_lock lock{mutex};
    emulator = settings;
}

void Overlay::SetPlayerSettings(const PlayerSettings& settings) {
    std::scoped_lock lock{mutex};
    player = settings;
    player.Publish();
}

PlayerSettings Overlay::GetPlayerSettings() {
    std::scoped_lock lock{mutex};
    return player;
}

void Overlay::Push(const Event& event) {
    std::scoped_lock lock{mutex};
    events.push_back(event);
}

void Overlay::Key(int key, bool down) {
    Push({Event::Type::Key, key, down, 0.f, 0.f});
}

void Overlay::Analog(int key, bool down, float value) {
    Push({Event::Type::Analog, key, down, value, 0.f});
}

void Overlay::MousePosition(float x, float y) {
    Push({Event::Type::Position, 0, false, x, y});
}

void Overlay::MouseButton(int button, bool down) {
    Push({Event::Type::Button, button, down, 0.f, 0.f});
}

void Overlay::MouseWheel(float delta) {
    Push({Event::Type::Wheel, 0, false, 0.f, delta});
}

void Overlay::Text(const char* utf8) {
    std::scoped_lock lock{mutex};
    while (utf8 && *utf8) {
        unsigned int c = 0;
        const int n = ImTextCharFromUtf8(&c, utf8, nullptr);
        if (n <= 0) break;
        utf8 += n;
        events.push_back({Event::Type::Text, static_cast<int>(c), false, 0.f, 0.f});
    }
}

std::vector<OverlayAction> Overlay::TakeActions() {
    std::scoped_lock lock{mutex};
    return std::exchange(actions, {});
}

void Overlay::Act(OverlayAction::Kind kind, int value, std::string text) {
    std::scoped_lock lock{mutex};
    actions.push_back({kind, emulator, value, std::move(text)});
}

void Overlay::SetLauncher(const LauncherSnapshot& snapshot) {
    {
        std::scoped_lock lock{mutex};
        launcher = snapshot;
    }
    launcher_active = snapshot.active;
    if (snapshot.active) {
        visible = true;
    }
}

void Overlay::SetControls(const ControlsSnapshot& snapshot) {
    std::scoped_lock lock{mutex};
    controls = snapshot;
}

void Overlay::SetMods(const ModsSnapshot& snapshot) {
    std::scoped_lock lock{mutex};
    mods = snapshot;
}

void Overlay::SetRandomizer(const Randomizer::Snapshot& snapshot) {
    std::scoped_lock lock{mutex};
    randomizer = snapshot;
}

void Overlay::SetFps60(int state, const std::string& note, bool installed) {
    std::scoped_lock lock{mutex};
    mods.fps60_state = state;
    mods.fps60_note = note;
    mods.fps60_installed = installed;
}

void Overlay::PlayerChanged(bool layout) {
    std::scoped_lock lock{mutex};
    player.Publish();
    if (layout) {
        actions.push_back({OverlayAction::Kind::Layout, emulator});
    }
}

void Overlay::EmulatorChanged() {
    std::scoped_lock lock{mutex};
    actions.push_back({OverlayAction::Kind::Emulator, emulator});
}

void Overlay::Init(const OverlayHook::VulkanContext& vulkan) {
    ImGui::SetCurrentContext(context);
    LoaderData loader{vulkan.instance, vulkan.get_instance_proc_addr};
    if (!ImGui_ImplVulkan_LoadFunctions(vulkan.api_version, LoadVulkanFunction, &loader)) {
        LOG_ERROR(Frontend, "Settings overlay: Vulkan functions unavailable");
        return;
    }
    ImGui_ImplVulkan_InitInfo info{};
    info.ApiVersion = vulkan.api_version;
    info.Instance = vulkan.instance;
    info.PhysicalDevice = vulkan.physical_device;
    info.Device = vulkan.device;
    info.QueueFamily = vulkan.queue_family;
    info.Queue = vulkan.queue;
    info.RenderPass = vulkan.render_pass;
    if (!vulkan.render_pass) {
        // alinkbetweenscreens draws its presentation with dynamic rendering
        info.UseDynamicRendering = true;
        info.PipelineRenderingCreateInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO_KHR;
        info.PipelineRenderingCreateInfo.colorAttachmentCount = 1;
        info.PipelineRenderingCreateInfo.pColorAttachmentFormats = &vulkan.color_format;
    }
    info.MinImageCount = 2;
    // One spare vertex buffer set beyond the frames the presenter keeps in flight.
    info.ImageCount = std::max(3u, vulkan.image_count + 1);
    info.DescriptorPoolSize = 8;
    info.CheckVkResultFn = CheckResult;
    if (!ImGui_ImplVulkan_Init(&info)) {
        LOG_ERROR(Frontend, "Settings overlay: initialization failed");
        return;
    }
    {
        // Upload the font now; NewFrame would otherwise submit from inside command recording.
        std::scoped_lock lock{*vulkan.queue_mutex};
        ImGui_ImplVulkan_CreateFontsTexture();
    }
    backend_ready = true;
    previous_time = Now();
}

void Overlay::InitOpenGL() {
#ifdef ALBW_OPENGL
    ImGui::SetCurrentContext(context);
    if (!ImGui_ImplOpenGL3_Init("#version 330 core")) {
        LOG_ERROR(Frontend, "Settings overlay: OpenGL initialization failed");
        return;
    }
    opengl = true;
    backend_ready = true;
    previous_time = Now();
#endif
}

void Overlay::Shutdown() {
    if (!backend_ready) {
        return;
    }
    ImGui::SetCurrentContext(context);
#ifdef ALBW_OPENGL
    if (opengl) {
        ImGui_ImplOpenGL3_Shutdown();
        opengl = backend_ready = false;
        return;
    }
#endif
    ImGui_ImplVulkan_Shutdown();
    backend_ready = false;
}

void Overlay::Draw(VkCommandBuffer command, std::uint32_t width, std::uint32_t height) {
    if (!backend_ready || opengl) {
        return;
    }
    BuildFrame(width, height, ImGui_ImplVulkan_NewFrame);
    ImGui_ImplVulkan_RenderDrawData(ImGui::GetDrawData(), command);
}

void Overlay::DrawOpenGL(std::uint32_t width, std::uint32_t height) {
#ifdef ALBW_OPENGL
    if (!backend_ready || !opengl) {
        return;
    }
    BuildFrame(width, height, ImGui_ImplOpenGL3_NewFrame);
    ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
#else
    (void)width;
    (void)height;
#endif
}

/// Over the dark screen while the renderer builds its saved shaders again (native/runtime/pica_vk.c: once after an update whose
/// shaders changed, or a driver update; up to two minutes on a Steam Deck), how far it is
extern "C" int pica_vk_preload_progress(int* done, int* all);
static void DrawShaderBuild(float scale, float width, float height) {
    int done = 0, all = 0;
    if (!pica_vk_preload_progress(&done, &all) || all <= 0) return;
    const float part = std::clamp(static_cast<float>(done) / static_cast<float>(all), 0.f, 1.f);
    auto* draw = ImGui::GetForegroundDrawList();
    ImFont* font = ImGui::GetFont();
    ImFont* big = Theme::title_font ? Theme::title_font : font;
    const float w = std::min(width * .8f, 520.f * scale), pad = 22.f * scale, head = 20.f * scale, num = 44.f * scale, small = 15.f * scale;
    const float bar = 14.f * scale, h = pad * 2.f + head + num + bar + small * 2.f + 26.f * scale;
    const ImVec2 a{(width - w) * .5f, (height - h) * .5f}, b{a.x + w, a.y + h};
    Theme::Panel(draw, a, b, 14.f * scale, Theme::PanelTop, Theme::PanelBottom, Theme::Cyan, std::max(1.f, scale));
    const auto centered = [&](ImFont* f, float size, float y, ImU32 color, const char* s) {
        const ImVec2 t = f->CalcTextSizeA(size, FLT_MAX, 0.f, s);
        draw->AddText(f, size, {(width - t.x) * .5f, y}, color, s);
    };
    float y = a.y + pad;
    centered(big, head, y, Theme::Cyan, "PREPARING SHADERS");
    y += head + 4.f * scale;
    char pct[16];
    std::snprintf(pct, sizeof pct, "%d%%", static_cast<int>(part * 100.f));
    centered(big, num, y, Theme::TextDim, pct);
    y += num + 8.f * scale;
    const ImVec2 ba{a.x + pad, y}, bb{b.x - pad, y + bar};
    draw->AddRectFilled(ba, bb, IM_COL32(18, 10, 5, 255), bar * .5f);
    if (part > 0.f) draw->AddRectFilled(ba, {ba.x + std::max(bar, (bb.x - ba.x) * part), bb.y}, Theme::Cyan, bar * .5f);
    draw->AddRect(ba, bb, Theme::Fade(Theme::Cyan, .55f), bar * .5f, 0, std::max(1.f, scale));
    y += bar + 10.f * scale;
    centered(font, small, y, Theme::Fade(Theme::TextDim, .85f), "Only the first time after an update or a driver update.");
    centered(font, small, y + small + 2.f * scale, Theme::Fade(Theme::TextDim, .85f), "The game starts as soon as this is done.");
}

void Overlay::BuildFrame(std::uint32_t width, std::uint32_t height, void (*new_frame)()) {
    ImGui::SetCurrentContext(context);
    auto& io = ImGui::GetIO();
    io.DisplaySize = {static_cast<float>(width), static_cast<float>(height)};
    const double now = Now();
    io.DeltaTime = static_cast<float>(std::clamp(now - previous_time, 1e-5, .25));
    previous_time = now;

    // The game's own frames: the display refreshes at least twice per frame at 30 FPS.
    const std::uint64_t frames = FrameRate::game_frames.load(std::memory_order_relaxed);
    if (now - fps_started >= 1.0) {
        fps = static_cast<float>(static_cast<double>(frames - fps_frames) / (now - fps_started));
        fps_frames = frames;
        fps_started = now;
    }

    const bool show = visible.load();
    bool pad_pressed = false;   // a controller's button down since the last frame
    {
        std::scoped_lock lock{mutex};
        for (const auto& event : events) {
            switch (event.type) {
            case Event::Type::Key:
                io.AddKeyEvent(static_cast<ImGuiKey>(event.code), event.down);
                pad_pressed |= event.down && event.code >= ImGuiKey_GamepadStart && event.code <= ImGuiKey_GamepadR3;
                break;
            case Event::Type::Analog:
                io.AddKeyAnalogEvent(static_cast<ImGuiKey>(event.code), event.down, event.x);
                break;
            case Event::Type::Position:
                io.AddMousePosEvent(event.x, event.y);
                break;
            case Event::Type::Button:
                io.AddMouseButtonEvent(event.code, event.down);
                break;
            case Event::Type::Wheel:
                io.AddMouseWheelEvent(0.f, event.y);
                break;
            case Event::Type::Text:
                io.AddInputCharacter(static_cast<unsigned int>(event.code));
                break;
            }
        }
        events.clear();
    }
    if (!show) {
        io.ClearInputKeys();
        io.AddMouseButtonEvent(0, false);
    }

    // Sizes follow the view: designed at 1080p, scaled by the menu size setting, and small enough
    // for the 780 x 700 menu to fit in the view with a margin.
    const float scale =
        std::min(std::clamp(static_cast<float>(height) / 1080.f, .6f, 3.f) *
                     GetPlayerSettings().menu_scale,
                 std::min(static_cast<float>(width) / 820.f, static_cast<float>(height) / 740.f));
    static const ImGuiStyle base_style = ImGui::GetStyle();
    ImGui::GetStyle() = base_style;
    ImGui::GetStyle().ScaleAllSizes(scale);
    io.FontGlobalScale = 24.f * scale / font_size;

    // A controller's press shows the focus and acts at once: after the mouse moved over the menu, ImGui hid the focus
    // and took the next press only to show it again (the launcher's Play wanted A twice, 2026-12-05)
    if (pad_pressed) {
        ImGui::GetCurrentContext()->NavCursorVisible = true;
        static const bool trace = std::getenv("PWR_INPUT_TRACE") != nullptr;
        if (trace) std::fprintf(stderr, "overlay: pad press: nav id %08x, window %s, visible %d\n", ImGui::GetCurrentContext()->NavId,
                                ImGui::GetCurrentContext()->NavWindow ? ImGui::GetCurrentContext()->NavWindow->Name : "none", show);
    }
    new_frame();
    ImGui::NewFrame();
    const bool launching = launcher_active.load();   // the launcher: no game behind the menu
    int built = 0, to_build = 0;
    const bool building = !launching && pica_vk_preload_progress(&built, &to_build);   // (nothing to press while the shaders are built)
    if (!launching && !building) {
        DrawHint(scale, static_cast<float>(width), static_cast<float>(height));
    }
    if (!show && !building) {
        DrawControlHints(static_cast<float>(width), static_cast<float>(height));
    }
    if (!show && !launching && !building) {   // phones and tablets: the touch controls
        albw_touchpad_draw(ImGui::GetBackgroundDrawList(), Theme::title_font ? Theme::title_font : ImGui::GetFont());
    }
    if (!launching) DrawCoop(scale, static_cast<float>(width), static_cast<float>(height));
    if (!launching) DrawShaderBuild(scale, static_cast<float>(width), static_cast<float>(height));
    if (const PlayerSettings p = GetPlayerSettings(); p.show_fps && !launching) {
        DrawFps(p, scale, static_cast<float>(width), static_cast<float>(height));
    } else {
        fps_bottom = 0.f;
    }
    if (show) {
        if (!was_visible) {
            ImGui::SetNextWindowFocus();
        }
        if (name_state.load() == 1) DrawNamePrompt(scale, !was_visible);
        else DrawMenu(scale, !was_visible);
    }
    was_visible = show;
    typing.store(show && ImGui::GetIO().WantTextInput);
    ImGui::Render();
}

void Overlay::DrawHint(float scale, float width, float height) {
    const double started = hint_started.load();
    if (started < 0.0) {
        return;
    }
    // Hold while the title comes up, then fade out over two seconds, as in DekUI.
    const float t = static_cast<float>(previous_time - started);
    const float fade = std::clamp((t - 7.f) / 2.f, 0.f, 1.f);
    const float alpha = 1.f - fade * fade * (3.f - 2.f * fade);
    if (alpha <= 0.f) {
        hint_started = -1.0;
        return;
    }
    // aLinkBetweenScreens: the title's own "Press A to Start!" is on the touch screen, which is not shown: the hint says it, with
    // the button of the device in use (ButtonGlyphs::Keys: Enter on the keyboard)
    const std::string hint = ButtonGlyphs::device.load() == ButtonGlyphs::TouchScreen ? "Tap to start        Menu: settings"
                             : ButtonGlyphs::Keys("Press {Choose} to start        F1 or Back + Start: settings");
    const char* label = hint.c_str();
    const float size = 22.f * scale;
    const ImVec2 text = ImGui::GetFont()->CalcTextSizeA(size, FLT_MAX, 0.f, label);
    const float pad = 10.f * scale;
    const ImVec2 pos{18.f * scale + pad, height - 18.f * scale - pad - text.y};
    auto* draw = ImGui::GetForegroundDrawList();
    draw->AddRectFilled({pos.x - pad, pos.y - pad}, {pos.x + text.x + pad, pos.y + text.y + pad},
                        IM_COL32(30, 17, 10, static_cast<int>(200 * alpha)), 6.f * scale);
    draw->AddText(ImGui::GetFont(), size, pos, IM_COL32(255, 247, 230, static_cast<int>(255 * alpha)),
                  label);
    (void)width;
}

// ---- online co-op (native/runtime/coop_net.cpp, albw/coop.cpp) ----
/// A text field chosen with the pad's choosing button starts typing (ImGui types only on the pad's top face button: the
/// Steam Deck's keyboard never came up)
static void ChooseToType() {
    const ImGuiKey choose = ImGui::GetIO().ConfigNavSwapGamepadButtons ? ImGuiKey_GamepadFaceRight : ImGuiKey_GamepadFaceDown;
    if (ImGui::IsItemFocused() && !ImGui::IsItemActive() && ImGui::IsKeyPressed(choose, false)) ImGui::SetKeyboardFocusHere(-1);
}

/// Over the game: the others' names over their Links (an arrow at the edge for one out of view), who came and went, and
/// the room's code while its host waits for someone
void Overlay::DrawCoop(float scale, float width, float height) {
    if (!CoopNet::Active() && coop_notices.empty()) return;
    auto* draw = ImGui::GetBackgroundDrawList();
    ImFont* font = Theme::title_font ? Theme::title_font : ImGui::GetFont();
    const auto text = [&](float size, ImVec2 at, ImU32 color, const std::string& s, float alpha) {
        const ImU32 shade = IM_COL32(20, 10, 4, static_cast<int>(230 * alpha));
        const float o = std::max(1.f, size * .055f);
        for (int i = 0; i < 8; ++i) draw->AddText(font, size, {at.x + o * std::cos(i * .785f), at.y + o * std::sin(i * .785f)}, shade, s.c_str());
        draw->AddText(font, size, at, color, s.c_str());
    };
    const CoopNet::Status st = CoopNet::GetStatus();
    if (GetPlayerSettings().online_names) {
        for (const Coop::Tag& t : Coop::Tags(width, height)) {
            const float size = std::max(height * .031f, 14.f), alpha = t.paused ? .55f : t.on_screen ? 1.f : .8f;
            const std::string label = t.paused ? t.name + " (paused)" : t.name;
            const ImVec2 w = font->CalcTextSizeA(size, FLT_MAX, 0.f, label.c_str());
            // (his tunic's color, lightened so a dark one still reads)
            const auto light = [&](int shift) { const float c = static_cast<float>(t.color >> shift & 255); return static_cast<int>(c + (255.f - c) * .68f); };
            const ImU32 color = IM_COL32(light(16), light(8), light(0), static_cast<int>(255 * alpha));
            const float x = std::clamp(t.x - w.x * .5f, 4.f, std::max(4.f, width - w.x - 4.f)), y = std::clamp(t.on_screen ? t.y - w.y : t.y - w.y * .5f, 4.f, height - w.y - 4.f);
            text(size, {x, y}, color, label, alpha);
            if (!t.on_screen) {   // the way to him
                const float a = std::atan2(t.dy * height, t.dx * width), r = size * .42f;
                const ImVec2 c{x + w.x * .5f + std::cos(a) * (w.x * .5f + size * .7f), y + w.y * .5f + std::sin(a) * (w.y * .5f + size * .5f)};
                const auto at = [&](float d, float k) { return ImVec2{c.x + std::cos(a + d) * r * k, c.y + std::sin(a + d) * r * k}; };
                draw->AddTriangleFilled(at(0.f, 1.f), at(2.5f, 1.f), at(-2.5f, 1.f), color);
            }
        }
    }
    for (std::string s; !(s = CoopNet::TakeNotice()).empty();) coop_notices.push_back({previous_time + 5.0, s});
    while (!coop_notices.empty() && coop_notices.front().first < previous_time) coop_notices.pop_front();
    float y = height * .16f;
    const auto card = [&](const std::string& s, float size, float alpha) {
        const ImVec2 w = font->CalcTextSizeA(size, FLT_MAX, 0.f, s.c_str());
        const float pad = size * .5f;
        const ImVec2 a{(width - w.x) * .5f - pad, y}, b{(width + w.x) * .5f + pad, y + w.y + pad};
        draw->AddRectFilled(a, b, IM_COL32(30, 17, 10, static_cast<int>(205 * alpha)), pad * .5f);
        draw->AddRect(a, b, Theme::Fade(Theme::Cyan, .6f * alpha), pad * .5f, 0, std::max(1.f, scale));
        draw->AddText(font, size, {a.x + pad, a.y + pad * .5f}, IM_COL32(255, 247, 230, static_cast<int>(255 * alpha)), s.c_str());
        y = b.y + pad * .6f;
    };
    if (st.phase == CoopNet::InRoom && st.host && CoopNet::OthersHere() == 0) {
        const std::string& give = st.mode == CoopNet::Address ? st.address : st.code;
        if (!give.empty()) card((st.mode == CoopNet::Address ? "Your address  " : "Room code  ") + give, 22.f * scale, 1.f);
    }
    for (const auto& n : coop_notices) card(n.second, 18.f * scale, static_cast<float>(std::clamp((n.first - previous_time) * 2.0, 0.0, 1.0)));
}

/// The CO-OP tab: this player's name, how to connect, hosting and joining a room (in the game), and who is in it. Returns
/// whether a setting changed.
bool Overlay::DrawCoopTab(PlayerSettings& p, const LauncherSnapshot& l, float label_width, float scale, const std::function<void()>& default_focus) {
    const bool in_launcher = l.active;
    bool changed = false;
    const auto row = [&](const char* label) { Label(label, label_width); ImGui::SetNextItemWidth(-FLT_MIN); };
    const ImVec2 button{-FLT_MIN, 0.f};
    const CoopNet::Status st = CoopNet::GetStatus();
    const auto field = [&](const char* id, const char* hint, std::string& value, int most, ImGuiInputTextFlags flags) {   // kept as typed
        char b[64];
        std::snprintf(b, sizeof b, "%s", value.c_str());
        const bool typed = ImGui::InputTextWithHint(id, hint, b, static_cast<std::size_t>(std::min(most + 1, 64)), flags);
        ChooseToType();
        if (typed) { value = b; changed = true; }
    };
    const auto status_line = [&] {
        if (st.message.empty()) return;
        ImGui::PushTextWrapPos(0.f);
        ImGui::TextColored({1.f, .62f, .4f, 1.f}, "%s", st.message.c_str());
        ImGui::PopTextWrapPos();
    };
    const auto settings = [&] {
        CoopNet::Settings s;
        s.mode = p.online_mode;
        s.listed = p.online_public;
        s.name = p.online_name;
        return s;
    };
    if (st.phase == CoopNet::Off || in_launcher) {
        Note("Play with up to three friends online. Everyone plays their own game; in the same area, you see and hear each other's Link.");
        ImGui::Spacing();
        status_line();   // (why the last room ended: at the top, in sight)
        row("Your name");
        field("##coopname", "Player", p.online_name, CoopNet::kNameMax, 0);
        default_focus();
        row("Connection");
        static constexpr const char* modes[] = {"Private relay", "Direct when possible", "LAN or address"};
        if (ImGui::Combo("##coopmode", &p.online_mode, modes, 3)) changed = true;
        Note(p.online_mode == 0   ? "A room code to give your friends. Play goes through our relay: no router setup, and nobody sees your address."
             : p.online_mode == 1 ? "A room code too, but the players' computers connect to each other where they can: faster, and they can see each other's address."
                                  : "No room service: friends on your network, on a VPN like Tailscale, or with UDP port 24874 forwarded to the host.");
        if (p.online_mode != 2 && !CoopNet::RoomsAvailable()) Note("This build has no room codes: choose LAN or address.");
        row("Names over players");
        changed |= OnOff("##coopnames", &p.online_names);
        row("Co-op save");
        changed |= OnOff("##coopsave", &p.online_save);
        if (in_launcher) {
            Note(p.online_save ? "Play starts your co-op save, apart from your normal one. With friends who play theirs, the story, items, keys, chests, doors and hearts are shared. Your wallet "
                                 "is your own."
                               : "Off: you play your normal save, and nothing of your friends' progress touches it.");
            if (p.online_save) {
                row("Shared enemies");
                changed |= OnOff("##coopenemies", &p.online_enemies);
                Note("Experimental: in the same area you fight the same enemies, and a boss loses what each of you takes from it. Friends need it on too.");
                if (ImGui::Button("Copy my normal save to the co-op save", button)) Act(OverlayAction::Kind::LauncherCoopCopy);
                const std::string& did = l.coop_note;
                Note(did.empty() ? "To go on from where you are, or leave it and start a new file together." : did.c_str());
            }
        } else if (p.online_save != Share::On()) {
            Note(p.online_save ? "Your co-op save is played from the game's next start." : "Your normal save is played from the game's next start.");
        } else {
            Note(p.online_save ? "This is your co-op save: the story, items, keys, chests, doors and hearts are shared with friends who play theirs."
                               : "This is your normal save: nothing of your friends' progress touches it.");
        }
        ImGui::Spacing();
        if (in_launcher) { Note("Host or join a room from this tab in the game: F1, or Back + Start."); return changed; }
        if (ImGui::Button("Host a room", button)) CoopNet::Host(settings());
        if (p.online_mode != 2) {
            row("Show my room in the public list");
            changed |= OnOff("##cooppublic", &p.online_public);
        }
        ImGui::Spacing();
        if (p.online_mode == 2) {
            row("Host's address");
            field("##coopaddress", "192.168.1.20", p.online_address, 60, 0);
        } else {
            row("Room code");
            field("##coopcode", "a friend's code", p.online_code, 7, ImGuiInputTextFlags_CharsUppercase | ImGuiInputTextFlags_CharsNoBlank);
        }
        const std::string to = p.online_mode == 2 ? p.online_address : CoopNet::CleanCode(p.online_code);
        ImGui::BeginDisabled(to.empty());
        if (ImGui::Button("Join", button)) CoopNet::Join(settings(), to);
        ImGui::EndDisabled();
        if (p.online_mode != 2 && CoopNet::RoomsAvailable()) {
            if (ImGui::Button("Join any public room", button)) CoopNet::JoinAny(settings());
            Note("Into whichever public room has space, the fullest first.");
        }
        if (p.online_mode != 2 && CoopNet::RoomsAvailable()) {
            ImGui::Spacing();
            ImGui::SeparatorText("Public rooms");
            const std::vector<CoopNet::Room> rooms = CoopNet::PublicRooms();
            if (rooms.empty()) Note("None right now.");
            for (std::size_t i = 0; i < rooms.size() && i < 20; ++i) {
                char line[96];
                std::snprintf(line, sizeof line, "%s's room    %d of %d players###room%zu", rooms[i].name.c_str(), rooms[i].players, rooms[i].max, i);
                ImGui::BeginDisabled(rooms[i].players >= rooms[i].max);
                if (ImGui::Button(line, button)) CoopNet::Join(settings(), rooms[i].code);
                ImGui::EndDisabled();
            }
        }
        return changed;
    }
    if (st.phase == CoopNet::Connecting) {
        ImGui::TextUnformatted("Connecting...");
        status_line();
        if (ImGui::Button("Cancel", button)) CoopNet::Leave();
        default_focus();
        return changed;
    }
    const std::string& give = st.mode == CoopNet::Address ? st.address : st.code;
    if (!give.empty()) {
        Label(st.mode == CoopNet::Address ? "Your address on this network" : "Room code", label_width);
        ImGui::PushStyleColor(ImGuiCol_Text, ImGui::ColorConvertU32ToFloat4(Theme::Cyan));
        ImGui::SetWindowFontScale(1.35f);
        ImGui::TextUnformatted(give.c_str());
        ImGui::SetWindowFontScale(1.f);
        ImGui::PopStyleColor();
        if (ImGui::Button("Copy it", button)) ImGui::SetClipboardText(give.c_str());
        default_focus();
        if (st.host) Note(st.mode == CoopNet::Address ? "Friends on your network type this; others need your internet address and the port forwarded." : "Friends type this code in their CO-OP tab.");
    }
    status_line();
    ImGui::Spacing();
    ImGui::SeparatorText("Players");
    for (int i = 0; i < CoopNet::kPlayers; ++i) {
        const CoopNet::Player& o = st.players[i];
        if (!o.here) continue;
        Label((o.name + (i == 0 ? " (host)" : "")).c_str(), label_width);
        if (i == st.self) { ImGui::TextUnformatted("You"); continue; }
        const Coop::Where w = Coop::WhereIs(i);
        char area[64] = "In a menu", link[48] = "";
        if (w.same_area) std::snprintf(area, sizeof area, "Here with you");
        else if (w.in_play) albw_area_name(w.course, w.stage + 1, area, sizeof area);
        if (o.ping_ms >= 0) std::snprintf(link, sizeof link, "    %d ms%s%s", o.ping_ms, o.route.empty() ? "" : ", ", o.route.c_str());
        ImGui::Text("%s%s", area, link);
        if (Share::On()) {
            const int with = Share::With(i);
            Label("", label_width);
            Note(with == 1 ? "Shares your progress" : with == 2 ? "Plays another randomizer seed: progress isn't shared" : "Not in their co-op save yet: progress isn't shared");
        }
    }
    if (!Share::On()) Note("You play your normal save, so progress isn't shared. The co-op save is a setting in this tab when you are in no room.");
    ImGui::Spacing();
    if (Share::On()) {
        row("Shared enemies");
        changed |= OnOff("##coopenemies", &p.online_enemies);
    }
    row("Names over players");
    changed |= OnOff("##coopnames", &p.online_names);
    if (ImGui::Button(st.host ? "Close the room" : "Leave the room", button)) CoopNet::Leave();
    (void)scale;
    return changed;
}

void Overlay::DrawControlHints(float width, float height) {
    namespace P = Presentation;
    // (not a menu that no Start press opened: the game's own screen over play, whose buttons are not the pause menu's)
    const bool menu = static_cast<P::Bottom>(P::bottom.load()) == P::Bottom::Menu &&
                      P::panel_visible.load() && !P::menu_unasked.load();
    const auto page = static_cast<P::Page>(P::page.load());
    // The menu's "Menu help text" option turns off every set, touch mode's too. (alinkbetweenscreens has no such option: touch
    // mode's, the only set it shows, is always on.)
#ifdef ALBW_NATIVE
    const bool enabled = true;
#else
    const bool enabled = GetPlayerSettings().control_hints;
#endif
    int set = -1;
    if (enabled && P::touch_mode.load()) {
        set = menu && page == P::Page::MapPins && !P::world_map.load() ? MapPinsTouch : Touch;
    } else if (enabled && menu) {
#ifdef ALBW_NATIVE
        (void)page;   // (alinkbetweenscreens: its menus' buttons are on them; touch mode's alone are named)
#else
        switch (page) {
        case P::Page::PauseMap:
            set = PauseMap;
            break;
        case P::Page::PauseSamus:
            set = PauseSamus;
            break;
        case P::Page::MapPins:
            set = MapPins;
            break;
        case P::Page::FileList:
            set = FileList;
            break;
        case P::Page::FileOpen:
            set = FileOpen;
            break;
        default:
            break;
        }
#endif
    }
    // Fade in and out with the panel, keeping the last set while fading out.
    const float step = ImGui::GetIO().DeltaTime * 6.f;
    hint_alpha = std::clamp(hint_alpha + (set >= 0 ? step : -step), 0.f, 1.f);
    if (set >= 0) {
        hint_set = set;
    }
    const float x1 = static_cast<float>(P::panel_x1.load());
    const float y1 = static_cast<float>(P::panel_y1.load());
    if (hint_alpha <= 0.f || hint_set < 0 || x1 <= 0.f) {
        return;
    }

    // A column beside the panel, sized by the view so it fits in the room the 4:3 panel leaves
    // in a 16:9 view; over the view's corner when the window has no room beside it.
    const float size = std::clamp(height * .026f, 14.f, 72.f);
    const float pad = size * .6f;
    const float gap = size * .5f;
    const float room = width - x1 - 2.f * gap;
    const bool beside = room >= size * 6.f;
    const float box_w = beside ? std::min(room, size * 13.f) : std::min(width - 2.f * gap, size * 15.f);
    const float text_w = box_w - 2.f * pad;
    auto* font = ImGui::GetFont();
    const auto hints = HintSets[hint_set];
    std::vector<std::string> keys;
    for (const auto& hint : hints) {
        keys.push_back(ButtonGlyphs::Keys(hint.keys));
    }
    float box_h = pad * 2.f;
    for (std::size_t i = 0; i < hints.size(); ++i) {
        box_h += font->CalcTextSizeA(size, FLT_MAX, text_w, keys[i].c_str()).y +
                 font->CalcTextSizeA(size, FLT_MAX, text_w, hints[i].action).y + size * .5f;
    }
    box_h -= size * .5f;
    const float x = beside ? x1 + gap : width - gap - box_w;
    float y = std::min(y1, height) - gap - box_h;
    // over the panel (fitted to the window, or a narrow window): above its bottom bar (the touch screen's last
    // 30 of its 240 lines), so the box is not over the buttons there
    const float y0 = static_cast<float>(P::panel_y0.load());
    if (!beside && x < x1 && y1 > y0) {
        y = std::min(y, y0 + (y1 - y0) * (210.f / 240.f) - gap - box_h);
    }

    const auto alpha = [this](int value) { return static_cast<int>(value * hint_alpha); };
    auto* draw = ImGui::GetForegroundDrawList();
    draw->AddRectFilled({x, y}, {x + box_w, y + box_h}, IM_COL32(4, 14, 22, alpha(215)),
                        size * .3f);
    draw->AddRectFilled({x, y + size * .4f}, {x + size * .12f, y + box_h - size * .4f},
                        IM_COL32(60, 170, 220, alpha(255)));
    float line_y = y + pad;
    for (std::size_t i = 0; i < hints.size(); ++i) {
        draw->AddText(font, size, {x + pad, line_y}, IM_COL32(110, 205, 250, alpha(255)),
                      keys[i].c_str(), nullptr, text_w);
        line_y += font->CalcTextSizeA(size, FLT_MAX, text_w, keys[i].c_str()).y;
        draw->AddText(font, size, {x + pad, line_y}, IM_COL32(220, 240, 255, alpha(255)),
                      hints[i].action, nullptr, text_w);
        line_y += font->CalcTextSizeA(size, FLT_MAX, text_w, hints[i].action).y + size * .5f;
    }
}

/// alinkbetweenscreens: a gamepad combo's capture (Quick save, Quick load) counting down to when it takes what is held. `until`
/// is on the host's clock (steady_clock, seconds).
static std::string ComboPrompt(double until, bool brief) {
    const double now =
        std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
    const int left = std::max(0, static_cast<int>(std::ceil(until - now)));
    char text[96];
    std::snprintf(text, sizeof(text),
                  brief ? "Hold the buttons: %d" : "Hold two gamepad buttons or more: %d   (Esc cancels)", left);
    return text;
}

/// The Controls tab's face buttons (2026-12-10, the user: "make a grid for the button layouts on the controller face as
/// well. so X, square, triangle, circle (and their xbox counterpart) ... You can make it generic"): the pad's four in a
/// diamond as the pad in use names them (a PlayStation pad's symbols, an Xbox pad's letters, a Nintendo pad's by
/// position), what each does beside it. Pressing one gives it the next of the game's A, B, X and Y (the one that had it
/// taking its old place). Returns the button pressed (SDL's: 0 bottom, 1 right, 2 left, 3 top), or -1.
int FaceDiamond(const std::array<int, 4>& face, const std::function<std::string(int)>& does) {
    namespace G = ButtonGlyphs;
    const u32 dev = G::device.load();
    ImGuiWindow* window = ImGui::GetCurrentWindow();
    ImDrawList* draw = window->DrawList;
    const float font = ImGui::GetFontSize(), r = std::round(font * 1.25f), step = std::round(r * 2.15f);
    const float label_w = font * 11.f, avail = ImGui::GetContentRegionAvail().x;
    const ImVec2 at = ImGui::GetCursorScreenPos();
    const float h = 2.f * step + 2.f * r + font * .4f;
    const ImVec2 mid{at.x + std::max(label_w + r + font, (avail - 2.f * step) * .5f - font * 4.f), at.y + h * .5f};
    static constexpr ImVec2 dir[4] = {{0.f, 1.f}, {1.f, 0.f}, {-1.f, 0.f}, {0.f, -1.f}};   // bottom, right, left, top
    int pressed = -1;
    const ImU32 ink = ImGui::GetColorU32(ImVec4{1.f, .97f, .9f, 1.f});
    for (int b = 0; b < 4; b++) {
        const ImVec2 c{mid.x + dir[b].x * step, mid.y + dir[b].y * step};
        ImGui::SetCursorScreenPos({c.x - r, c.y - r});
        ImGui::PushID(300 + b);
        if (ImGui::InvisibleButton("face", {2.f * r, 2.f * r}, ImGuiButtonFlags_EnableNav)) pressed = b;
        const bool lit = ImGui::IsItemHovered() || ImGui::IsItemFocused();
        ImGui::PopID();
        draw->AddCircleFilled(c, r, ImGui::GetColorU32(lit ? ImVec4{.42f, .26f, .13f, 1.f} : ImVec4{.20f, .12f, .06f, .95f}), 40);
        draw->AddCircle(c, r, lit ? ImGui::GetColorU32(ImVec4{.93f, .24f, .20f, 1.f}) : ImGui::GetColorU32(ImVec4{1.f, .82f, .16f, .7f}),
                        40, lit ? 3.f : 1.5f);
        // its mark: a PlayStation pad's symbol, else a letter (an Xbox pad's, colored; a Nintendo pad's by position)
        const float m = r * .48f, t = std::max(2.f, r * .14f);
        if (dev == G::PlayStation) {
            switch (b) {
            case 0: {   // cross
                const ImU32 col = ImGui::GetColorU32(ImVec4{.49f, .70f, .95f, 1.f});
                draw->AddLine({c.x - m, c.y - m}, {c.x + m, c.y + m}, col, t);
                draw->AddLine({c.x - m, c.y + m}, {c.x + m, c.y - m}, col, t);
                break;
            }
            case 1: draw->AddCircle(c, m * 1.05f, ImGui::GetColorU32(ImVec4{.95f, .36f, .38f, 1.f}), 32, t); break;   // circle
            case 2: draw->AddRect({c.x - m * .9f, c.y - m * .9f}, {c.x + m * .9f, c.y + m * .9f},                    // square
                                  ImGui::GetColorU32(ImVec4{.88f, .56f, .80f, 1.f}), 0.f, 0, t); break;
            default: draw->AddTriangle({c.x, c.y - m * 1.05f}, {c.x - m * 1.1f, c.y + m * .75f}, {c.x + m * 1.1f, c.y + m * .75f},   // triangle
                                       ImGui::GetColorU32(ImVec4{.30f, .82f, .70f, 1.f}), t); break;
            }
        } else {
            static constexpr const char* xbox[4] = {"A", "B", "X", "Y"};
            static constexpr const char* nintendo[4] = {"B", "A", "Y", "X"};
            static constexpr ImVec4 colors[4] = {{.45f, .80f, .30f, 1.f}, {.93f, .33f, .30f, 1.f}, {.35f, .60f, .95f, 1.f}, {.98f, .80f, .25f, 1.f}};
            const char* letter = dev == G::Nintendo ? nintendo[b] : xbox[b];
            const ImU32 col = dev == G::Nintendo ? ink : ImGui::GetColorU32(colors[b]);
            const float size = font * 1.25f;
            const ImVec2 ts = ImGui::GetFont()->CalcTextSizeA(size, FLT_MAX, 0.f, letter);
            draw->AddText(ImGui::GetFont(), size, {c.x - ts.x * .5f, c.y - ts.y * .5f}, col, letter);
        }
        // what it does, beside it (outside the diamond: the left one's at its left)
        const std::string text = does(face[static_cast<std::size_t>(b)]);
        const ImVec2 ts = ImGui::CalcTextSize(text.c_str());
        const ImVec2 tp = b == 2 ? ImVec2{c.x - r - font * .6f - ts.x, c.y - ts.y * .5f} : ImVec2{c.x + r + font * .6f, c.y - ts.y * .5f};
        draw->AddText(tp, lit ? ImGui::GetColorU32(ImVec4{1.f, .82f, .16f, 1.f}) : ink, text.c_str());
    }
    ImGui::SetCursorScreenPos({at.x, at.y + h});
    ImGui::Dummy({avail, 0.f});
    return pressed;
}

bool Overlay::DrawControls(PlayerSettings& p, float scale, float label_width,
                           const std::function<void()>& default_focus) {
    bool player_changed = false;
    ControlsSnapshot snapshot;
    {
        std::scoped_lock lock{mutex};
        snapshot = controls;
    }
    // One page that scrolls as a whole, in sections (2026-11-14, the user: "the controls is not right. I can't really see
    // much of what I'm seeing when I scroll down on the page": the bindings scrolled in a region two rows high, between
    // the options above and the reference below)
    const bool native = snapshot.profile == "alinkbetweenscreens";
    if (!native) ImGui::TextDisabled("Profile: %s", snapshot.profile.c_str());
    Section("LAYOUT");
    const float half = (ImGui::GetContentRegionAvail().x - ImGui::GetStyle().ItemSpacing.x) / 2.f;
    ImGui::BeginDisabled(!snapshot.controller_connected);
    if (ImGui::Button("Gamepad layout", {half, 0.f})) {
        Act(OverlayAction::Kind::GamepadLayout);
    }
    ImGui::EndDisabled();
    if (snapshot.controller_connected) default_focus();
    ImGui::SameLine();
    if (ImGui::Button("Keyboard layout", {half, 0.f})) {
        Act(OverlayAction::Kind::KeyboardLayout);
    }
    if (!snapshot.controller_connected) default_focus();   // (focus stays off a disabled button)
    // aLinkBetweenScreens: what each face button does, in play and in the game's menus alike
    if (snapshot.face_option) {
        Section("FACE BUTTONS");
        const auto does = [&](int control) -> std::string {
            switch (control) {
            case 0: return "A: action, choose";
            case 1: return "B: sword, back";
            case 2: return "X: item";
            case 3: return "Y: item";
            case -1: return "Nothing";
            }
            for (const auto& row : snapshot.rows) if (row.id == control) return row.label;
            return "Another button";
        };
        const int b = FaceDiamond(snapshot.face, does);
        if (b >= 0) {
            const int now = snapshot.face[static_cast<std::size_t>(b)];
            const int next = now >= 0 && now < 4 ? (now + 1) % 4 : 0;
            {
                std::scoped_lock lock{mutex};   // (shown at once; the host swaps the bindings and refreshes)
                for (auto& f : controls.face) if (f == next) f = now;
                controls.face[static_cast<std::size_t>(b)] = next;
            }
            Act(OverlayAction::Kind::FaceButton, b << 8 | next);
        }
        const float third = (ImGui::GetContentRegionAvail().x - ImGui::GetStyle().ItemSpacing.x) / 2.f;
        const bool nintendo = ButtonGlyphs::device.load() == ButtonGlyphs::Nintendo;   // (#29: by its letters; input.c face_auto)
        if (ImGui::Button(nintendo ? "Default (by the pad's letters)" : "Default (A at the bottom)", {third, 0.f})) {
            Act(OverlayAction::Kind::FaceButton, OverlayAction::FaceDefault);
        }
        ImGui::SameLine();
        if (ImGui::Button("As on the 3DS (A at the right)", {third, 0.f})) {
            Act(OverlayAction::Kind::FaceButton, OverlayAction::Face3ds);
        }
        Note(ButtonGlyphs::Keys("Press a button above to change what it does (the button that did that takes its old "
                                "job). The game's menus follow it as play does: the button for A chooses in menus and "
                                "talks, picks up and reads in play; the one for B goes back and swings the sword. This "
                                "settings menu always chooses with {MenuChoose} and goes back with {MenuBack}.").c_str());
        Section("OPTIONS");
    }
    // aLinkBetweenScreens: the 3DS D-pad on the right stick, the pad's D-pad moving Link as the left stick does (the right
    // stick moves the touch screen's pointer whenever that shows, either way)
    if (snapshot.right_stick_option) {
        bool on = snapshot.right_stick_dpad;
        if (OnOff("3DS D-pad on the right stick (the D-pad moves Link); on by default", &on)) {
            Act(OverlayAction::Kind::RightStickDpad, on ? 1 : 0);
        }
    }
    // aLinkBetweenScreens: the 5 degrees the game turns the stick by left out (#44; Presentation::straight_stick)
    player_changed |= OnOff("Straight movement: Link walks exactly where you push", &p.straight_stick);
    Note("The 3DS game turns the stick about 5 degrees, so pushing straight up walks Link up and a little to the left. "
         "On, up is straight up, with a controller or the keyboard. Off by default, as on the 3DS.");
    // aLinkBetweenScreens: the controller's rumble (the 3DS has none: albw-native's cues, from what happens to Link, the
    // camera's shakes and the game's actions), and its heartbeat while the hearts run low
    if (snapshot.rumble_option) {
        static const char* const levels[] = {"Off", "Low", "Medium", "High"};
        int level = std::clamp(snapshot.rumble_level, 0, 3);
        Label("Rumble", label_width);
        ImGui::SetNextItemWidth(-FLT_MIN);
        if (ImGui::SliderInt("##rumble", &level, 0, 3, levels[std::clamp(level, 0, 3)])) {
            Act(OverlayAction::Kind::RumbleLevel, level);
        }
        bool beat = snapshot.rumble_heartbeat;
        if (OnOff("Heartbeat rumble while the hearts are low", &beat)) {
            Act(OverlayAction::Kind::RumbleHeartbeat, beat ? 1 : 0);
        }
    }
    // alinkbetweenscreens (#35): the triggers are buttons like the others below; how far one is pulled before it counts. It shows
    // at once and is saved when let go.
    if (snapshot.trigger_option) {
        int press = snapshot.trigger_press;
        Label("Trigger press point", label_width);
        ImGui::SetNextItemWidth(-FLT_MIN);
        if (ImGui::SliderInt("##triggerpress", &press, 10, 90, "%d%% of its travel")) {
            std::scoped_lock lock{mutex};
            controls.trigger_press = press;
        }
        if (ImGui::IsItemDeactivatedAfterEdit()) {
            Act(OverlayAction::Kind::TriggerPress, press);
        }
        // aLinkBetweenScreens: the left stick's dead zone (round), shown at once and saved when let go
        int dead = snapshot.stick_deadzone;
        Label("Stick dead zone", label_width);
        ImGui::SetNextItemWidth(-FLT_MIN);
        if (ImGui::SliderInt("##stickdead", &dead, 0, 30, "%d%% of its travel")) {
            std::scoped_lock lock{mutex};
            controls.stick_deadzone = dead;
        }
        if (ImGui::IsItemDeactivatedAfterEdit()) {
            Act(OverlayAction::Kind::StickDeadzone, dead);
        }
    }

    // The reference, at the page's end: aLinkBetweenScreens names the keys or buttons of the device in use (ButtonGlyphs::Keys).
    std::vector<std::string> reference;
    if (native) {
        reference = {
            ButtonGlyphs::Keys("Move: {Stick}        Action, merge: {A}        Sword: {B}        Items: {X} {Y}"),
            ButtonGlyphs::Keys("Items: {Select}        Gear: {Gear}        Pause: {Start}        {L}, {R}: as the game uses them"),
            ButtonGlyphs::Keys("The touch screen (the map, its pins) over the view: {ZL}; {ZL} or {B} puts it away"),
            ButtonGlyphs::Keys("Its pointer: the right stick (with the map up, either stick); touch: {ZR} (with the map up, {A})"),
            ButtonGlyphs::Keys("Settings: {Close}        Fullscreen: F11"),
            "Fast-forward, held: the right stick's click, or G",
        };
        // the game's menus choose and go back with the buttons bound to its A and B (albw/glyphs.cpp), as in play
        const u32 dev = ButtonGlyphs::device.load();
        if (dev == ButtonGlyphs::Xbox || dev == ButtonGlyphs::PlayStation || dev == ButtonGlyphs::Nintendo) {
            reference.push_back(ButtonGlyphs::Keys("In the game's menus: {Choose} chooses, {Back} goes back        "
                                                   "This menu: {MenuChoose}, {MenuBack}"));
            if (snapshot.right_stick_dpad) {
                reference.push_back("The 3DS D-pad: the right stick        The D-pad moves Link, as the left stick");
            }
        } else if (dev == ButtonGlyphs::Keyboard) {
            reference.push_back("The touch screen: click it with the mouse");
        }
        if (dev == ButtonGlyphs::TouchScreen) {   // (nothing to press a key with)
            reference = {
                "Move: the stick at the left, wherever your finger lands        Action, merge: A        Sword: B        Items: X Y",
                "Items, Map, Gear: their buttons        Pause: Start        L, R: as the game uses them",
                "The map, Items, Gear and the game's other menus: touch them",
                "Settings: Menu, or Android's Back",
            };
        }
    } else {
        reference = {
            "Action: A        Sword: B        Items: X, Y        Items menu: Select        The map: ZL        Gear: LT",
            "Settings: F1 or Back + Start        Fullscreen: F11",
        };
    }
    const auto bind_row = [&](const ControlsSnapshot::Row& row) {
        ImGui::PushID(row.id);
        Label(row.label.c_str(), label_width);
        if (snapshot.capturing == row.id) {
            const std::string prompt = row.id >= ControlsSnapshot::ComboRow ? ComboPrompt(snapshot.combo_until, false)
                                       : row.id >= 100 ? "Move a stick...   (Esc cancels)"
                                                       : "Press a button, trigger or key...   (Esc cancels)";
            // The same ID whatever the label, so focus stays on the row while it changes.
            ImGui::PushStyleColor(ImGuiCol_Button, ImGui::GetStyleColorVec4(ImGuiCol_ButtonActive));
            if (ImGui::Button((prompt + "###bind").c_str(), {-FLT_MIN, 0.f})) {
                Act(OverlayAction::Kind::CancelBind);
            }
            ImGui::PopStyleColor();
        } else if (ImGui::Button((row.binding + "###bind").c_str(), {-FLT_MIN, 0.f})) {
            Act(OverlayAction::Kind::Bind, row.id);
        }
        ImGui::PopID();
    };
    Section("BUTTONS");
    for (const auto& row : snapshot.rows) {
        if (row.id < ControlsSnapshot::ComboRow) bind_row(row);
    }
    if (native) {
        Section("QUICK SAVE AND LOAD");
        for (const auto& row : snapshot.rows) {
            if (row.id >= ControlsSnapshot::ComboRow) bind_row(row);
        }
    }
    Section("REFERENCE");
    for (const auto& line : reference) {
        Note(line.c_str());
    }
    return player_changed;
}

ModsSnapshot Overlay::ModsCopy() {
    std::scoped_lock lock{mutex};
    return mods;
}

bool Overlay::ModsTabShown() const {
    return was_visible && (tab == 5 || tab == 6);   // DrawMenu's Mods and Textures
}

void Overlay::ChangeMods(OverlayAction::Kind kind, int value,
                         const std::function<void(ModsSnapshot&)>& edit) {
    std::scoped_lock lock{mutex};
    edit(mods);
    actions.push_back({kind, emulator, value});
}

int Overlay::DrawModList(const ModsSnapshot& snapshot,
                         std::vector<ModsSnapshot::Entry> ModsSnapshot::*list,
                         OverlayAction::Kind toggle, OverlayAction::Kind up,
                         OverlayAction::Kind down, const std::function<void()>& default_focus) {
    const auto& entries = snapshot.*list;
    const int count = static_cast<int>(entries.size());
    for (int i = 0; i < count; ++i) {
        const auto& entry = entries[i];
        // By name, so the cursor stays with an entry as it moves.
        ImGui::PushID(entry.name.c_str());
        bool enabled = entry.enabled;
        if (OnOff(entry.name.c_str(), &enabled)) {
            ChangeMods(toggle, i,
                       [list, i, enabled](ModsSnapshot& m) { (m.*list)[i].enabled = enabled; });
        }
        if (i == 0) {
            default_focus();
        }
        // The details follow the name when they fit before the arrows, else go under it.
        const auto& style = ImGui::GetStyle();
        const float arrows_x =
            ImGui::GetContentRegionMax().x - ImGui::GetFrameHeight() * 2.f - style.ItemSpacing.x;
        ImGui::SameLine();
        const float detail_end =
            ImGui::GetCursorPosX() + ImGui::CalcTextSize(entry.detail.c_str()).x;
        const bool beside = detail_end + style.ItemSpacing.x <= arrows_x;
        if (beside) {
            ImGui::TextDisabled("%s", entry.detail.c_str());
            ImGui::SameLine();
        }
        ImGui::SameLine(std::max(ImGui::GetCursorPosX(), arrows_x));
        ImGui::BeginDisabled(i == 0);
        if (ImGui::ArrowButton("##up", ImGuiDir_Up)) {
            ChangeMods(up, i, [list, i](ModsSnapshot& m) {
                std::swap((m.*list)[i], (m.*list)[i - 1]);
            });
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        ImGui::BeginDisabled(i + 1 == count);
        if (ImGui::ArrowButton("##down", ImGuiDir_Down)) {
            ChangeMods(down, i, [list, i](ModsSnapshot& m) {
                std::swap((m.*list)[i], (m.*list)[i + 1]);
            });
        }
        ImGui::EndDisabled();
        if (!beside) {
            const float indent = ImGui::GetFrameHeight() + style.ItemInnerSpacing.x;
            ImGui::Indent(indent);
            ImGui::PushTextWrapPos(arrows_x - style.ItemSpacing.x);
            Note(entry.detail.c_str());
            ImGui::PopTextWrapPos();
            ImGui::Unindent(indent);
        }
        ImGui::PopID();
    }
    return count;
}

void Overlay::DrawModsFooter(const ModsSnapshot& snapshot, const char* note) {
    if (snapshot.restart_needed) {
        ImGui::TextColored({.53f, .89f, .6f, 1.f}, "Restart the game to load the changes.");
        ImGui::SameLine();
        if (ImGui::SmallButton("Restart now")) {
            Act(OverlayAction::Kind::Restart);
            SetVisible(false);
        }
    } else {
        Note(note);
    }
}

// Link's tunics and their caps: a color each (albw/tunic_colors.h), shown at once in the game
bool Overlay::DrawTunics(PlayerSettings& p, float label_width, const std::function<void()>& default_focus) {
    bool changed = false;
    const auto swatch = [](std::uint32_t rgb) {
        const float size = ImGui::GetTextLineHeight();
        const ImVec2 at = ImGui::GetCursorScreenPos();
        ImGui::GetWindowDrawList()->AddRectFilled(at, {at.x + size * 1.6f, at.y + size},
                                                  IM_COL32(rgb >> 16 & 255, rgb >> 8 & 255, rgb & 255, 255), size * .2f);
        ImGui::Dummy({size * 1.6f, size});
        ImGui::SameLine();
    };
    // one choice: slot 0 to 2 the tunics', 3 to 5 the caps'; own: the game's color, about; shown: what it shows now
    const auto choose = [&](const char* label, Tunic::Choice& c, int slot, std::uint32_t own, std::uint32_t shown, std::uint32_t tunic) {
        ImGui::PushID(slot);
        Label(label, label_width);
        ImGui::SetNextItemWidth(-FLT_MIN);
        if (ImGui::BeginCombo("##color", Tunic::NameOf(c.pick), ImGuiComboFlags_HeightLarge)) {
            for (int pick = slot < 3 ? Tunic::Default : Tunic::Same; pick < Tunic::Count; ++pick) {
                ImGui::PushID(pick);
                const ImVec2 start = ImGui::GetCursorPos();
                if (ImGui::Selectable("##pick", pick == c.pick) && pick != c.pick) {
                    if (pick == Tunic::Custom) {
                        c.rgb = (shown ? shown : own) & 0xFFFFFFu;   // (from the color shown so far)
                    }
                    c.pick = pick;
                    changed = true;
                }
                if (pick == c.pick) {
                    ImGui::SetItemDefaultFocus();
                }
                ImGui::SetCursorPos(start);
                if (pick != Tunic::Random) {
                    swatch(pick == Tunic::Same ? tunic : pick == Tunic::Default ? own : pick == Tunic::Custom ? c.rgb
                                               : Tunic::Colors[static_cast<std::size_t>(pick - 1)].rgb);
                }
                ImGui::TextUnformatted(Tunic::NameOf(pick));
                ImGui::PopID();
            }
            ImGui::EndCombo();
        }
        if (slot == 0) {
            default_focus();
        }
        if (c.pick == Tunic::Custom) {
            Label("", label_width);
            ImGui::SetNextItemWidth(-FLT_MIN);
            float rgb[3] = {(c.rgb >> 16 & 255) / 255.f, (c.rgb >> 8 & 255) / 255.f, (c.rgb & 255) / 255.f};
            if (ImGui::ColorEdit3("##custom", rgb, ImGuiColorEditFlags_PickerHueWheel)) {
                const auto byte = [](float v) { return static_cast<std::uint32_t>(std::clamp(v, 0.f, 1.f) * 255.f + .5f); };
                c.rgb = byte(rgb[0]) << 16 | byte(rgb[1]) << 8 | byte(rgb[2]);
                changed = true;
            }
        }
        ImGui::PopID();
    };
    Section("LINK'S TUNICS");
    for (int i = 0; i < 3; ++i) {
        const auto at = static_cast<std::size_t>(i);
        const std::uint32_t tunic = Tunic::Target(p.tunics[at], i), cap = Tunic::CapTarget(p.caps[at], p.tunics[at], i);
        const bool worn = Presentation::tunic_worn.load(std::memory_order_relaxed) == i + 1;
        choose(worn ? (std::string(Tunic::Names[at]) + " (worn)").c_str() : Tunic::Names[at], p.tunics[at], i, Tunic::Own[at], tunic, 0);
        choose("Its cap", p.caps[at], i + 3, Tunic::Own[at], cap, tunic ? tunic : Tunic::Own[at]);
    }
    Note("Shown at once, with a texture pack too: on Link, in his paintings on the walls, on the map and the Gear screen. "
         "Random is another color each time you play.");
    return changed;
}

// The randomizer: rickfay's program, downloaded and run by the launcher (launcher.cpp), its options and the seeds made
void Overlay::DrawRandomizer(float label_width) {
    Randomizer::Snapshot r;
    {
        std::scoped_lock lock{mutex};
        r = randomizer;
    }
    if (!r.option || (r.option == 2 && r.active.empty())) return;
    Section("RANDOMIZER");
    const auto title = [&](const std::string& folder) {
        for (const auto& s : r.seeds) if (s.folder == folder) return s.title;
        return folder;
    };
    if (r.option == 2) {   // in the game: the seed played; another, or none, is the launcher's
        Label("Seed", label_width);
        ImGui::AlignTextToFramePadding();
        ImGui::TextWrapped("%s", title(r.active).c_str());
        Note("This game has its own saves. To play another seed or the normal game, quit to the launcher.");
        if (r.archipelago) {
            Label("Archipelago", label_width);
            ImGui::AlignTextToFramePadding();
            ImGui::TextUnformatted(r.archipelago == 2 ? "The client is connected" : "The client isn't connected");
            if (r.archipelago == 1) Note("Start its A Link Between Worlds client on this computer. What you find meanwhile is sent once it's connected.");
        }
        return;
    }
    if (r.option == 3) {
        Note(r.seeds.empty() ? "Only for the USA game: choose it as the game file (the Game tab) to make seeds."
                             : "Only for the USA game: choose it as the game file (the Game tab) to make seeds or play yours. They are kept.");
        return;
    }
    Note("Puts every item somewhere else, for a new game each time. Made by rickfay and the ALBW Randomizer's "
         "contributors; downloaded from their page the first time (1.3 MB).");
    if (!r.seeds.empty()) {
        Label("Game to play", label_width);
        ImGui::SetNextItemWidth(-FLT_MIN);
        if (ImGui::BeginCombo("##randomizer_play", r.active.empty() ? "The normal game" : title(r.active).c_str())) {
            if (ImGui::Selectable("The normal game", r.active.empty()) && !r.active.empty()) Act(OverlayAction::Kind::RandomizerUse, 0, "");
            for (const auto& s : r.seeds) {
                ImGui::PushID(s.folder.c_str());
                if (ImGui::Selectable(s.title.c_str(), s.folder == r.active) && s.folder != r.active) Act(OverlayAction::Kind::RandomizerUse, 0, s.folder);
                ImGui::PopID();
            }
            ImGui::EndCombo();
        }
        Note("Each seed has its own saves and its own quick save: begin a new file in it. Your normal saves stay as they are.");
    }
    ImGui::BeginDisabled(r.state == 1);
    Label("New seed", label_width);
    ImGui::SetNextItemWidth(-FLT_MIN);
    ImGui::InputTextWithHint("##randomizer_seed", "Any (or type a number to share one)", randomizer_seed.data(), randomizer_seed.size(),
                             ImGuiInputTextFlags_CharsDecimal);
    Label("Options", label_width);
    OnOff("##randomizer_options", &randomizer_options);
    if (randomizer_options) {
        bool changed = false;
        for (int i = 0; i < Randomizer::OptionCount; ++i) {
            const Randomizer::Option& o = Randomizer::Options[i];
            int& v = r.values[static_cast<std::size_t>(i)];
            if (o.group) {
                ImGui::Spacing();
                ImGui::TextDisabled("%s", o.group);
            }
            ImGui::PushID(i);
            Label(o.label, label_width);
            bool now = false;
            if (o.kind == Randomizer::Kind::Toggle) {
                bool on = v != 0;
                now = OnOff("##value", &on);
                v = on ? 1 : 0;
            } else if (o.kind == Randomizer::Kind::Number) {
                ImGui::SetNextItemWidth(-FLT_MIN);
                now = ImGui::SliderInt("##value", &v, o.low, o.high);
            } else {
                ImGui::SetNextItemWidth(-FLT_MIN);
                if (ImGui::BeginCombo("##value", Randomizer::Nth(o.names, v).c_str())) {
                    for (int n = 0; n < Randomizer::CountOf(o.names); ++n) {
                        if (ImGui::Selectable(Randomizer::Nth(o.names, n).c_str(), n == v)) {
                            v = n;
                            now = true;
                        }
                    }
                    ImGui::EndCombo();
                }
            }
            if (now) {
                Randomizer::Agree(r.values, i);
                changed = true;
            }
            if (o.note) Note(o.note);
            ImGui::PopID();
        }
        if (ImGui::Button("Usual options", {-FLT_MIN, 0.f})) {
            r.values = Randomizer::Standard();
            changed = true;
        }
        if (changed) {
            std::string text;
            for (const int v : r.values) text += (text.empty() ? "" : ",") + std::to_string(v);
            {
                std::scoped_lock lock{mutex};
                randomizer.values = r.values;
            }
            Act(OverlayAction::Kind::RandomizerOptions, 0, text);
        }
    }
    ImGui::EndDisabled();
    const auto working = [&] {
        const auto& style = ImGui::GetStyle();
        const float cancel = ImGui::CalcTextSize("Cancel").x + style.FramePadding.x * 2.f;
        ImGui::ProgressBar(std::max(0.f, r.progress), {ImGui::GetContentRegionAvail().x - cancel - style.ItemSpacing.x, 0.f}, r.note.c_str());
        ImGui::SameLine();
        if (ImGui::Button("Cancel##randomizer", {cancel, 0.f})) Act(OverlayAction::Kind::RandomizerCancel);
    };
    if (r.state == 1 && !r.added) {
        working();
    } else {
        ImGui::BeginDisabled(r.state == 1);
        if (ImGui::Button("Make a seed", {-FLT_MIN, 0.f})) Act(OverlayAction::Kind::RandomizerMake, 0, randomizer_seed.data());
        ImGui::EndDisabled();
        if (!r.note.empty() && !r.added) Note(r.note.c_str());
        if (ImGui::Button("Its page: github.com/rickfay/z17-randomizer", {-FLT_MIN, 0.f})) Act(OverlayAction::Kind::RandomizerPage);
    }
    Section("ARCHIPELAGO");
    Note("Plays your part of a multiworld, where your items are in other players' games and theirs in yours. It needs Archipelago "
         "and its A Link Between Worlds add-on, by randomsalience, on this computer. Open your .apalbw file with Archipelago: it "
         "makes a .zip beside it. Add that here, press Play, and connect in the client Archipelago opened. In English only.");
    if (r.state == 1 && r.added) {
        working();
    } else {
        ImGui::BeginDisabled(r.state == 1);
        // What came of it is below the button, often past the panel's end: the page moves up to show it
        static bool pressed = false;
        static std::string before;
        if (ImGui::Button("Add an Archipelago game...", {-FLT_MIN, 0.f})) {
            pressed = true;
            before = r.added ? r.note : std::string{};
            Act(OverlayAction::Kind::ArchipelagoAdd);
        }
        ImGui::EndDisabled();
        if (!r.note.empty() && r.added) {
            Note(r.note.c_str());
            if (pressed && r.state != 1 && r.note != before) {
                ImGui::SetScrollHereY(1.f);
                pressed = false;
            }
        }
    }
    if (ImGui::Button("Its page: github.com/randomsalience/albw-archipelago", {-FLT_MIN, 0.f})) Act(OverlayAction::Kind::ArchipelagoPage);
}

void Overlay::DrawGameMods(const std::function<void()>& default_focus) {
    const ModsSnapshot snapshot = ModsCopy();
    Note("Game mods, as 3DS emulators take them: romfs, exefs, code patches. The first one listed "
         "wins where mods overlap.");
    // Below the list: the folder button and a line about restarting.
    const char* const mods_note = "Mods load when the game starts.";
    // alinkbetweenscreens: AlonBorodAHub's 60 FPS patch made into a mod here (launcher.cpp: downloaded from its GitHub, the
    // executable header from the player's own game file)
    const bool fps60_row = snapshot.fps60_option != 0;
    const std::string fps60_text =
        snapshot.fps60_state == 2 || snapshot.fps60_state == 3 ? snapshot.fps60_note
        : "The game draws 60 frames a second (its play stays at 30); the FPS above fill in between. A preview by "
          "AlonBorodAHub, downloaded from its GitHub. Save states made with it on load only with it on.";
    const float fps60_height =
        fps60_row ? ImGui::GetFrameHeightWithSpacing() + NoteHeight(fps60_text.c_str()) : 0.f;
    const float footer =
        ImGui::GetFrameHeightWithSpacing() + fps60_height +
        (snapshot.restart_needed ? ImGui::GetTextLineHeightWithSpacing() : NoteHeight(mods_note));
    const float height = std::max(ImGui::GetFrameHeightWithSpacing() * 2.f,
                                  ImGui::GetContentRegionAvail().y - footer);
    ImGui::BeginChild("##mods", {0.f, height}, ImGuiChildFlags_NavFlattened);
    if (snapshot.mods.empty()) {
        ImGui::TextWrapped("No mods yet. Put each mod in its own folder in %s",
                           snapshot.mod_folder.c_str());
    }
    const int count = DrawModList(snapshot, &ModsSnapshot::mods, OverlayAction::Kind::GameMod,
                                  OverlayAction::Kind::GameModUp, OverlayAction::Kind::GameModDown,
                                  default_focus);
    ImGui::EndChild();

#if !defined(__ANDROID__) && !defined(__SWITCH__)   // alinkbetweenscreens's Android app: the folder above, reached from a PC over USB
    if (ImGui::Button("Open the mods folder", {-FLT_MIN, 0.f})) {
        Act(OverlayAction::Kind::GameModsFolder);
    }
#endif
    if (count == 0) {
        default_focus();
    }
    if (fps60_row) {
        if (snapshot.fps60_state == 1) {
            ImGui::ProgressBar(-1.f * static_cast<float>(ImGui::GetTime()), {-FLT_MIN, 0.f}, snapshot.fps60_note.c_str());
        } else if (ImGui::Button(snapshot.fps60_installed ? "Install the 60 FPS patch by AlonBorodAHub again"
                                                          : "Install the 60 FPS patch by AlonBorodAHub (3 KB)",
                                 {-FLT_MIN, 0.f})) {
            Act(OverlayAction::Kind::Fps60Install, 1);
        }
        Note(fps60_text.c_str());
    }
    DrawModsFooter(snapshot, mods_note);
}

void Overlay::DrawTexturePacks(float label_width, const std::function<void()>& default_focus) {
    const ModsSnapshot snapshot = ModsCopy();
    Note("Texture packs: the first one listed wins where packs overlap.");
    // Below the list: the folder button, two options and a line about restarting.
    const char* const packs_note =
        "Packs load when the game starts. Dumps go to user/dump/textures.";
    // alinkbetweenscreens, while dumping (#64): how many so far, and a button to their folder
    char dump_note[160] = "";
    if (snapshot.dump && !snapshot.dump_folder.empty()) {
        std::snprintf(dump_note, sizeof(dump_note), "%u textures dumped so far, as the game draws them.", snapshot.dumped);
    }
    const float footer =
#ifdef __ANDROID__
        ImGui::GetFrameHeightWithSpacing() * 3.f + (*dump_note ? NoteHeight(dump_note) : 0.f) +
#else
        ImGui::GetFrameHeightWithSpacing() * (*dump_note ? 4.f : 3.f) + (*dump_note ? NoteHeight(dump_note) : 0.f) +
#endif
        (snapshot.restart_needed ? ImGui::GetTextLineHeightWithSpacing() : NoteHeight(packs_note));
    const float height = std::max(ImGui::GetFrameHeightWithSpacing() * 2.f,
                                  ImGui::GetContentRegionAvail().y - footer);
    ImGui::BeginChild("##packs", {0.f, height}, ImGuiChildFlags_NavFlattened);
    if (snapshot.packs.empty()) {
        ImGui::TextWrapped("No texture packs yet. Put each pack in its own folder in %s",
                           snapshot.folder.c_str());
    }
    const int count = DrawModList(snapshot, &ModsSnapshot::packs, OverlayAction::Kind::TexturePack,
                                  OverlayAction::Kind::TexturePackUp,
                                  OverlayAction::Kind::TexturePackDown, default_focus);
    ImGui::EndChild();

#if !defined(__ANDROID__) && !defined(__SWITCH__)   // alinkbetweenscreens's Android app: the folder above, reached from a PC over USB
    if (ImGui::Button("Open the texture packs folder", {-FLT_MIN, 0.f})) {
        Act(OverlayAction::Kind::ModsFolder);
    }
#endif
    if (count == 0) {
        default_focus();
    }
    const auto toggle = [&](const char* label, const char* id, bool value, OverlayAction::Kind kind,
                            bool ModsSnapshot::*field) {
        Label(label, label_width);
        if (OnOff(id, &value)) {
            ChangeMods(kind, value ? 1 : 0, [field, value](ModsSnapshot& m) { m.*field = value; });
        }
    };
    ImGui::BeginDisabled(!snapshot.texture_options);
    toggle("Preload textures", "##preload", snapshot.preload, OverlayAction::Kind::PreloadTextures,
           &ModsSnapshot::preload);
    Note("Loads every texture of the packs in the background from the start and keeps them in memory (about 2 GB for "
         "a full 4K pack), so none shows the game's own texture first. Off: each loads the first time it's drawn.");
    ImGui::EndDisabled();
    ImGui::BeginDisabled(!snapshot.dump_option);
    toggle("Dump game textures", "##dump", snapshot.dump, OverlayAction::Kind::DumpTextures,
           &ModsSnapshot::dump);
    ImGui::EndDisabled();
    if (*dump_note) {
        Note(dump_note);
#ifndef __ANDROID__
        if (ImGui::Button("Open the dumped textures folder", {-FLT_MIN, 0.f})) {
            Act(OverlayAction::Kind::DumpFolder);
        }
#endif
    }
    DrawModsFooter(snapshot, packs_note);
}

/// The FPS counter, at the top's middle unless the player puts it elsewhere (#16: its place, size and box)
void Overlay::DrawFps(const PlayerSettings& p, float scale, float width, float height) {
    namespace P = Presentation;
    char label[32];
    std::snprintf(label, sizeof(label), "%.0f FPS", fps);
    const float unit = scale * p.fps_size, size = 18.f * unit;   // (its box and edges follow its size)
    const ImVec2 text = ImGui::GetFont()->CalcTextSizeA(size, FLT_MAX, 0.f, label);
    const ImVec2 pad{6.f * unit, 3.f * unit};
    const float edge = 5.f * scale;   // from the window's edge to the box
    // (a phone's screen has rounded corners: in from its sides)
    const float side = albw_touchpad_here() ? std::max(edge, height * .05f) : edge;
    const bool bottom = p.fps_place >= P::HudBottomLeft;
    const int column = p.fps_place % 3;   // left, middle, right
    ImVec2 pos{column == 0 ? side + pad.x : column == 1 ? (width - text.x) / 2.f : width - side - pad.x - text.x,
               bottom ? height - edge - pad.y - text.y : edge + pad.y};
    if (p.fps_place == P::HudBottomLeft && hint_started.load() >= 0.0) pos.y -= 64.f * scale;   // above the title's hint (DrawHint)
    auto* draw = ImGui::GetForegroundDrawList();
    if (p.fps_background) {
        draw->AddRectFilled({pos.x - pad.x, pos.y - pad.y}, {pos.x + text.x + pad.x, pos.y + text.y + pad.y},
                            IM_COL32(0, 0, 0, 140), 4.f * unit);
    } else {   // read over snow as over a dark room
        const float o = std::max(1.f, size * .06f);
        for (int i = 0; i < 8; ++i) {
            draw->AddText(ImGui::GetFont(), size, {pos.x + o * std::cos(i * .785f), pos.y + o * std::sin(i * .785f)},
                          IM_COL32(0, 0, 0, 200), label);
        }
    }
    draw->AddText(ImGui::GetFont(), size, pos, IM_COL32(220, 240, 255, 255), label);
    fps_bottom = p.fps_place == P::HudTopMiddle ? pos.y + text.y + pad.y : 0.f;
}

void Overlay::DrawMenu(float scale, bool appearing) {
    auto& io = ImGui::GetIO();
    // Snapshots edited by the widgets; changes are published or queued below.
    PlayerSettings p;
    EmulatorSettings e;
    LauncherSnapshot l;
    {
        std::scoped_lock lock{mutex};
        p = player;
        e = emulator;
        l = launcher;
    }
    const PlayerSettings before = p;
    bool player_changed = false;
    bool emulator_changed = false;

    // A ninth page, REPORT (a bug report sent to GitHub with a session's log): the launcher's, and the game's menu's
    const int TabCount = l.report_tab ? 9 : 8;
    if (tab >= TabCount) tab = 0;
    if (ImGui::IsKeyPressed(ImGuiKey_GamepadL1, false) || ImGui::IsKeyPressed(ImGuiKey_PageUp, false)) {
        requested_tab = (tab + TabCount - 1) % TabCount;
    }
    if (ImGui::IsKeyPressed(ImGuiKey_GamepadR1, false) || ImGui::IsKeyPressed(ImGuiKey_PageDown, false)) {
        requested_tab = (tab + 1) % TabCount;
    }

    // The menu fades in and rises a little as it opens (0.18 s), the view behind it dimmed (Theme).
    static double opened_at = 0.0;
    if (appearing) opened_at = Now();
    const float rise = static_cast<float>(std::clamp((Now() - opened_at) / .18, 0.0, 1.0));
    const float ease = rise * rise * (3.f - 2.f * rise);
    ImDrawList* back = ImGui::GetBackgroundDrawList();
    if (l.active) {   // the launcher, no game behind it: the two worlds, Hyrule's green and Lorule's dusk, either side of
                      // a fissure that glows gold, faint Triforces drifting up across both
        const ImVec2 d = io.DisplaySize;
        const float t = static_cast<float>(Now());
        const float sway = std::sin(t * .35f) * .015f * d.x;
        const ImVec2 crack_top{d.x * .56f + sway, 0.f}, crack_bottom{d.x * .44f - sway, d.y};
        back->AddRectFilledMultiColor({0.f, 0.f}, {d.x * .62f, d.y}, IM_COL32(70, 128, 62, 255), IM_COL32(58, 112, 56, 255),
                                      IM_COL32(22, 58, 32, 255), IM_COL32(26, 62, 34, 255));
        {   // Lorule: the right of the fissure
            const ImVec2 q[4] = {crack_top, {d.x, 0.f}, d, crack_bottom};
            const int start = back->VtxBuffer.Size;
            back->AddConvexPolyFilled(q, 4, IM_COL32(255, 255, 255, 255));
            ImGui::ShadeVertsLinearColorGradientKeepAlpha(back, start, back->VtxBuffer.Size, {0.f, 0.f}, {0.f, d.y},
                                                          IM_COL32(84, 44, 86, 255), IM_COL32(30, 12, 34, 255));
        }
        for (int i = 4; i >= 1; --i)   // the fissure's glow, then the fissure
            back->AddLine(crack_top, crack_bottom, IM_COL32(244, 206, 110, 14 * (5 - i)), d.y * .006f * static_cast<float>(i) * 2.f);
        back->AddLine(crack_top, crack_bottom, IM_COL32(255, 228, 150, 200), std::max(1.f, d.y * .0025f));
        static constexpr float tris[7][4] = {   // across (share of the screen), size, speed up, phase
            {.10f, .07f, .012f, .10f}, {.27f, .05f, .018f, .60f}, {.40f, .09f, .009f, .35f}, {.63f, .06f, .015f, .85f},
            {.78f, .08f, .011f, .20f}, {.90f, .05f, .017f, .50f}, {.52f, .04f, .021f, .70f}};
        for (const auto& c : tris) {   // a Triforce: three triangles, rising and turning a little
            const float s = c[1] * d.y, y = d.y + 2.f * s - std::fmod(c[3] + t * c[2], 1.f) * (d.y + 4.f * s), x = c[0] * d.x;
            const float h = s * .866f, a = std::sin(t * .5f + c[3] * 6.f) * .15f, ca = std::cos(a), sa = std::sin(a);
            const auto at = [&](float px, float py) { return ImVec2{x + px * ca - py * sa, y + px * sa + py * ca}; };
            const ImU32 col = IM_COL32(250, 216, 120, 34);
            back->AddTriangleFilled(at(0.f, -h), at(-s * .25f, -h * .5f), at(s * .25f, -h * .5f), col);
            back->AddTriangleFilled(at(-s * .25f, -h * .5f), at(-s * .5f, 0.f), at(0.f, 0.f), col);
            back->AddTriangleFilled(at(s * .25f, -h * .5f), at(0.f, 0.f), at(s * .5f, 0.f), col);
        }
    } else {
        back->AddRectFilled({0.f, 0.f}, io.DisplaySize, IM_COL32(12, 6, 2, static_cast<int>(120.f * ease)));
    }

    const ImVec2 size{780.f * scale, 700.f * scale};   // (the header and the tabs: 60 more than before)
    ImGui::SetNextWindowPos({io.DisplaySize.x * .5f, io.DisplaySize.y * .5f + (1.f - ease) * 16.f * scale},
                            ImGuiCond_Always, {.5f, .5f});
    ImGui::SetNextWindowSize(size, ImGuiCond_Always);
    ImGui::PushStyleVar(ImGuiStyleVar_Alpha, ease);
    ImGui::Begin("A Link Between Screens##settings", nullptr,
                 ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoTitleBar |
                     ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoCollapse |
                     ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoScrollbar);
    {   // the panel under everything the window draws, then the header: A LINK BETWEEN SCREENS / THE LEGEND OF ZELDA over a fading rule
        ImDrawList* draw = ImGui::GetWindowDrawList();
        const ImVec2 a = ImGui::GetWindowPos(), b{a.x + size.x, a.y + size.y};
        const float cut = 26.f * scale;
        draw->PushClipRectFullScreen();   // (the edge's glow and the brackets stand outside the window)
        Theme::Panel(draw, a, b, cut, Theme::Fade(Theme::PanelTop, ease), Theme::Fade(Theme::PanelBottom, ease),
                     Theme::Fade(Theme::Cyan, .75f * ease), 1.5f * scale);

        draw->PopClipRect();
        const ImVec2 pad = ImGui::GetStyle().WindowPadding;
        const float header = 44.f * scale, mid = a.y + pad.y + header * .5f;
        const float title = Theme::Text(draw, Theme::title_font, 27.f * scale, {a.x + pad.x + 6.f * scale, mid},
                                        Theme::Fade(Theme::Cyan, ease), "A LINK BETWEEN SCREENS", 3.f * scale,
                                        Theme::Fade(Theme::Orange, .22f * ease));
        const char* page = l.active ? "LAUNCHER" : "SETTINGS";
        const float page_w = Theme::Measure(Theme::title_font, 15.f * scale, page, 3.f * scale);
        {   // the game's name between them, where it fits
            const char* game = "THE LEGEND OF ZELDA";
            const float x = a.x + pad.x + 6.f * scale + title + 14.f * scale;
            if (x + Theme::Measure(Theme::title_font, 15.f * scale, game, 3.f * scale) + 14.f * scale < b.x - pad.x - page_w)
                Theme::Text(draw, Theme::title_font, 15.f * scale, {x, mid + 4.f * scale}, Theme::Fade(Theme::TextDim, ease), game, 3.f * scale);
        }
        Theme::Text(draw, Theme::title_font, 15.f * scale, {b.x - pad.x - page_w, mid + 4.f * scale},
                    Theme::Fade(Theme::Orange, .85f * ease), page, 3.f * scale);
        Theme::Rule(draw, a.x + pad.x, b.x - pad.x, a.y + pad.y + header + 2.f * scale, Theme::Fade(Theme::Cyan, .6f * ease));
        ImGui::Dummy({0.f, header + 6.f * scale});
    }

    // Labels take 40% of the width and wrap when they need more. Each tab is a page that
    // scrolls above the footer (a separator and a line of text) when the view is too short.
    const float label_width = ImGui::GetContentRegionAvail().x * .4f;
    const float footer =
        ImGui::GetTextLineHeightWithSpacing() + ImGui::GetStyle().ItemSpacing.y + 1.f;
    const auto row = [&](const char* label) {
        Label(label, label_width);
        ImGui::SetNextItemWidth(-FLT_MIN);
    };
    // The pages' tabs: a strip of their names in capitals, the page shown lit with an orange bar under it. LB / RB,
    // PageUp / PageDown (above) or a click change it; focus stays in the page.
    if (requested_tab >= 0) tab = requested_tab;
    {
        static constexpr const char* names[9] = {"GAME", "CO-OP", "DISPLAY", "HUD", "CONTROLS", "MODS", "TEXTURES", "CHEATS", "REPORT"};
        ImDrawList* draw = ImGui::GetWindowDrawList();
        float px = 17.f * scale, track = 2.5f * scale;
        const float pad = 14.f * scale, h = 36.f * scale;
        const ImVec2 start = ImGui::GetCursorScreenPos();
        const float avail = ImGui::GetContentRegionAvail().x;
        float widths[9], total = 0.f;
        for (int i = 0; i < TabCount; ++i) total += widths[i] = Theme::Measure(Theme::title_font, px, names[i], track);
        if (const float room = avail - TabCount * pad * 2.f; total > room && total > 0.f) {   // (the launcher's eight: smaller)
            const float k = std::max(.6f, room / total);
            px *= k;
            track *= k;
            for (int i = 0; i < TabCount; ++i) widths[i] *= k;
            total *= k;
        }
        const float gap = std::max(pad * 2.f, (avail - total) / TabCount);   // the strip spans the panel
        float x = start.x;
        ImGui::PushItemFlag(ImGuiItemFlags_NoNav, true);
        for (int i = 0; i < TabCount; ++i) {
            const float w = widths[i] + gap;
            ImGui::SetCursorScreenPos({x, start.y});
            ImGui::PushID(i);
            if (ImGui::InvisibleButton("##tab", {w, h})) tab = i;
            const bool hovered = ImGui::IsItemHovered();
            ImGui::PopID();
            const bool on = tab == i;
            if (on || hovered) {
                draw->AddRectFilledMultiColor({x, start.y}, {x + w, start.y + h}, Theme::Fade(Theme::Cyan, 0.f),
                                              Theme::Fade(Theme::Cyan, 0.f), Theme::Fade(Theme::Cyan, (on ? .22f : .10f) * ease),
                                              Theme::Fade(Theme::Cyan, (on ? .22f : .10f) * ease));
            }
            if (on) draw->AddRectFilled({x + 4.f * scale, start.y + h - 3.f * scale}, {x + w - 4.f * scale, start.y + h},
                                        Theme::Fade(Theme::Orange, ease));
            Theme::Text(draw, Theme::title_font, px, {x + gap * .5f, start.y + h * .5f},
                        Theme::Fade(on ? Theme::Cyan : Theme::TextDim, ease), names[i], track,
                        on ? Theme::Fade(Theme::Cyan, .12f * ease) : 0);
            x += w;
        }
        ImGui::PopItemFlag();
        Theme::Rule(draw, start.x, start.x + avail, start.y + h + 1.f, Theme::Fade(Theme::Cyan, .35f * ease));
        ImGui::SetCursorScreenPos({start.x, start.y + h + 8.f * scale});
    }
    // A page newly shown (the menu opened, or another tab) focuses the row it names (default_focus). Opening the menu
    // starts its navigation; another tab moves the focus there itself (ImGui kept it near the old page's focused row).
    static int shown_tab = -1;
    const bool fresh = appearing || shown_tab != tab;
    shown_tab = tab;
    if (fresh && !appearing) ImGui::NavMoveRequestCancel();   // (ImGui's own PageUp / PageDown: a page up or down)
    const auto tab_item = [&](const char*, int index) {
        if (index != tab) return false;
        ImGui::BeginChild("##page", {0.f, -footer}, ImGuiChildFlags_NavFlattened);
        if (fresh && !appearing) ImGui::SetScrollY(0.f);   // (one scrolling region for every page: from its top)
        return true;
    };
    const auto end_tab_item = [scale, touch = ButtonGlyphs::device.load() == ButtonGlyphs::TouchScreen] {
        DragScroll(touch, scale);
        ImGui::EndChild();
    };

    // alinkbetweenscreens's 3DS mode (PlayerSettings::original_3ds): in the launcher its setting, in the game what the game
    // started with (Presentation::original). The Display and HUD tabs' rows that it sets wait while it is on.
    const bool original_running = Presentation::original.load(std::memory_order_relaxed);
    const bool original = l.active ? p.original_3ds : original_running;
    const auto original_row = [&] {
#ifdef ALBW_NATIVE
        row("3DS mode");
        player_changed |= OnOff("##original3ds", &p.original_3ds);
        if (!l.active && p.original_3ds != original_running) {
            ImGui::TextColored({.53f, .89f, .6f, 1.f}, p.original_3ds ? "Restart the game to play in 3DS mode."
                                                                       : "Restart the game to leave 3DS mode.");
            ImGui::SameLine();
            if (ImGui::SmallButton("Restart now##original3ds")) {
                Act(OverlayAction::Kind::Restart);
                SetVisible(false);
            }
        } else {
            Note("The game as the 3DS shows it: both screens, the top one above the touch screen, in the 3DS's 5:3 "
                 "view, with the game's own HUD and menus on the touch screen: the mouse (or a touch screen) is the "
                 "stylus. Your video and texture settings still apply; widescreen, 5:3 and 4:3 mode and the HUD tab wait "
                 "while it's on. Off by default.");
        }
#endif
    };
    // alinkbetweenscreens's Skip the launcher (PlayerSettings::skip_launcher): the launcher's, under Play (not in the Android app)
    const auto skip_row = [&] {
#if defined(ALBW_NATIVE) && !defined(__ANDROID__) && !defined(__SWITCH__)   // (the Switch's game cannot go back to it)
        row("Skip the launcher");
        player_changed |= OnOff("##skiplauncher", &p.skip_launcher);
        Note("From the next start, A Link Between Screens goes straight into the game. Quit to the launcher in the game's menu "
             "comes back here; so does an update waiting, or the game failing to start or crashing. Off by default.");
#endif
    };
    // The note over the rows that wait while it is on
    const auto original_note = [&](const char* what) {
        if (!original) return;
        ImGui::PushTextWrapPos(0.f);
        ImGui::TextColored({1.f, .82f, .16f, 1.f}, "%s", l.active ? "3DS mode is on (GAME tab)." : "In 3DS mode (GAME tab).");
        ImGui::PopTextWrapPos();
        Note(what);
        ImGui::Spacing();
    };

    {
        const auto default_focus = [&] {
            if (appearing) {
                ImGui::SetItemDefaultFocus();
            } else if (fresh) {   // (near the page's top, where tab_item scrolled it)
                ImGui::SetFocusID(ImGui::GetItemID(), ImGui::GetCurrentWindow());
                ImGui::SetNavCursorVisible(true);
            }
        };
        if (tab_item("Game", 0)) {
            if (l.active) {
                DrawLauncher(l, label_width, default_focus, [&] {
                    original_row();
                    skip_row();
                });
                // The game reads the language when it starts: in the launcher only, as in the emulator-based 1.x
                row("Language");
                if (g_release == ALBW_JAPAN) {   // (the game file's release: the launcher's CheckGame, dump.h)
                    Note("Japanese: the Japanese release has no other.");
                } else {
                    // the game file's release's languages (the North American game has three of the five)
                    std::array<const char*, Languages.size()> names{};
                    std::array<int, Languages.size()> values{};
                    int count = 0, language = 0;
                    for (const Language& entry : Languages) {
                        if (g_release != ALBW_EUROPE && !entry.usa) continue;
                        if (entry.value == p.language) language = count;
                        names[count] = entry.name;
                        values[count++] = entry.value;
                    }
                    if (ImGui::Combo("##language", &language, names.data(), count) && language < count) {
                        p.language = values[language];
                        player_changed = true;
                    }
                    Note(g_release == ALBW_EUROPE ? "The game's text."
                                                 : "The game's text. German and Italian are the European release's.");
                }
            }
            row("Volume");
            emulator_changed |= ImGui::SliderInt("##volume", &e.volume, 0, 100, "%d%%");
#if defined(ALBW_NATIVE) && !defined(__ANDROID__)
            // alinkbetweenscreens: Discord Rich Presence (runtime/albw/discord.cpp), on and off at once
            row("Discord Rich Presence");
            player_changed |= OnOff("##discord", &p.discord_presence);
            Note("Your Discord profile shows that you're playing and where you are: Hyrule, a dungeon, the file select. "
                 "It needs the Discord app open on this computer.");
#endif
            if (!l.active) {   // (the launcher's is under Play, and its Save sync under Saves)
                original_row();
                DrawSaveSync(l, label_width);
            }

            ImGui::Spacing();
            const ImVec2 button{-FLT_MIN, 0.f};
            if (l.active) {
#ifdef __ANDROID__
                // alinkbetweenscreens's Android app: no folders to open; a PC reaches this one over USB
                Note(("The user folder (saves, settings, game mods, texture packs, the game file and the native "
                      "code): " + l.folder + ". From a PC over USB: Android/data/io.github.gminustwo.albw/files/user.")
                         .c_str());
#elif defined(__SWITCH__)
                Note("The user folder (saves, settings, game mods, texture packs, the game file and the native code) is "
                     "switch/alinkbetweenscreens/user on the SD card.");
#else
                if (ImGui::Button("Open the user folder", button)) {
                    Act(OverlayAction::Kind::LauncherFolder);
                }
                Note(("Saves, settings, game mods and texture packs: " + l.folder).c_str());
#endif
                if (!l.discord.empty()) {   // the project's Discord server
                    if (ImGui::Button("Join the A Link Between Screens Discord", button)) {
                        Act(OverlayAction::Kind::LauncherDiscord);
                    }
                    Note("Chat and news. Bug reports go on GitHub Issues, from the REPORT tab.");
                }
            } else {
                if (ImGui::Button("Resume", button)) {
                    SetVisible(false);
                }
                default_focus();
                ImGui::BeginDisabled(!e.quick_saves);
                // alinkbetweenscreens: beside each, its gamepad combo (Back + RB, Back + LB by default); choosing it counts down
                // five seconds and takes what is held then (overlay_host.cpp)
                ControlsSnapshot c;
                {
                    std::scoped_lock lock{mutex};
                    c = controls;
                }
                const float spacing = ImGui::GetStyle().ItemSpacing.x;
                const float combo_width = std::floor((ImGui::GetContentRegionAvail().x - spacing) * 0.45f);
                const auto quick = [&](const char* label, OverlayAction::Kind kind, int i) {
                    if (ImGui::Button(label, {ImGui::GetContentRegionAvail().x - combo_width - spacing, 0.f})) {
                        Act(kind);
                        SetVisible(false);
                    }
                    ImGui::SameLine();
                    const int row = ControlsSnapshot::ComboRow + i;
                    ImGui::PushID(row);
                    if (c.capturing == row) {
                        ImGui::PushStyleColor(ImGuiCol_Button, ImGui::GetStyleColorVec4(ImGuiCol_ButtonActive));
                        if (ImGui::Button((ComboPrompt(c.combo_until, true) + "###combo").c_str(), {-FLT_MIN, 0.f})) {
                            Act(OverlayAction::Kind::CancelBind);
                        }
                        ImGui::PopStyleColor();
                    } else {
                        const std::string text = c.combos[i].empty() ? "Set a gamepad combo" : "Gamepad " + c.combos[i];
                        if (ImGui::Button((text + "###combo").c_str(), {-FLT_MIN, 0.f})) {
                            Act(OverlayAction::Kind::Bind, row);
                        }
                    }
                    ImGui::PopID();
                };
                quick("Quick save", OverlayAction::Kind::QuickSave, 0);
                quick("Quick load", OverlayAction::Kind::QuickLoad, 1);
                ImGui::EndDisabled();
                if (ImGui::Button("Restart", button)) {
                    Act(OverlayAction::Kind::Restart);
                    SetVisible(false);
                }
                if (!l.discord.empty()) {   // the project's Discord server, as in the launcher
                    if (ImGui::Button("Join the A Link Between Screens Discord", button)) {
                        Act(OverlayAction::Kind::LauncherDiscord);
                    }
                    Note("Opens the invite in your browser. Bug reports go on GitHub Issues, from the REPORT tab.");
                }
                if (l.quit_to_launcher) {   // started by a launcher's process: Quit ends the program, this goes back to it
                    if (ImGui::Button("Quit to the launcher", button)) {
                        Act(OverlayAction::Kind::QuitToLauncher);
                        SetVisible(false);
                    }
                }
            }
            if (ImGui::Button("Quit", button)) {
                Act(OverlayAction::Kind::Quit);
            }
            end_tab_item();
        }
        if (tab_item("Co-op", 1)) {
            player_changed |= DrawCoopTab(p, l, label_width, scale, default_focus);
            end_tab_item();
        }
        if (tab_item("Display", 2)) {
            original_note("It shows the 3DS's 5:3 view: widescreen, ultrawide, Fill 16:10 and 4:3 mode wait until it's "
                          "off.");
            if (e.deck_preset) {
                // msr2ds measured on a Steam Deck OLED (2026-11-03, Samus Returns): 3x, the Deck's own 720p, left 40% of
                // the GPU spare at 60 FPS; Super Mario 3D Land on a Deck is not measured yet.
                const bool in_use = e.resolution == 3 && e.vsync && p.frame_rate == 60;
                if (ImGui::Button("Steam Deck: 3x resolution, 60 FPS, V-Sync", {-FLT_MIN, 0.f})) {
                    e.resolution = 3;
                    e.vsync = true;
                    emulator_changed = true;
                    p.frame_rate = 60;
                    player_changed = true;
                }
                default_focus();
                Note(in_use ? "In use: 3x internal resolution, 60 FPS, V-Sync. For even frames, set the Deck's refresh "
                              "rate to 60 Hz (Quick Access menu, Performance)."
                            : "Sets 3x internal resolution (the Deck's 720p), 60 FPS and V-Sync. For even frames, set "
                              "the Deck's refresh rate to 60 Hz (Quick Access menu, Performance).");
                ImGui::Spacing();
            }
            // Minimum, Medium, High, Ultra, or Custom: the player's own values, brought back once a preset replaced them
            row("Video preset");
            const int preset = VideoPresetOf(p, e);
            if (ImGui::BeginCombo("##preset", preset >= 0 ? VideoPresets[preset].name : "Custom")) {
                for (int i = 0; i < static_cast<int>(VideoPresets.size()); ++i) {
                    if (ImGui::Selectable(VideoPresets[i].name, preset == i) && preset != i) {
                        ApplyVideoPreset(VideoPresets[i], p, e);
                        emulator_changed = player_changed = true;
                    }
                    if (preset == i) {
                        ImGui::SetItemDefaultFocus();
                    }
                }
                ImGui::BeginDisabled(!p.custom_video);
                if (ImGui::Selectable("Custom", preset < 0) && preset >= 0) {
                    e.resolution = std::clamp(p.custom_resolution, 0, e.max_resolution);
                    if (e.aniso_option) {
                        e.aniso = AnisoChoice(p.custom_aniso);
                    }
                    if (e.performance_options) {
                        e.fsr = p.custom_fsr;
                        p.wide_culling = p.custom_wide_culling;
                        e.power_saving = p.custom_power_saving;
                    }
                    p.frame_rate = p.custom_frame_rate;
                    emulator_changed = player_changed = true;
                }
                ImGui::EndDisabled();
                if (preset < 0) {
                    ImGui::SetItemDefaultFocus();
                }
                ImGui::EndCombo();
            }
            if (!e.deck_preset) {
                default_focus();
            }
            {
                const int shown = VideoPresetOf(p, e);
                Note(shown >= 0 ? VideoPresetNote(VideoPresets[shown], e).c_str()
                     : e.performance_options
                         ? "Custom: the internal resolution, anisotropic filtering, upscaling, frame rate and the "
                           "options for slower computers as you set them below. They are kept when you choose a "
                           "preset: Custom brings them back."
                         : "Custom: the internal resolution and frame rate as you set them below. They are kept when "
                           "you choose a preset: Custom brings them back.");
            }
            row("Fullscreen");
            emulator_changed |= OnOff("##fullscreen", &e.fullscreen);
            if (e.displays.size() > 1 || !e.display.empty()) {
                row("Display");
                std::string shown = "Automatic";
                if (!e.display.empty()) {
                    shown = e.display + " (not connected)";
                    for (const auto& [name, label] : e.displays) {
                        if (name == e.display) shown = label;
                    }
                }
                if (ImGui::BeginCombo("##display", shown.c_str())) {
                    if (ImGui::Selectable("Automatic", e.display.empty())) {
                        e.display.clear();
                        emulator_changed = true;
                    }
                    for (const auto& [name, label] : e.displays) {
                        if (ImGui::Selectable(label.c_str(), name == e.display)) {
                            e.display = name;
                            emulator_changed = true;
                        }
                    }
                    ImGui::EndCombo();
                }
                Note("The display the game opens on, for a TV or a pair of glasses beside your main one. Automatic, "
                     "or when it isn't connected: your main display. The launcher stays on the main one.");
            }
            ImGui::BeginDisabled(original);
            ImGui::BeginDisabled(p.aspect_4_3 || p.aspect_5_3);   // (both have the 3DS's width: these wait while one is on)
            // Ultrawide widens the 16:9 view: on, it turns Widescreen on; Widescreen off turns it off
            row("Widescreen (16:9)");
            if (OnOff("##widescreen", &p.widescreen)) {
                player_changed = true;
                p.ultrawide = p.ultrawide && p.widescreen;
                p.fill_16_10 = p.fill_16_10 && p.widescreen;
            }
            if (e.ultrawide_option) {
                row("Ultrawide (up to 32:9)");
                if (OnOff("##ultrawide", &p.ultrawide)) {
                    player_changed = true;
                    p.widescreen = p.widescreen || p.ultrawide;
                }
                Note("In play, a window wider than 16:9 shows more of the level. It needs Widescreen "
                     "(16:9), which it turns on.");
                // #38: the same below 16:9, down to 16:10
                row("Fill 16:10 screens");
                if (OnOff("##fill1610", &p.fill_16_10)) {
                    player_changed = true;
                    p.widescreen = p.widescreen || p.fill_16_10;
                }
                Note("In play, a window taller than 16:9, down to 16:10 (Steam Deck, most laptops, a Mac in "
                     "fullscreen), shows more of the level above and below instead of bars. It needs Widescreen "
                     "(16:9), which it turns on.");
            }
            ImGui::EndDisabled();
            if (e.ultrawide_option) {
                row("5:3 mode (3DS)");
                if (OnOff("##aspect53", &p.aspect_5_3)) {
                    player_changed = true;
                    p.aspect_4_3 = p.aspect_4_3 && !p.aspect_5_3;
                }
                Note("The shape of the 3DS's top screen, with bars at the sides of a wider one. With the camera zoom at "
                     "1, the view is the 3DS's own. Widescreen, ultrawide and Fill 16:10 wait while it's on.");
                row("4:3 mode");
                if (OnOff("##aspect43", &p.aspect_4_3)) {
                    player_changed = true;
                    p.aspect_5_3 = p.aspect_5_3 && !p.aspect_4_3;
                }
                Note("A 4:3 view: the 3DS's width with a quarter more of the level above and below. It fills a 4:3 "
                     "screen, with bars at the sides of a wider one. Widescreen, ultrawide and Fill 16:10 wait while "
                     "it's on.");
            }
            row("Camera zoom");
            player_changed |= ImGui::SliderFloat("##zoom", &p.camera_zoom, CameraZoomMin, CameraZoomMax, "%.2f");
            Note("In play, below 1 the camera pulls back and shows more of the world around Link; above 1 it comes "
                 "closer. 1 is the 3DS's own view. Menus, the title and the file select keep the game's framing.");
            ImGui::EndDisabled();
            if (e.hdr_option) {
                row("HDR");
                bool hdr = p.hdr && e.hdr_option == 2;
                ImGui::BeginDisabled(e.hdr_option < 2);
                if (OnOff("##hdr", &hdr)) {
                    p.hdr = hdr;
                    player_changed = true;
                }
                ImGui::EndDisabled();
                if (e.hdr_option < 2) {
                    Note("Turn on Use HDR in Windows' display settings first.");
                }
                if (hdr) {
                    row("HDR highlights");
                    int peak = static_cast<int>(p.hdr_peak > 0.f ? p.hdr_peak : e.display_peak);
                    if (ImGui::SliderInt("##hdrpeak", &peak, 400, 4000, "%d nits")) {
                        p.hdr_peak = static_cast<float>(peak);
                        player_changed = true;
                    }
                    row("HDR paper white");
                    int paper = static_cast<int>(p.hdr_paper > 0.f ? p.hdr_paper : e.display_paper);
                    if (ImGui::SliderInt("##hdrpaper", &paper, 80, 500, "%d nits")) {
                        p.hdr_paper = static_cast<float>(paper);
                        player_changed = true;
                    }
                    Note("Highlights: the brightest lights and glows. Paper white: the game's white, menus and HUD.");
                    // 2026-11-15, the user: a reset to the defaults (0: the display's peak up to 1000 nits, and the
                    // brightness Windows gives SDR content)
                    if (p.hdr_peak > 0.f || p.hdr_paper > 0.f) {
                        row("");
                        if (ImGui::Button("Reset HDR to the defaults", {ImGui::GetContentRegionAvail().x, 0.f})) {
                            p.hdr_peak = p.hdr_paper = 0.f;
                            player_changed = true;
                        }
                        char note[160];
                        std::snprintf(note, sizeof note,
                                      "The defaults: highlights at %d nits (the display's peak, up to 1000), paper white "
                                      "at %d nits (Windows' SDR content brightness).",
                                      static_cast<int>(e.display_peak), static_cast<int>(e.display_paper));
                        Note(note);
                    }
                }
            }
            if (e.stereo_option) {   // alinkbetweenscreens: stereoscopic 3D (#17), the presenter's (video.c) with Vulkan only
                const bool vulkan = e.renderer_active != 2;
                row("Stereoscopic 3D");
                ImGui::BeginDisabled(!vulkan);
                if (ImGui::Combo("##stereo", &p.stereo, StereoNames.data(), static_cast<int>(StereoNames.size()))) {
                    player_changed = true;
                }
                ImGui::EndDisabled();
                Note(!vulkan ? "Needs Vulkan: set Graphics API to Automatic or Vulkan, then restart."
                             : "The game's own 3D, as a 3DS shows it with its 3D slider up, for 3D TVs, Acer SpatialLabs "
                               "displays and VR headsets. Half width squeezes each eye into half the screen (3D TVs, "
                               "SpatialLabs). Full width gives each eye half the window at its own shape (VR players, "
                               "a window twice as wide). The launcher itself stays flat.");
                if (p.stereo && vulkan) {
                    row("3D depth");
                    int depth = static_cast<int>(std::lround(p.stereo_depth * 100.f));
                    if (ImGui::SliderInt("##stereodepth", &depth, static_cast<int>(StereoDepthMin * 100.f),
                                         static_cast<int>(StereoDepthMax * 100.f), "%d%%")) {
                        p.stereo_depth = static_cast<float>(depth) / 100.f;
                        player_changed = true;
                    }
                    row("Swap eyes");
                    player_changed |= OnOff("##stereoswap", &p.stereo_swap);
                    Note("3D depth is the 3DS's 3D slider: 100% is its top, and up to 300% goes deeper than a 3DS can, "
                         "for large 3D displays and VR. Swap eyes puts the right eye's picture on the left, for "
                         "cross-eyed viewing or a display that takes the eyes the other way round.");
                }
            }
            if (e.bloom_option) {   // alinkbetweenscreens's picture: anti-aliasing, texture packs' filtering, color (#51, #25)
                row("Anti-aliasing (FXAA)");
                player_changed |= OnOff("##fxaa", &p.fxaa);
                Note("Smooths the game's jagged edges, before the picture is scaled to the window. A higher internal "
                     "resolution smooths them too, at a higher cost.");
                row("Smooth texture packs");
                player_changed |= OnOff("##smoothpacks", &p.smooth_packs);
                Note("A texture pack's textures filtered smoothly, also where the game shows its own with sharp "
                     "pixels.");
                auto percent = [&](const char* label, const char* id, float& value) {
                    row(label);
                    int v = static_cast<int>(std::lround(value * 100.f));
                    if (ImGui::SliderInt(id, &v, 50, 150, "%d%%")) {
                        value = static_cast<float>(v) / 100.f;
                        player_changed = true;
                    }
                };
                percent("Brightness", "##brightness", p.brightness);
                percent("Contrast", "##contrast", p.contrast);
                percent("Saturation", "##saturation", p.saturation);
                if (p.brightness != 1.f || p.contrast != 1.f || p.saturation != 1.f) {
                    row("");
                    if (ImGui::Button("Colors as the game draws them", {ImGui::GetContentRegionAvail().x, 0.f})) {
                        p.brightness = p.contrast = p.saturation = 1.f;
                        player_changed = true;
                    }
                }
            }
            row("Internal resolution");
            const int resolutions =
                std::clamp(e.max_resolution + 1, 2, static_cast<int>(ResolutionNames.size()));
            int resolution = std::clamp(e.resolution, 0, resolutions - 1);
            if (ImGui::Combo("##resolution", &resolution, ResolutionNames.data(), resolutions)) {
                e.resolution = resolution;
                emulator_changed = true;
            }
            if (e.aniso_option) {
                row("Anisotropic filtering");
                int aniso = static_cast<int>(
                    std::find(AnisoChoices.begin(), AnisoChoices.end(), AnisoChoice(e.aniso)) - AnisoChoices.begin());
                if (ImGui::Combo("##aniso", &aniso, AnisoNames.data(), static_cast<int>(AnisoNames.size()))) {
                    e.aniso = AnisoChoices[aniso];
                    emulator_changed = true;
                }
            }
            if (e.performance_options) {
                // FSR 1 sharpens the picture to the window's size in two passes there; linear is one plain stretch
                row("Upscaling");
                static constexpr std::array<const char*, 2> upscaling{"FSR 1 (sharper)", "Linear (lighter)"};
                int filter = e.fsr ? 0 : 1;
                if (ImGui::Combo("##upscaling", &filter, upscaling.data(), static_cast<int>(upscaling.size()))) {
                    e.fsr = filter == 0;
                    emulator_changed = true;
                }
            }
            row("Frame rate");
            const auto& choices = FrameRate::Choices;
            int rate = static_cast<int>(std::find(choices.begin(), choices.end(), p.frame_rate) -
                                        choices.begin());
            if (ImGui::Combo("##framerate", &rate, FrameRateNames.data(),
                             static_cast<int>(FrameRateNames.size())) &&
                rate < static_cast<int>(choices.size())) {
                p.frame_rate = choices[rate];
                player_changed = true;
            }
            Note("Above 60, pictures are made between the game's frames: experimental (some effects and moving "
                 "pieces may flicker or jump).");
            row("V-Sync");
            emulator_changed |= OnOff("##vsync", &e.vsync);
            row("Show FPS");
            player_changed |= OnOff("##fps", &p.show_fps);
            if (p.show_fps) {   // (#16)
                row("FPS place");
                static constexpr const char* places[] = {"Top left", "Top middle", "Top right", "Bottom left", "Bottom middle", "Bottom right"};
                player_changed |= ImGui::Combo("##fpsplace", &p.fps_place, places, IM_ARRAYSIZE(places));
                row("FPS size");
                player_changed |= ImGui::SliderFloat("##fpssize", &p.fps_size, .5f, 2.f, "%.2f");
                row("FPS background");
                player_changed |= OnOff("##fpsbackground", &p.fps_background);
            }
            row("Menu size");
            player_changed |= ImGui::SliderFloat("##menu", &p.menu_scale, .7f, 1.5f, "%.2f");
            if (e.performance_options) {
                ImGui::Spacing();
                ImGui::SeparatorText("For slower computers");
                row("Power-saving waits");
                emulator_changed |= OnOff("##powersaving", &e.power_saving);
                Note("While the game waits (for the next frame, for the graphics), it sleeps instead of checking in a "
                     "loop: more of a slow processor for the game, and on a handheld or laptop more power for the "
                     "graphics. On by default with 4 processor threads or fewer.");
                // checked lightens the load, as the row above: the setting kept is wide_culling, its opposite
                row("Draw only the 3DS's view");
                bool only_3ds = !p.wide_culling;
                if (OnOff("##only3ds", &only_3ds)) {
                    p.wide_culling = !only_3ds;
                    player_changed = true;
                }
                Note("With widescreen or ultrawide, the game draws only what the 3DS's own screen would show, so "
                     "the ground, enemies and objects at the sides appear as they come within it: fewer draws.");
                row("Texture pack size");
                static constexpr std::array<const char*, 3> sizes{"Full", "Half (a quarter of the memory)",
                                                                  "Quarter (a sixteenth)"};
                int size = e.texture_detail >= 4 ? 2 : e.texture_detail >= 2 ? 1 : 0;
                if (ImGui::Combo("##packsize", &size, sizes.data(), static_cast<int>(sizes.size()))) {
                    e.texture_detail = size == 2 ? 4 : size == 1 ? 2 : 1;
                    emulator_changed = true;
                }
                if (!l.active && e.texture_detail != e.texture_detail_running) {
                    ImGui::TextColored({.53f, .89f, .6f, 1.f}, "Restart the game to load the packs at this size.");
                    ImGui::SameLine();
                    if (ImGui::SmallButton("Restart now##packsize")) {
                        Act(OverlayAction::Kind::Restart);
                        SetVisible(false);
                    }
                } else {
                    Note("Texture pack images are shrunk as they load, never below the game's own size: less graphics "
                         "memory and less to upload, for graphics with 2 GB or less. Applies when the game starts.");
                }
                if (e.renderer_option) {
                    row("Graphics API");
                    static constexpr std::array<const char*, 3> apis{"Automatic", "Vulkan", "OpenGL"};
                    if (ImGui::Combo("##renderer", &e.renderer, apis.data(), static_cast<int>(apis.size()))) {
                        emulator_changed = true;
                    }
                    if (!l.active && e.renderer != e.renderer_running) {
                        ImGui::TextColored({.53f, .89f, .6f, 1.f}, "Restart the game to use it.");
                        ImGui::SameLine();
                        if (ImGui::SmallButton("Restart now##renderer")) {
                            Act(OverlayAction::Kind::Restart);
                            SetVisible(false);
                        }
                    } else {
                        Note(e.renderer_active == 2
                                 ? "In use: OpenGL, for graphics without Vulkan 1.3 (no HDR with it). Automatic uses "
                                   "Vulkan where it can."
                                 : "Automatic uses Vulkan where the graphics have Vulkan 1.3, else OpenGL 3.3 (no HDR "
                                   "with it).");
                    }
                }
            }
            end_tab_item();
        }
        if (tab_item("HUD", 3)) {
            original_note("The HUD and the menus are the game's own, on the touch screen: these rows are for the single "
                          "screen, and wait until it's off.");
            ImGui::BeginDisabled(original);
            row("Show the HUD");
            player_changed |= OnOff("##showhud", &p.show_hud);
            if (!original) default_focus();
            Note("The hearts, the energy gauge, the rupees, the action prompt (A: Pick up, Throw...) and the counters "
                 "that come up in play. Off: the picture alone; dialogs and the game's messages still show.");
            Section("WHERE THE HUD GOES");
            player_changed |= HudGrid(p.hud_place);
            Note("Pick a piece, then the place it goes; Hidden leaves it out. Pieces in one place stack from the view's "
                 "edge. The lower right is the action prompt's (A: Pick up, Throw...). The counters are the counts the "
                 "game brings up for a moment (the rupees rolling as they change, and the like).");
            if (ImGui::Button("Default places##hudplaces")) {
                p.hud_place = PlayerSettings{}.hud_place;
                player_changed = true;
            }
            row("Hearts and energy size");
            player_changed |= ImGui::SliderFloat("##heartssize", &p.hearts_size, .5f, 1.f, "%.2f");
            Note("Smaller toward their place's edge (1: as the game draws them; 0.7 by default).");
            if (e.ultrawide_option) {
                row("HUD within 16:9");
                player_changed |= OnOff("##hud169", &p.hud_within_16_9);
                Note("In a view wider than 16:9 (21:9, 32:9), the hearts, the energy gauge, the rupees and the rest of "
                     "the HUD keep to the corners of its middle 16:9 instead of the window's. Off by default: they "
                     "spread out to the window's corners.");
            }
            Section("THE MAP");
            row("Minimap");
            player_changed |= OnOff("##cornermap", &p.corner_map);
            Note("The touch screen's map, small and see-through, in play: Hyrule's, Lorule's or the dungeon's, with Link on "
                 "it. It goes where the grid above has it. The control \"Minimap on / off\" (the H key; the CONTROLS tab "
                 "sets a controller's button) switches it as you play.");
            ImGui::BeginDisabled(!p.corner_map);
            row("Minimap size");
            player_changed |= ImGui::SliderFloat("##cornermapsize", &p.corner_map_size, .25f, .8f, "%.2f");
            row("Minimap opacity");
            player_changed |= ImGui::SliderFloat("##cornermapopacity", &p.corner_map_opacity, .2f, 1.f, "%.2f");
            ImGui::EndDisabled();
            row("Pause while the map is up");
            player_changed |= OnOff("##mappauses", &p.map_pauses);
            Note("The game stops while the map is over the view, as it does for Items and Gear. Online co-op goes on.");
            row("Touch-screen menus' size");
            player_changed |= ImGui::SliderFloat("##panel", &p.panel_scale, .5f, 1.f, "%.2f");
            Note("The file select, the pause menu and the game's other menus and notices, which the 3DS shows on its "
                 "touch screen, are drawn in the middle of the view: their height there.");
            row("Behind the menus");
            player_changed |= ImGui::SliderFloat("##backdrop", &p.menu_backdrop, 0.f, 1.f, "%.2f");
            Note("How much the picture behind the file select's menus is darkened, and how dark the card under the "
                 "title's \"Press A\" is. Menus in play leave the game behind them as it is.");
            ImGui::EndDisabled();
            end_tab_item();
        }
        if (tab_item("Controls", 4)) {
            if (albw_touchpad_here()) {   // phones and tablets (#45)
                Section("TOUCH CONTROLS");
                row("Touch controls");
                player_changed |= OnOff("##touchcontrols", &p.touch_controls);
                Note("The 3DS's buttons and circle pad drawn over the game, to play with your fingers. The stick is wherever "
                     "your finger lands at the left. The map, Items, Gear and the game's other menus are touched directly. They "
                     "go away while a controller is used and come back at a touch. On by default.");
                ImGui::BeginDisabled(!p.touch_controls);
                row("Their size");
                player_changed |= ImGui::SliderFloat("##touchsize", &p.touch_size, .7f, 1.3f, "%.2f");
                row("Their opacity");
                player_changed |= ImGui::SliderFloat("##touchopacity", &p.touch_opacity, .15f, 1.f, "%.2f");
                ImGui::EndDisabled();
            }
            player_changed |= DrawControls(p, scale, label_width, default_focus);
            end_tab_item();
        }
        if (tab_item("Mods", 5)) {
            player_changed |= DrawTunics(p, label_width, default_focus);
            DrawRandomizer(label_width);
            Section("GAME MODS");
            DrawGameMods([] {});
            end_tab_item();
        }
        if (tab_item("Textures", 6)) {
            DrawTexturePacks(label_width, default_focus);
            end_tab_item();
        }
        if (tab_item("Cheats", 7)) {
            row("Invincible");
            player_changed |= OnOff("##invincible", &p.invincible);
            default_focus();
            Note("Link takes no damage: no hit, fall or trap takes a heart.");
            row("Infinite energy");
            player_changed |= OnOff("##energy", &p.infinite_energy);
            Note("The purple gauge stays where it is: items, Merge and dashing use none of it.");
            row("Max rupees");
            player_changed |= OnOff("##rupees", &p.max_rupees);
            Note("Your rupees are kept at 9999: what you spend comes back at once. Your save keeps the count.");
            end_tab_item();
        }
        if (l.report_tab && tab_item("Report", 8)) {
            if (fresh) {
                Act(OverlayAction::Kind::LauncherReportLogs);   // (the logs as they are now)
                report_logs_pending = l.report_logs.empty();     // (the game's menu reads them when the tab first opens)
            }
            DrawReport(l, label_width, default_focus);
            end_tab_item();
        }
    }
    requested_tab = -1;

    {   // the footer: a fading rule, then the controls
        const ImVec2 at = ImGui::GetCursorScreenPos();
        Theme::Rule(ImGui::GetWindowDrawList(), at.x, at.x + ImGui::GetContentRegionAvail().x, at.y,
                    Theme::Fade(Theme::Cyan, .45f * ease));
        ImGui::Dummy({0.f, 1.f});
    }
    {   // the controls along the footer, fitted to the panel's width: narrower gaps, then smaller (a PlayStation pad's
        // "Create + Options or F1 close" ran past the panel's edge at a 21:9 window's size, 2026-12-10, the user's clip)
        const char* wide = l.active ? "{MenuChoose} choose     {Tabs} tabs"
                                    : "{MenuChoose} choose     {MenuBack} back     {Tabs} tabs     {Close} close";
        const char* narrow = l.active ? "{MenuChoose} choose   {Tabs} tabs"
                                      : "{MenuChoose} choose   {MenuBack} back   {Tabs} tabs   {Close} close";
        const float room = ImGui::GetContentRegionAvail().x;
        const bool touch = ButtonGlyphs::device.load() == ButtonGlyphs::TouchScreen;
        if (touch) wide = narrow = l.active ? "Tap to choose" : "Tap to choose     Android's Back closes the menu";
        std::string help = ButtonGlyphs::Keys(wide);
        if (ImGui::CalcTextSize(help.c_str()).x > room) help = ButtonGlyphs::Keys(narrow);
        const float width = ImGui::CalcTextSize(help.c_str()).x;
        if (width <= room) {
            ImGui::TextDisabled("%s", help.c_str());
        } else {
            const float k = std::max(.75f, room / width), size = ImGui::GetFontSize() * k;
            const ImVec2 at = ImGui::GetCursorScreenPos();
            ImGui::GetWindowDrawList()->AddText(ImGui::GetFont(), size, {at.x, at.y + (ImGui::GetFontSize() - size) * .5f},
                                                ImGui::GetColorU32(ImGuiCol_TextDisabled), help.c_str());
            ImGui::Dummy({room, ImGui::GetFontSize()});
        }
    }
    ImGui::End();
    ImGui::PopStyleVar();

    // Video settings that make no preset are the player's own (set by hand, the Steam Deck button, an older version's
    // settings.ini): kept, so the Video preset row's Custom brings them back after a preset replaced them
    if (VideoPresetOf(p, e) < 0 &&
        (!p.custom_video || p.custom_resolution != e.resolution || p.custom_aniso != e.aniso ||
         p.custom_fsr != e.fsr || p.custom_frame_rate != p.frame_rate ||
         p.custom_wide_culling != p.wide_culling || p.custom_power_saving != e.power_saving)) {
        p.custom_video = true;
        p.custom_resolution = e.resolution;
        p.custom_aniso = e.aniso;
        p.custom_fsr = e.fsr;
        p.custom_frame_rate = p.frame_rate;
        p.custom_wide_culling = p.wide_culling;
        p.custom_power_saving = e.power_saving;
        player_changed = true;
    }

    {
        std::scoped_lock lock{mutex};
        player = p;
        emulator = e;
    }
    if (player_changed) {
        PlayerChanged(p.widescreen != before.widescreen || p.ultrawide != before.ultrawide || p.fill_16_10 != before.fill_16_10 ||
                      p.aspect_4_3 != before.aspect_4_3 || p.aspect_5_3 != before.aspect_5_3 ||
                      p.panel_scale != before.panel_scale || p.fit_pause != before.fit_pause);
        if (p.frame_rate != before.frame_rate) {
            Act(OverlayAction::Kind::FrameRate);
        }
    }
    if (emulator_changed) {
        EmulatorChanged();
    }

    // The focus shown from the start, so Enter, Space or the pad's button works on the focused button at once
    // (ImGui hides it until a direction is pressed, and ignores activation while it is hidden).
    if (appearing) {
        ImGui::SetNavCursorVisible(true);
    }

    // Back out of the menu with B (the bottom face button) or Escape when nothing is being edited.
    if (!ImGui::IsAnyItemActive() && (ImGui::IsKeyPressed(ImGuiKey_GamepadFaceDown, false) ||
                                      ImGui::IsKeyPressed(ImGuiKey_Escape, false) ||
                                      ImGui::IsKeyPressed(ImGuiKey_GamepadBack, false) ||
                                      ImGui::IsKeyPressed(ImGuiKey_GamepadStart, false))) {
        SetVisible(false);
    }
}

void Overlay::DrawLauncher(const LauncherSnapshot& l, float label_width,
                           const std::function<void()>& default_focus, const std::function<void()>& after_play) {
    using Code = LauncherSnapshot::Code;
    using Update = LauncherSnapshot::Update;
    const auto& style = ImGui::GetStyle();
    const ImVec4 good{.53f, .89f, .6f, 1.f}, bad{1.f, .55f, .45f, 1.f}, accent{1.f, .82f, .16f, 1.f};
    // A newer release (alinkbetweenscreens's launcher looks when it starts): put in place here, or its page
    if (l.update != Update::None) {
        ImGui::PushTextWrapPos(0.f);
        ImGui::TextColored(accent, "A Link Between Screens %s is available.", l.update_version.c_str());
        ImGui::PopTextWrapPos();
        const float half = (ImGui::GetContentRegionAvail().x - style.ItemSpacing.x) / 2.f;
        if (l.update == Update::Working) {
            if (l.update_progress >= 0.f) {
                ImGui::ProgressBar(l.update_progress, {-FLT_MIN, 0.f});
            }
        } else if (l.update_installable) {
            if (ImGui::Button(l.update == Update::Failed ? "Try again" : "Update now", {half, 0.f})) {
                Act(OverlayAction::Kind::LauncherUpdate);
            }
            ImGui::SameLine();
            if (ImGui::Button("What's new", {half, 0.f})) {
                Act(OverlayAction::Kind::LauncherUpdatePage);
            }
        } else if (ImGui::Button("Open the download page", {-FLT_MIN, 0.f})) {
            Act(OverlayAction::Kind::LauncherUpdatePage);
        }
        if (!l.update_note.empty()) {
            ImGui::PushTextWrapPos(0.f);
            if (l.update == Update::Failed) {
                ImGui::TextColored(bad, "%s", l.update_note.c_str());
            } else {
                Note(l.update_note.c_str());
            }
            ImGui::PopTextWrapPos();
        }
        ImGui::Separator();
        ImGui::Spacing();
    }
    // Play: the first and largest button, focused when it can start the game
    ImGui::BeginDisabled(!l.can_play);
    ImGui::PushStyleColor(ImGuiCol_Button, ImGui::GetStyleColorVec4(ImGuiCol_ButtonHovered));
    if (ImGui::Button("Play", {-FLT_MIN, ImGui::GetFrameHeight() * 1.7f})) {
        Act(OverlayAction::Kind::LauncherPlay);
    }
    ImGui::PopStyleColor();
    ImGui::EndDisabled();
    // Focused too when it becomes possible after the page showed (the game file and the native code still being
    // looked at in its first frame left the focus on the GAME tab: the pad's A chose the tab, 2026-12-05), and when
    // the launcher comes back after a game
    // (ImGui's first pick of a newly shown window, a frame later, could take the focus back to the tab: Play takes it
    // again for the next frames until it holds, then never against the player's own moves)
    static bool could_play = false;
    static int play_focus_frames = 0;
    if (ImGui::IsWindowAppearing() || (l.can_play && !could_play)) play_focus_frames = 30;
    if (l.can_play) {
        default_focus();
        const ImGuiID play = ImGui::GetItemID();
        if (play_focus_frames > 0) {
            play_focus_frames--;
            if (ImGui::GetFocusID() == play) {
                play_focus_frames = 0;
            } else {
                ImGui::SetFocusID(play, ImGui::GetCurrentWindow());
                ImGui::SetNavCursorVisible(true);
            }
        }
    }
    could_play = l.can_play;
    after_play();
    ImGui::Spacing();

    // The game file: typed or chosen with the file dialog
    if (l.game != game_input_from) {
        game_input_from = l.game;
        std::snprintf(game_input.data(), game_input.size(), "%s", l.game.c_str());
    }
    Label("Game file", label_width);
    const float browse = l.can_browse ? ImGui::CalcTextSize("Browse...").x + style.FramePadding.x * 2.f : 0.f;
    ImGui::SetNextItemWidth(l.can_browse ? -(browse + style.ItemSpacing.x) : -FLT_MIN);
    ImGui::InputTextWithHint("##game", "A Link Between Worlds (USA), a decrypted .3ds, .cci, .cxi or .zcci", game_input.data(),
                             game_input.size());
    if (ImGui::IsItemDeactivatedAfterEdit()) {
        Act(OverlayAction::Kind::LauncherGame, 0, game_input.data());
    }
    if (!l.can_play && l.game.empty()) {
        default_focus();
    }
    if (l.can_browse) {
        ImGui::SameLine();
        if (ImGui::Button("Browse...")) {
            Act(OverlayAction::Kind::LauncherBrowse);
        }
    }
    // alinkbetweenscreens's Android app (#27): the copy of the file chosen with Browse..., or how it ended
    const auto import_line = [&](int what) {
        if (l.import_what != what || (l.import_progress < 0.f && l.import_note.empty())) {
            return false;
        }
        ImGui::SetCursorPosX(label_width);
        if (l.import_progress >= 0.f) {
            ImGui::ProgressBar(l.import_progress, {ImGui::GetContentRegionAvail().x, 0.f}, l.import_note.c_str());
        } else {
            ImGui::PushTextWrapPos(0.f);
            ImGui::TextColored(l.import_bad ? bad : good, "%s", l.import_note.c_str());
            ImGui::PopTextWrapPos();
        }
        return true;
    };
    const bool game_import = import_line(0);
    if (!l.game_note.empty() && !(game_import && l.import_progress >= 0.f)) {
        ImGui::SetCursorPosX(label_width);
        ImGui::PushTextWrapPos(0.f);
        ImGui::TextColored(bad, "%s", l.game_note.c_str());
        ImGui::PopTextWrapPos();
    }

    // The native code: the game's code recompiled from the game file, built once
    Label("Native code", label_width);
    static constexpr const char* states[] = {"Not built yet", "Ready", "Built by another version: rebuild it",
                                             "Building...", "The build failed", "Built from another release: rebuild it"};
    const ImVec4 color = l.code == Code::Ready ? good : l.code == Code::Building ? ImGui::GetStyleColorVec4(ImGuiCol_Text) : bad;
    ImGui::PushTextWrapPos(0.f);
    ImGui::TextColored(color, "%s", states[static_cast<int>(l.code)]);
    ImGui::PopTextWrapPos();
    ImGui::SetCursorPosX(label_width);
    ImGui::BeginGroup();
    const float width = ImGui::GetContentRegionAvail().x;
    if (l.code == Code::Building) {
        if (l.progress >= 0.f) {
            ImGui::ProgressBar(l.progress, {width, 0.f});
        }
        if (ImGui::Button("Cancel", {width, 0.f})) {
            Act(OverlayAction::Kind::LauncherCancel);
        }
    } else if (!l.can_build) {
        // alinkbetweenscreens's Android app: the native code comes from a PC (its launcher's Build for Android)
#ifdef __SWITCH__
        if (l.code != Code::Ready) {
            ImGui::PushTextWrapPos(0.f);
            Note("Build it on a PC: in A Link Between Screens for Windows or Linux, choose the same game file and click Build for "
                 "Android on its Game tab (the Switch runs the same code). Copy the recomp-android folder it makes (in "
                 "its user/albw folder) to the SD card's switch/alinkbetweenscreens/user/albw folder, then start A Link Between Screens again.");
            ImGui::PopTextWrapPos();
        }
#else
        if (l.code != Code::Ready) {
            ImGui::PushTextWrapPos(0.f);
            Note(l.can_import_code
                     ? "Build it on a PC: in A Link Between Screens for Windows or Linux, choose the same game file and click "
                       "Build for Android on its Game tab. Then put the recomp-android folder it makes (in its user/albw "
                       "folder) on this device, and choose it below; or copy it into this app's user/albw folder."
                     : "Build it on a PC: in A Link Between Screens for Windows or Linux, choose the same game file and click "
                       "Build for Android on its Game tab. Then copy the recomp-android folder it makes (in its user/albw "
                       "folder) into this app's user/albw folder, shown below.");
            ImGui::PopTextWrapPos();
        }
        if (l.can_import_code) {
            ImGui::BeginDisabled(l.import_progress >= 0.f);
            if (ImGui::Button(l.code == Code::Ready ? "Import the native code again..." : "Import the native code...",
                              {width, 0.f})) {
                Act(OverlayAction::Kind::LauncherImportCode);
            }
            ImGui::EndDisabled();
            if (!l.can_play && !l.game.empty() && l.game_note.empty() && l.code != Code::Ready) {
                default_focus();
            }
            import_line(1);
        }
#endif
    } else {
        ImGui::BeginDisabled(l.game.empty() || !l.game_note.empty());
        if (ImGui::Button(l.code == Code::Missing ? "Build the native code" : "Rebuild the native code", {width, 0.f})) {
            Act(OverlayAction::Kind::LauncherBuild);
        }
        ImGui::EndDisabled();
        if (!l.can_play && !l.game.empty() && l.game_note.empty()) {
            default_focus();
        }
    }
    if (!l.code_note.empty()) {
        ImGui::PushTextWrapPos(0.f);
        Note(l.code_note.c_str());
        ImGui::PopTextWrapPos();
    }
    if (l.code == Code::Ready && !l.direct.empty()) {
        ImGui::PushTextWrapPos(0.f);
        Note(("To play without this menu, start " + l.direct + " in the program's folder.").c_str());
        ImGui::PopTextWrapPos();
    }
    if (l.android_build && l.code != Code::Building) {   // the Android app's native code, built here for it
        ImGui::Spacing();
        ImGui::BeginDisabled(l.game.empty() || !l.game_note.empty());
        if (ImGui::Button("Build for Android", {width, 0.f})) {
            Act(OverlayAction::Kind::LauncherBuildAndroid);
        }
        ImGui::EndDisabled();
        ImGui::PushTextWrapPos(0.f);
        Note(l.android_note.empty() ? "The native code for A Link Between Screens' Android app, from the same game file: a few "
                                      "minutes, then copied to the phone or handheld."
                                    : l.android_note.c_str());
        ImGui::PopTextWrapPos();
    }
    ImGui::EndGroup();
    ImGui::Spacing();

    // alinkbetweenscreens's Android app on an Adreno GPU: the game's Vulkan driver, the system's or one the player installed
    if (l.gpu_driver_option) {
        Label("GPU driver", label_width);
        ImGui::BeginGroup();
        const float half = (ImGui::GetContentRegionAvail().x - style.ItemSpacing.x) / 2.f;
        std::string current = "System driver";
        for (const auto& d : l.gpu_drivers) {
            if (d.first == l.gpu_driver) {
                current = d.second;
            }
        }
        ImGui::SetNextItemWidth(-FLT_MIN);
        if (ImGui::BeginCombo("##gpudriver", current.c_str())) {
            if (ImGui::Selectable("System driver", l.gpu_driver.empty())) {
                Act(OverlayAction::Kind::LauncherGpuDriver, 0, "");
            }
            for (const auto& d : l.gpu_drivers) {
                if (ImGui::Selectable((d.second + "##" + d.first).c_str(), d.first == l.gpu_driver)) {
                    Act(OverlayAction::Kind::LauncherGpuDriver, 0, d.first);
                }
            }
            ImGui::EndCombo();
        }
        if (ImGui::Button("Install a driver...", {half, 0.f})) {
            Act(OverlayAction::Kind::LauncherGpuDriverInstall);
        }
        ImGui::SameLine();
        ImGui::BeginDisabled(l.gpu_driver.empty());
        if (ImGui::Button("Remove it", {half, 0.f})) {
            Act(OverlayAction::Kind::LauncherGpuDriverRemove, 0, l.gpu_driver);
        }
        ImGui::EndDisabled();
        ImGui::PushTextWrapPos(0.f);
        if (!l.gpu_driver_note.empty()) {
            ImGui::TextColored(l.gpu_driver_bad ? bad : good, "%s", l.gpu_driver_note.c_str());
        }
        Note("For the game: a driver package (.zip) made for emulators like Azahar and Eden, such as Mesa's Turnip. If "
             "the game closes or draws wrongly with it, choose System driver.");
        ImGui::PopTextWrapPos();
        ImGui::EndGroup();
        ImGui::Spacing();
    }

    // alinkbetweenscreens's Android app: the user folder on the phone's storage or the SD card, and a move between them (#39).
    // The confirmation's buttons take the IDs of the one they replace, so a pad's focus stays on the first.
    if (l.place_option) {
        using Place = LauncherSnapshot::Place;
        Label("User folder", label_width);
        ImGui::BeginGroup();
        ImGui::PushTextWrapPos(0.f);
        ImGui::TextUnformatted(l.place_on_sd ? "On the SD card" : "On the phone's storage");
        const float half = (ImGui::GetContentRegionAvail().x - style.ItemSpacing.x) / 2.f;
        if (l.place == Place::Confirm) {
            ImGui::TextColored(accent, "%s", l.place_note.c_str());
            if (ImGui::Button("Move###place_a", {half, 0.f})) {
                Act(OverlayAction::Kind::LauncherPlaceConfirm);
            }
            ImGui::SameLine();
            if (ImGui::Button("Cancel###place_b", {half, 0.f})) {
                Act(OverlayAction::Kind::LauncherPlaceCancel);
            }
        } else if (l.place == Place::Moving) {
            ImGui::ProgressBar(l.place_progress >= 0.f ? l.place_progress : 0.f, {-FLT_MIN, 0.f});
            Note(l.place_note.c_str());
        } else {
            ImGui::BeginDisabled(!l.place_on_sd && !l.place_sd);
            if (ImGui::Button(l.place_on_sd ? "Move to the phone's storage###place_a" : "Move to the SD card###place_a",
                              {-FLT_MIN, 0.f})) {
                Act(OverlayAction::Kind::LauncherPlaceMove);
            }
            ImGui::EndDisabled();
            if (!l.place_note.empty()) {
                ImGui::TextColored(l.place_bad ? bad : good, "%s", l.place_note.c_str());
            } else if (!l.place_on_sd && !l.place_sd) {
                Note("No SD card was found.");
            }
        }
        Note("Uninstalling the app deletes the user folder, on the SD card too: keep a copy of your saves.");
        ImGui::PopTextWrapPos();
        ImGui::EndGroup();
        ImGui::Spacing();
    }

    // Saves from a 3DS (a Checkpoint or JKSM backup) or another emulator, in place of the ones here. The
    // confirmation's buttons take the IDs of the two they replace, so a pad's focus stays on the first.
    using Saves = LauncherSnapshot::Saves;
    static bool from_albw_native = false;   // its button, gone while it asks, had the focus: Import takes it
    Label("Saves", label_width);
    ImGui::BeginGroup();
    ImGui::PushTextWrapPos(0.f);
    {
        const float half = (ImGui::GetContentRegionAvail().x - style.ItemSpacing.x) / 2.f;
        if (l.saves == Saves::Confirm) {
            ImGui::TextColored(accent, "Import the saves in %s?", l.saves_from.c_str());
            Note(l.saves_detail.c_str());
            Note("They replace all three files here. The current ones are kept in user/albw/save-backups.");
            if (std::exchange(from_albw_native, false)) ImGui::SetKeyboardFocusHere();
            if (ImGui::Button("Import###saves_a", {half, 0.f})) {
                Act(OverlayAction::Kind::LauncherImportConfirm);
            }
            ImGui::SameLine();
            if (ImGui::Button("Cancel###saves_b", {half, 0.f})) {
                Act(OverlayAction::Kind::LauncherImportCancel);
            }
        } else {
#if defined(__ANDROID__) || defined(__SWITCH__)   // alinkbetweenscreens's Android app: no dialogs or folders to open; Find saves looks in the user folder (#76)
            ImGui::BeginDisabled(l.saves == Saves::Searching);
            if (ImGui::Button("Find saves###saves_a", {-FLT_MIN, 0.f})) {
                Act(OverlayAction::Kind::LauncherImportSaves);
            }
            ImGui::EndDisabled();
#else
            ImGui::BeginDisabled(l.saves == Saves::Searching);
            if (l.can_browse) {
                if (ImGui::Button("Import saves...###saves_a", {half, 0.f})) {
                    Act(OverlayAction::Kind::LauncherImportSaves);
                }
                ImGui::SameLine();
            }
            if (ImGui::Button("Open saves folder###saves_b", {l.can_browse ? half : -FLT_MIN, 0.f})) {
                Act(OverlayAction::Kind::LauncherSavesFolder);
            }
            if (l.albw_native_saves && ImGui::Button("Import from albw-native", {-FLT_MIN, 0.f})) {   // (#46)
                from_albw_native = true;
                Act(OverlayAction::Kind::LauncherImportAlbwNative);
            }
            ImGui::EndDisabled();
#endif
            if (l.saves == Saves::Done) {
                ImGui::TextColored(good, "%s", l.saves_note.c_str());
            } else if (l.saves == Saves::Failed) {
                ImGui::TextColored(bad, "%s", l.saves_note.c_str());
            } else if (l.saves == Saves::Searching) {
                Note(l.saves_note.c_str());
            } else if (l.can_browse) {
                Note("From a 3DS (a Checkpoint or JKSM backup), an emulator (Citra, Lime3DS, Azahar) or albw-native: "
                     "choose the folder they are in.");
            } else {
#ifdef __ANDROID__
                Note("From a 3DS (a Checkpoint or JKSM backup) or another emulator (Azahar, Citra, Lime3DS): copy "
                     "its save folder anywhere into the user folder over USB, then Find saves.");
#elif defined(__SWITCH__)
                Note("From a 3DS (a Checkpoint or JKSM backup) or another emulator (Azahar, Citra, Lime3DS): copy "
                     "its save folder anywhere into switch/alinkbetweenscreens/user on the SD card, then Find saves.");
#else
                Note(("From a 3DS or another emulator: copy its profile0, profile1 and profile2 folders into " +
                      l.saves_folder + ".").c_str());
#endif
            }
        }
    }
    ImGui::PopTextWrapPos();
    ImGui::EndGroup();
    ImGui::Spacing();
    DrawSaveSync(l, label_width);

    Note((l.version + ": the game's code runs as native code built from your own dump, on a small "
          "3DS runtime of its own. Nothing of the game comes with this program." +
          (l.updates_by_recomplauncher ? " RecompLauncher keeps it up to date." : "")).c_str());
    ImGui::Separator();
}

// alinkbetweenscreens's save sync with the player's own save server (native/runtime/albw/save_sync.cpp), shown only while it is
// on: what it did last and, when this device and another both changed the save, its two answers, each asked again
// before it is done. The question's buttons take the IDs of the two they replace, the yes the one chosen, so a pad's
// focus stays on it: chosen twice, it is done.
void Overlay::DrawSaveSync(const LauncherSnapshot& l, float label_width) {
    using Sync = LauncherSnapshot::Sync;
    if (l.sync != Sync::Conflict) sync_confirm = 0;
    if (l.sync == Sync::Off) return;
    const auto& style = ImGui::GetStyle();
    const ImVec4 good{.53f, .89f, .6f, 1.f}, bad{1.f, .55f, .45f, 1.f}, accent{.43f, .8f, .98f, 1.f};
    Label("Save sync", label_width);
    ImGui::BeginGroup();
    ImGui::PushTextWrapPos(0.f);
    if (l.sync == Sync::Synced) {
        ImGui::TextColored(good, "%s", l.sync_text.c_str());
    } else if (l.sync == Sync::Conflict || l.sync == Sync::Failed) {
        ImGui::TextColored(bad, "%s", l.sync_text.c_str());
    } else if (l.sync == Sync::Offline) {
        ImGui::TextColored(accent, "%s", l.sync_text.c_str());
    } else {
        Note(l.sync_text.c_str());
    }
    const float half = (ImGui::GetContentRegionAvail().x - style.ItemSpacing.x) / 2.f;
    if (l.sync == Sync::Conflict) {
        Note(("This device's save: changed " + (l.sync_local_when.empty() ? std::string("since the last sync")
                                                                          : l.sync_local_when) +
              ". The server's: " + l.sync_server + ".")
                 .c_str());
        if (sync_confirm == 0) {
            if (ImGui::Button("Keep this device's save###sync_a", {-FLT_MIN, 0.f})) {
                sync_confirm = 1;
            }
            if (ImGui::Button("Use the server's save###sync_b", {-FLT_MIN, 0.f})) {
                sync_confirm = 2;
            }
        } else {
            ImGui::TextColored(accent, "%s",
                               sync_confirm == 1 ? "Keep this device's save? It goes to the server as the newest; the "
                                                   "other stays in the server's history."
                               : l.sync_booted   ? "Use the server's save? It replaces this device's at the game's next "
                                                   "start."
                                                 : "Use the server's save? This device's is replaced (a copy is kept "
                                                   "in user/save-sync/backups).");
            // (the answer takes the ID of the button chosen, so pressing it again says yes)
            const bool keep = sync_confirm == 1;
            if (ImGui::Button(keep ? "Keep it###sync_a" : "Use it###sync_b", {half, 0.f})) {
                Act(keep ? OverlayAction::Kind::LauncherSyncKeep : OverlayAction::Kind::LauncherSyncUseServer);
                sync_confirm = 0;
            }
            ImGui::SameLine();
            if (ImGui::Button(keep ? "Cancel###sync_b" : "Cancel###sync_a", {half, 0.f})) {
                sync_confirm = 0;
            }
        }
    } else if (l.sync == Sync::Offline || l.sync == Sync::Failed) {
        if (ImGui::Button("Try again###sync_a", {-FLT_MIN, 0.f})) {
            Act(OverlayAction::Kind::LauncherSyncRetry);
        }
    }
    ImGui::PopTextWrapPos();
    ImGui::EndGroup();
    ImGui::Spacing();
}

// The REPORT tab (alinkbetweenscreens's launcher, launcher.cpp's bug reports section): the repository's bug report form, asked
// here and sent to GitHub Issues with the log of the play session the player chooses. Sending signs them in to GitHub
// with a code; the log goes up first, and no report goes without it.
void Overlay::DrawReport(const LauncherSnapshot& l, float label_width, const std::function<void()>& default_focus) {
    using Report = LauncherSnapshot::Report;
    const auto& style = ImGui::GetStyle();
    const ImVec4 good{.53f, .89f, .6f, 1.f}, bad{1.f, .55f, .45f, 1.f}, accent{1.f, .82f, .16f, 1.f};
    const float half = (ImGui::GetContentRegionAvail().x - style.ItemSpacing.x) / 2.f;
    const auto wrapped = [](const ImVec4& color, const std::string& text) {
        ImGui::PushTextWrapPos(0.f);
        ImGui::TextColored(color, "%s", text.c_str());
        ImGui::PopTextWrapPos();
    };
    // the logs, newest first, as the launcher found them when the tab was shown
    const auto log_list = [&] {
        for (const auto& log : l.report_logs) {
            ImGui::PushTextWrapPos(0.f);
            ImGui::TextUnformatted(log.when.c_str());
            ImGui::SameLine();
            if (log.ended_badly) ImGui::TextColored(bad, "%s", log.detail.c_str());
            else ImGui::TextDisabled("%s", log.detail.c_str());
            ImGui::PopTextWrapPos();
        }
    };

    if (!l.report_option) {   // no app to sign in with in this build, or no curl: the form on GitHub
#ifdef __ANDROID__
        Note("Bug reports go on A Link Between Screens' GitHub Issues, with the log of the play session where the problem happened. "
             "The button opens the bug report form in your browser. The logs are in the user folder's logs folder "
             "(Android/data/io.github.gminustwo.albw/files/user/logs): attach the one from that session.");
#elif defined(__SWITCH__)
        Note("Bug reports go on A Link Between Screens' GitHub Issues (github.com/gminustwo/albs/issues), with the log of the "
             "play session where the problem happened: switch/alinkbetweenscreens/user/logs on the SD card, each named by its date and time.");
#else
        Note("Bug reports go on A Link Between Screens' GitHub Issues, with the log of the play session where the problem happened. "
             "The button opens the bug report form in your browser and the logs folder: drag the log of that session "
             "into the form's Session log box.");
#endif
        if (ImGui::Button("Open the bug report form", {-FLT_MIN, 0.f})) {
            Act(OverlayAction::Kind::LauncherReportWebForm);
        }
        default_focus();
        Section("THE SESSIONS' LOGS");
        if (l.report_logs.empty()) Note("No logs yet: each start of the game writes one.");
        log_list();
        return;
    }

    if (l.report == Report::SigningIn) {
        Section("SIGN IN TO GITHUB");
        Note("Enter this code on GitHub's page, which opened in your browser:");
        {   // the code, large, in the menu's orange
            const float px = ImGui::GetFontSize() * 2.2f;
            const ImVec2 at = ImGui::GetCursorScreenPos();
            Theme::Text(ImGui::GetWindowDrawList(), Theme::title_font, px, {at.x, at.y + px * .6f}, Theme::Orange,
                        l.report_code.empty() ? "..." : l.report_code.c_str(), px * .12f, Theme::Fade(Theme::Orange, .15f));
            ImGui::Dummy({0.f, px * 1.25f});
        }
        if (ImGui::Button("Open the page again", {half, 0.f})) {
            Act(OverlayAction::Kind::LauncherReportCodePage);
        }
        default_focus();
        ImGui::SameLine();
        if (ImGui::Button("Copy the code", {half, 0.f})) {
            Act(OverlayAction::Kind::LauncherReportCopyCode);
        }
        if (ImGui::Button("Cancel", {-FLT_MIN, 0.f})) {
            Act(OverlayAction::Kind::LauncherReportCancel);
        }
        std::string page = l.report_code_page;
        if (page.rfind("https://", 0) == 0) page.erase(0, 8);
        Note(("On a phone or another computer: open " + page + " and enter the code there. Sign in with your GitHub "
              "account (a free one is enough) and allow A Link Between Screens bug reports: it may open issues on A Link Between Screens and make a gist "
              "for your log, nothing else. The report goes out under your GitHub name, so you see the replies. " +
              std::string(l.active ? "This launcher keeps the sign-in until it closes." : "The game keeps the sign-in until it closes."))
                 .c_str());
        return;
    }
    if (l.report == Report::Sending) {
        Section("SENDING");
        wrapped(accent, l.report_note + "...");
        Note("The log goes up first, then the issue that links it.");
        return;
    }
    if (l.report == Report::Sent) {
        Section("SENT");
        wrapped(good, l.report_note);
        if (ImGui::Button("Open the issue", {half, 0.f})) {
            Act(OverlayAction::Kind::LauncherReportOpenIssue);
        }
        default_focus();
        ImGui::SameLine();
        if (ImGui::Button("Write another report", {half, 0.f})) {
            Act(OverlayAction::Kind::LauncherReportNew);
            report_title.fill(0);
            report_what.fill(0);
            report_where.fill(0);
            report_setup.fill(0);
            report_media.fill(0);
            report_own_dump = report_log_checked = false;
            report_log.clear();
        }
        Note("On the issue's page you can add screenshots or a clip, and answer questions about it.");
        return;
    }

    // Idle, or Failed: the form's fields
    Note("A bug report for A Link Between Screens' GitHub Issues, sent with the log of the play session where the problem happened. "
         "One problem per report, please.");
    if (l.report == Report::Failed && !l.report_note.empty()) {   // (at the top: the page shows from there again)
        wrapped(bad, l.report_note);
        if (ImGui::Button("Open the bug report form on GitHub instead", {-FLT_MIN, 0.f})) {
            Act(OverlayAction::Kind::LauncherReportWebForm);
        }
    } else if (!l.report_note.empty()) {
        Note(l.report_note.c_str());
    }
    Section("SESSION LOG");
    const LauncherSnapshot::SessionLog* chosen = nullptr;   // by its file name; the newest when none was chosen
    for (const auto& log : l.report_logs) {
        if (log.name == report_log) chosen = &log;
    }
    if (!chosen && !l.report_logs.empty()) chosen = &l.report_logs.front();
    Label("The session", label_width);
    if (!chosen) {
        ImGui::TextDisabled("No logs yet: each start of the game writes one");
    } else {
        ImGui::SetNextItemWidth(-FLT_MIN);
        if (ImGui::BeginCombo("##reportlog", chosen->when.c_str())) {
            for (const auto& log : l.report_logs) {
                if (ImGui::Selectable((log.when + ": " + log.detail + "##" + log.name).c_str(), &log == chosen)) {
                    report_log = log.name;
                }
                if (&log == chosen) ImGui::SetItemDefaultFocus();
            }
            ImGui::EndCombo();
        }
        default_focus();
        if (report_logs_pending) {   // (they came a frame after the tab opened: the list, not the button below it)
            report_logs_pending = false;
            ImGui::SetFocusID(ImGui::GetItemID(), ImGui::GetCurrentWindow());
            ImGui::SetNavCursorVisible(true);
        }
        ImGui::SetCursorPosX(label_width);
        if (chosen->ended_badly) wrapped(bad, chosen->detail);
        else wrapped(ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled), chosen->detail);
    }
    Note(l.active ? "Each start of the game writes its own log, named by when it started (the newest 10 are kept). Choose "
                    "the one from the session where the problem happened, not a later start."
                  : "Each start of the game writes its own log. This session's is first: it goes up as it is now. For a "
                    "problem in an earlier session, choose that one.");
#ifndef __ANDROID__
    if (ImGui::Button("Open the logs folder", {-FLT_MIN, 0.f})) {
        Act(OverlayAction::Kind::LauncherReportLogsFolder);
    }
#endif
    if (!chosen) default_focus();

    const float line = ImGui::GetTextLineHeight();
    const auto note_under = [&](const char* text) {   // a field's explanation, under it in its column
        ImGui::SetCursorPosX(label_width);
        ImGui::PushTextWrapPos(0.f);
        Note(text);
        ImGui::PopTextWrapPos();
    };
    // Leaving a field keeps what was typed: ImGui's Escape (and a pad's B, the way out of a box of several lines)
    // puts back what the field held before, which would throw a written report away
    static std::string typed[5];
    const auto keep = [](std::string& kept, char* buf, std::size_t size) {
        if (ImGui::IsItemActive()) {
            kept = buf;
        } else if (ImGui::IsItemDeactivated() && kept != buf) {
            std::snprintf(buf, size, "%s", kept.c_str());
        }
    };
    Section("THE PROBLEM");
    Label("Title", label_width);
    ImGui::SetNextItemWidth(-FLT_MIN);
    ImGui::InputTextWithHint("##reporttitle", "Short: what went wrong, and where", report_title.data(), report_title.size());
    keep(typed[0], report_title.data(), report_title.size());
    Label("What happened?", label_width);
    ImGui::InputTextMultiline("##reportwhat", report_what.data(), report_what.size(), {-FLT_MIN, line * 4.5f});
    keep(typed[1], report_what.data(), report_what.size());
    note_under("What you saw or heard, and what you expected instead.");
    Label("Where, and how to make it happen", label_width);
    ImGui::InputTextMultiline("##reportwhere", report_where.data(), report_where.size(), {-FLT_MIN, line * 4.5f});
    keep(typed[2], report_where.data(), report_where.size());
    note_under("The area (or a menu, a cutscene, the launcher) and the moment. Does it happen every time? The steps to "
               "get there help a lot.");
    Section("IF YOU CAN");
    Label("Your setup", label_width);
    ImGui::InputTextMultiline("##reportsetup", report_setup.data(), report_setup.size(), {-FLT_MIN, line * 3.f});
    keep(typed[3], report_setup.data(), report_setup.size());
    note_under("Your controller and whether you start A Link Between Screens through Steam, your display and aspect ratio, the frame "
               "rate, texture packs or game mods. Your PC, graphics, controllers and settings are in the log already.");
    Label("Screenshots or video", label_width);
    ImGui::SetNextItemWidth(-FLT_MIN);
    ImGui::InputTextWithHint("##reportmedia", "Links to them", report_media.data(), report_media.size());
    keep(typed[4], report_media.data(), report_media.size());
    note_under("Or add them on the issue's page once it is sent.");

    Section("BEFORE YOU SEND IT");
    OnOff("I'm playing my own decrypted dump of the USA release (CTR-P-A9AE)##reportdump", &report_own_dump);
    OnOff("The log above is from the play session where the problem happened, not from a later start of the game "
          "(I checked its date and time)##reportlogok",
          &report_log_checked);
    Note("The report and the log go on GitHub, where anyone can read them. The log names no account, and it writes "
         "your home folder as ~ or %USERPROFILE%.");

    std::vector<const char*> missing;
    if (!chosen) missing.push_back("a log");
    if (!report_title[0]) missing.push_back("a title");
    if (!report_what[0]) missing.push_back("what happened");
    if (!report_where[0]) missing.push_back("where and how");
    if (!report_own_dump || !report_log_checked) missing.push_back("both checks");
    ImGui::BeginDisabled(!missing.empty());
    ImGui::PushStyleColor(ImGuiCol_Button, ImGui::GetStyleColorVec4(ImGuiCol_ButtonHovered));
    if (ImGui::Button(l.report_signed_in ? "Send the report" : "Sign in to GitHub and send",
                      {-FLT_MIN, ImGui::GetFrameHeight() * 1.5f}) &&
        missing.empty() && chosen) {
        std::string fields = chosen->name;
        for (const char* text : {report_title.data(), report_what.data(), report_where.data(), report_setup.data(),
                                 report_media.data()}) {
            fields += '\x1f';
            fields += text;
        }
        Act(OverlayAction::Kind::LauncherReportSend, 0, fields);
    }
    ImGui::PopStyleColor();
    ImGui::EndDisabled();
    if (!missing.empty()) {
        std::string needs = "To send it: ";
        for (std::size_t i = 0; i < missing.size(); ++i) {
            needs += (i == 0 ? "" : i + 1 == missing.size() ? " and " : ", ") + std::string(missing[i]);
        }
        Note((needs + ".").c_str());
    } else if (l.report == Report::Failed && !l.report_note.empty()) {
        wrapped(bad, l.report_note);   // (and at the top)
    } else if (!l.report_signed_in) {
        Note("GitHub's sign-in page opens with a code to enter: the report then goes out under your GitHub name.");
    }
}

Overlay& GetOverlay() {
    static Overlay overlay;
    return overlay;
}

} // namespace ALBW
