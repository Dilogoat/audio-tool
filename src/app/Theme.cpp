#include "Theme.hpp"

#include "Resources.hpp"
#include "resource_ids.h"

#include <imgui_internal.h>
#include <implot.h>

#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdio>

namespace theme {
namespace {

Fonts g_fonts;
float g_dpi = 1.0f;

ImFont* add_font(int resource_id, float size, const char* name) {
    const auto blob = resources::load(resource_id);
    if (!blob) {
        return nullptr;
    }
    ImFontConfig cfg;
    // The data lives in the executable image; the atlas must not free it.
    cfg.FontDataOwnedByAtlas = false;
    std::snprintf(cfg.Name, sizeof(cfg.Name), "%s", name);
    return ImGui::GetIO().Fonts->AddFontFromMemoryTTF(const_cast<std::uint8_t*>(blob.data),
                                                      static_cast<int>(blob.size), size, &cfg);
}

void vtext(std::uint32_t rgb, bool colored, const char* fmt, va_list args) {
    if (colored) {
        ImGui::PushStyleColor(ImGuiCol_Text, vec(rgb));
    }
    ImGui::TextV(fmt, args);
    if (colored) {
        ImGui::PopStyleColor();
    }
}

}  // namespace

const Fonts& fonts() { return g_fonts; }
float dpi() { return g_dpi; }

void load_fonts() {
    ImGuiIO& io = ImGui::GetIO();
    g_fonts.ui = add_font(IDR_FONT_SANS, kUiSize, "IBM Plex Sans");
    g_fonts.ui_bold = add_font(IDR_FONT_SANS_SEMIBOLD, kUiSize, "IBM Plex Sans SemiBold");
    g_fonts.display = add_font(IDR_FONT_SANS_CONDENSED_BOLD, 20.0f, "IBM Plex Sans Condensed Bold");
    g_fonts.mono = add_font(IDR_FONT_MONO, kMonoSize, "IBM Plex Mono");
    ImFont* fallback = io.Fonts->Fonts.empty() ? io.Fonts->AddFontDefault() : nullptr;
    if (!g_fonts.ui) g_fonts.ui = fallback ? fallback : io.Fonts->Fonts[0];
    if (!g_fonts.ui_bold) g_fonts.ui_bold = g_fonts.ui;
    if (!g_fonts.display) g_fonts.display = g_fonts.ui_bold;
    if (!g_fonts.mono) g_fonts.mono = g_fonts.ui;
    io.FontDefault = g_fonts.ui;
}

void apply_style(float dpi_scale) {
    g_dpi = dpi_scale;
    ImGuiStyle& style = ImGui::GetStyle();
    style = ImGuiStyle();
    ImGui::StyleColorsDark(&style);

    style.WindowRounding = 4.0f;
    style.ChildRounding = 3.0f;
    style.FrameRounding = 3.0f;
    style.PopupRounding = 3.0f;
    style.GrabRounding = 3.0f;
    style.TabRounding = 3.0f;
    style.ScrollbarRounding = 3.0f;
    style.WindowPadding = ImVec2(12, 12);
    style.FramePadding = ImVec2(8, 6);
    style.CellPadding = ImVec2(8, 5);
    style.ItemSpacing = ImVec2(6, 6);
    style.ItemInnerSpacing = ImVec2(6, 4);
    style.IndentSpacing = 14.0f;
    style.ScrollbarSize = 10.0f;
    style.GrabMinSize = 12.0f;
    style.WindowBorderSize = 1.0f;
    style.ChildBorderSize = 1.0f;
    style.PopupBorderSize = 1.0f;
    style.FrameBorderSize = 1.0f;
    style.TabBorderSize = 0.0f;
    style.SeparatorTextBorderSize = 1.0f;
    style.WindowTitleAlign = ImVec2(0.0f, 0.5f);
    style.SelectableTextAlign = ImVec2(0.0f, 0.5f);
    style.AntiAliasedLines = true;
    style.AntiAliasedFill = true;
    style.ScaleAllSizes(dpi_scale);
    style.FontScaleDpi = dpi_scale;
    style.FontSizeBase = kUiSize;

    ImVec4* c = style.Colors;
    c[ImGuiCol_Text] = vec(kText);
    c[ImGuiCol_TextDisabled] = vec(kText3);
    c[ImGuiCol_WindowBg] = vec(kGround);
    c[ImGuiCol_ChildBg] = vec(kGround, 0.0f);
    c[ImGuiCol_PopupBg] = vec(kPanel);
    c[ImGuiCol_Border] = vec(kLineStrong);
    c[ImGuiCol_BorderShadow] = vec(0, 0.0f);
    c[ImGuiCol_FrameBg] = vec(kField);
    c[ImGuiCol_FrameBgHovered] = vec(kHover);
    c[ImGuiCol_FrameBgActive] = vec(kHover);
    c[ImGuiCol_TitleBg] = vec(kPanel);
    c[ImGuiCol_TitleBgActive] = vec(kPanel);
    c[ImGuiCol_TitleBgCollapsed] = vec(kPanel);
    c[ImGuiCol_MenuBarBg] = vec(kPanel);
    c[ImGuiCol_ScrollbarBg] = vec(kGround, 0.0f);
    c[ImGuiCol_ScrollbarGrab] = vec(kLineStrong);
    c[ImGuiCol_ScrollbarGrabHovered] = vec(kText3);
    c[ImGuiCol_ScrollbarGrabActive] = vec(kText2);
    c[ImGuiCol_CheckMark] = vec(kCyan);
    c[ImGuiCol_SliderGrab] = vec(kCyan);
    c[ImGuiCol_SliderGrabActive] = vec(kCyanHi);
    c[ImGuiCol_Button] = vec(kField);
    c[ImGuiCol_ButtonHovered] = vec(kHover);
    c[ImGuiCol_ButtonActive] = vec(kLineStrong);
    c[ImGuiCol_Header] = vec(kHover);
    c[ImGuiCol_HeaderHovered] = vec(kHover);
    c[ImGuiCol_HeaderActive] = vec(kLineStrong);
    c[ImGuiCol_Separator] = vec(kLine);
    c[ImGuiCol_SeparatorHovered] = vec(kLineStrong);
    c[ImGuiCol_SeparatorActive] = vec(kCyan);
    c[ImGuiCol_ResizeGrip] = vec(kLine);
    c[ImGuiCol_ResizeGripHovered] = vec(kLineStrong);
    c[ImGuiCol_ResizeGripActive] = vec(kCyan);
    c[ImGuiCol_InputTextCursor] = vec(kCyan);
    c[ImGuiCol_Tab] = vec(kPanel);
    c[ImGuiCol_TabHovered] = vec(kHover);
    c[ImGuiCol_TabSelected] = vec(kField);
    c[ImGuiCol_TabSelectedOverline] = vec(kCyan);
    c[ImGuiCol_TabDimmed] = vec(kPanel);
    c[ImGuiCol_TabDimmedSelected] = vec(kField);
    c[ImGuiCol_PlotLines] = vec(kCyan);
    c[ImGuiCol_PlotLinesHovered] = vec(kCyanHi);
    c[ImGuiCol_PlotHistogram] = vec(kCyan);
    c[ImGuiCol_PlotHistogramHovered] = vec(kCyanHi);
    c[ImGuiCol_TableHeaderBg] = vec(kPanel);
    c[ImGuiCol_TableBorderStrong] = vec(kLine);
    c[ImGuiCol_TableBorderLight] = vec(kLine);
    c[ImGuiCol_TableRowBg] = vec(0, 0.0f);
    c[ImGuiCol_TableRowBgAlt] = vec(0xFFFFFF, 0.015f);
    c[ImGuiCol_TextLink] = vec(kCyan);
    c[ImGuiCol_TextSelectedBg] = vec(kCyan, 0.28f);
    c[ImGuiCol_DragDropTarget] = vec(kCyan);
    c[ImGuiCol_NavCursor] = vec(kCyan);
    c[ImGuiCol_NavWindowingHighlight] = vec(kCyan);
    c[ImGuiCol_NavWindowingDimBg] = vec(kGround, 0.6f);
    c[ImGuiCol_ModalWindowDimBg] = vec(kGround, 0.72f);

    // ImPlot: plots sit flush in their lanes; axes, grid and text in the
    // tertiary tones so data carries the colour.
    ImPlotStyle& ps = ImPlot::GetStyle();
    ps = ImPlotStyle();
    ps.PlotPadding = ImVec2(0, 0);
    ps.LabelPadding = ImVec2(4, 2);
    ps.LegendPadding = ImVec2(6, 4);
    ps.LegendInnerPadding = ImVec2(4, 2);
    ps.LegendSpacing = ImVec2(8, 0);
    ps.MousePosPadding = ImVec2(8, 8);
    ps.PlotBorderSize = 0.0f;
    ps.MinorAlpha = 0.5f;
    ps.MajorTickLen = ImVec2(4, 4);
    ps.MinorTickLen = ImVec2(2, 2);
    ps.PlotDefaultSize = ImVec2(400, 200);
    ps.PlotMinSize = ImVec2(60, 20);
    ps.Colors[ImPlotCol_FrameBg] = vec(kGround, 0.0f);
    ps.Colors[ImPlotCol_PlotBg] = vec(kGround);
    ps.Colors[ImPlotCol_PlotBorder] = vec(kLine);
    ps.Colors[ImPlotCol_LegendBg] = vec(kPanel, 0.92f);
    ps.Colors[ImPlotCol_LegendBorder] = vec(kLine);
    ps.Colors[ImPlotCol_LegendText] = vec(kText2);
    ps.Colors[ImPlotCol_TitleText] = vec(kText);
    ps.Colors[ImPlotCol_InlayText] = vec(kText2);
    ps.Colors[ImPlotCol_AxisText] = vec(kText3);
    ps.Colors[ImPlotCol_AxisGrid] = vec(kLine, 0.55f);
    ps.Colors[ImPlotCol_AxisTick] = vec(kLine);
    ps.Colors[ImPlotCol_AxisBg] = vec(0, 0.0f);
    ps.Colors[ImPlotCol_AxisBgHovered] = vec(kHover, 0.5f);
    ps.Colors[ImPlotCol_AxisBgActive] = vec(kHover, 0.8f);
    ps.Colors[ImPlotCol_Selection] = vec(kCyan, 0.6f);
    ps.Colors[ImPlotCol_Crosshairs] = vec(kText2, 0.6f);
}

// ---------------------------------------------------------------------------

std::uint32_t marker_rgb(audio_core::MarkerType type) {
    switch (type) {
        case audio_core::MarkerType::Pause: return kPause;
        case audio_core::MarkerType::Click: return kClick;
        case audio_core::MarkerType::Breath: return kBreath;
        case audio_core::MarkerType::Filler: return kFiller;
        case audio_core::MarkerType::Repeat: return kRepeat;
        default: return kText3;
    }
}

char marker_glyph_char(audio_core::MarkerType type) {
    switch (type) {
        case audio_core::MarkerType::Pause: return 'P';
        case audio_core::MarkerType::Click: return 'C';
        case audio_core::MarkerType::Breath: return 'B';
        case audio_core::MarkerType::Filler: return 'F';
        case audio_core::MarkerType::Repeat: return 'R';
        default: return 'S';
    }
}

const char* marker_name(audio_core::MarkerType type) {
    switch (type) {
        case audio_core::MarkerType::Pause: return "Pause";
        case audio_core::MarkerType::Click: return "Click";
        case audio_core::MarkerType::Breath: return "Breath";
        case audio_core::MarkerType::Filler: return "Filler";
        case audio_core::MarkerType::Repeat: return "Repeat";
        default: return "Speech";
    }
}

void draw_marker_glyph(ImDrawList* dl, ImVec2 pos, audio_core::MarkerType type, float size, bool dim) {
    const float a = dim ? 0.45f : 1.0f;
    dl->AddRectFilled(pos, ImVec2(pos.x + size, pos.y + size), col(marker_rgb(type), a), px(2.0f));
    const char letter[2] = {marker_glyph_char(type), '\0'};
    ImGui::PushFont(g_fonts.mono, size * 0.78f / std::max(0.01f, g_dpi));
    const ImVec2 ts = ImGui::CalcTextSize(letter);
    dl->AddText(ImVec2(pos.x + (size - ts.x) * 0.5f, pos.y + (size - ts.y) * 0.5f), col(0x0A0D0F, dim ? 0.8f : 1.0f),
                letter);
    ImGui::PopFont();
}

void marker_glyph(audio_core::MarkerType type, float size, bool dim) {
    const ImVec2 pos = ImGui::GetCursorScreenPos();
    const float y_off = std::max(0.0f, (ImGui::GetTextLineHeight() - size) * 0.5f);
    ImGui::Dummy(ImVec2(size, ImGui::GetTextLineHeight()));
    draw_marker_glyph(ImGui::GetWindowDrawList(), ImVec2(pos.x, pos.y + y_off), type, size, dim);
}

// ---------------------------------------------------------------------------

void text_mono(const char* fmt, ...) {
    ImGui::PushFont(g_fonts.mono, kMonoSize);
    va_list args;
    va_start(args, fmt);
    ImGui::TextV(fmt, args);
    va_end(args);
    ImGui::PopFont();
}

void text_mono_colored(std::uint32_t rgb, const char* fmt, ...) {
    ImGui::PushFont(g_fonts.mono, kMonoSize);
    va_list args;
    va_start(args, fmt);
    vtext(rgb, true, fmt, args);
    va_end(args);
    ImGui::PopFont();
}

void text_colored(std::uint32_t rgb, const char* fmt, ...) {
    va_list args;
    va_start(args, fmt);
    vtext(rgb, true, fmt, args);
    va_end(args);
}

void text_dim(const char* fmt, ...) {
    va_list args;
    va_start(args, fmt);
    vtext(kText2, true, fmt, args);
    va_end(args);
}

void text_bold(const char* fmt, ...) {
    ImGui::PushFont(g_fonts.ui_bold, 0.0f);
    va_list args;
    va_start(args, fmt);
    ImGui::TextV(fmt, args);
    va_end(args);
    ImGui::PopFont();
}

std::string timecode(double sec, bool with_hours) {
    if (!(sec >= 0.0)) sec = 0.0;
    const long long total_ms = static_cast<long long>(std::llround(sec * 1000.0));
    const long long ms = total_ms % 1000;
    const long long s = (total_ms / 1000) % 60;
    const long long m = (total_ms / 60000) % 60;
    const long long h = total_ms / 3600000;
    char buf[32];
    if (with_hours) {
        std::snprintf(buf, sizeof(buf), "%02lld:%02lld:%02lld.%03lld", h, m, s, ms);
    } else {
        std::snprintf(buf, sizeof(buf), "%02lld:%02lld.%03lld", h * 60 + m, s, ms);
    }
    return buf;
}

std::string duration_label(double sec) {
    char buf[32];
    if (sec < 0.1) {
        std::snprintf(buf, sizeof(buf), "%.0f ms", sec * 1000.0);
    } else if (sec < 60.0) {
        std::snprintf(buf, sizeof(buf), "%.2f s", sec);
    } else {
        std::snprintf(buf, sizeof(buf), "%d:%04.1f", static_cast<int>(sec / 60.0), std::fmod(sec, 60.0));
    }
    return buf;
}

void tooltip(const char* text, const char* keys) {
    if (!ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled | ImGuiHoveredFlags_DelayShort)) {
        return;
    }
    ImGui::BeginTooltip();
    ImGui::PushTextWrapPos(px(340.0f));
    ImGui::TextUnformatted(text);
    if (keys && keys[0]) {
        ImGui::PushFont(g_fonts.mono, kMonoSmall);
        ImGui::PushStyleColor(ImGuiCol_Text, vec(kCyan));
        ImGui::TextUnformatted(keys);
        ImGui::PopStyleColor();
        ImGui::PopFont();
    }
    ImGui::PopTextWrapPos();
    ImGui::EndTooltip();
}

// ---------------------------------------------------------------------------

bool button(const char* label, const ButtonOpts& o) {
    const ImGuiStyle& style = ImGui::GetStyle();
    const char* label_end = ImGui::FindRenderedTextEnd(label);
    const bool bold = o.kind == ButtonKind::Primary || o.kind == ButtonKind::Accept || o.kind == ButtonKind::Reject ||
                      (o.kind == ButtonKind::Toggle && o.selected);
    ImFont* font = bold ? g_fonts.ui_bold : g_fonts.ui;

    ImGui::PushFont(font, 0.0f);
    const ImVec2 label_size = ImGui::CalcTextSize(label, label_end);
    ImGui::PopFont();
    ImVec2 key_size(0, 0);
    if (o.key) {
        ImGui::PushFont(g_fonts.mono, kMonoSmall);
        key_size = ImGui::CalcTextSize(o.key);
        ImGui::PopFont();
    }
    const float icon_size = o.icon != IconId::Count ? std::floor(ImGui::GetFontSize() * 1.15f) : 0.0f;
    const float gap = px(5.0f);
    float content_w = label_size.x;
    if (icon_size > 0) content_w += icon_size + (label_size.x > 0 ? gap : 0.0f);
    if (o.key) content_w += gap + key_size.x;

    const float h = o.height > 0 ? o.height : ImGui::GetFrameHeight();
    float w = content_w + style.FramePadding.x * 2.0f + (o.kind == ButtonKind::Primary ? px(4.0f) : 0.0f);
    if (o.width > 0) w = o.width;
    if (o.width < 0) w = std::max(w, ImGui::GetContentRegionAvail().x + o.width + 1.0f);

    const ImVec2 pos = ImGui::GetCursorScreenPos();
    const bool pressed = ImGui::InvisibleButton(label, ImVec2(w, h));
    const bool hovered = ImGui::IsItemHovered();
    const bool held = ImGui::IsItemActive();

    std::uint32_t bg = kField, border = kLineStrong, fg = kText;
    float bg_a = 1.0f;
    switch (o.kind) {
        case ButtonKind::Primary:
            bg = hovered ? kCyanHi : kCyan;
            border = bg;
            fg = kCyanInk;
            break;
        case ButtonKind::Accept:
            bg = kCyan;
            bg_a = hovered ? 0.26f : 0.16f;
            border = kCyan;
            fg = kCyan;
            break;
        case ButtonKind::Reject:
            bg = kCoral;
            bg_a = hovered ? 0.26f : 0.16f;
            border = kCoral;
            fg = kCoral;
            break;
        case ButtonKind::Ghost:
            bg = kHover;
            bg_a = hovered ? 1.0f : 0.0f;
            border = kLineStrong;
            fg = hovered ? kText : kText2;
            break;
        case ButtonKind::Toggle:
            if (o.selected) {
                bg = kCyan;
                bg_a = 0.16f;
                border = kCyan;
                fg = kCyan;
            } else {
                bg = hovered ? kHover : kField;
                fg = kText2;
            }
            break;
        default:
            bg = hovered ? kHover : kField;
            break;
    }
    if (held && o.kind != ButtonKind::Primary) {
        border = kCyan;
    }
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float r = style.FrameRounding;
    if (bg_a > 0.0f) {
        dl->AddRectFilled(pos, ImVec2(pos.x + w, pos.y + h), col(bg, bg_a), r);
    }
    if (o.kind != ButtonKind::Ghost || hovered) {
        dl->AddRect(pos, ImVec2(pos.x + w, pos.y + h), col(border), r, 0, std::max(1.0f, std::floor(g_dpi)));
    }

    float x = pos.x + std::floor((w - content_w) * 0.5f);
    if (icon_size > 0) {
        icons::draw(dl, o.icon, ImVec2(x, pos.y + std::floor((h - icon_size) * 0.5f)), icon_size, col(fg));
        x += icon_size + (label_size.x > 0 ? gap : 0.0f);
    }
    ImGui::PushFont(font, 0.0f);
    dl->AddText(ImVec2(x, pos.y + std::floor((h - label_size.y) * 0.5f)), col(fg), label, label_end);
    ImGui::PopFont();
    x += label_size.x + gap;
    if (o.key) {
        ImGui::PushFont(g_fonts.mono, kMonoSmall);
        dl->AddText(ImVec2(x, pos.y + std::floor((h - key_size.y) * 0.5f) + px(0.5f)), col(fg, 0.62f), o.key);
        ImGui::PopFont();
    }
    return pressed;
}

void draw_glyph(ImDrawList* dl, Glyph glyph, ImVec2 c, float s, ImU32 color) {
    const float h = s * 0.5f;
    const float t = std::max(1.0f, s * 0.12f);
    switch (glyph) {
        case Glyph::Play:
            dl->AddTriangleFilled(ImVec2(c.x - h * 0.7f, c.y - h), ImVec2(c.x - h * 0.7f, c.y + h),
                                  ImVec2(c.x + h * 0.9f, c.y), color);
            break;
        case Glyph::Stop:
            dl->AddRectFilled(ImVec2(c.x - h * 0.8f, c.y - h * 0.8f), ImVec2(c.x + h * 0.8f, c.y + h * 0.8f), color,
                              px(1.0f));
            break;
        case Glyph::Pause:
            dl->AddRectFilled(ImVec2(c.x - h * 0.8f, c.y - h), ImVec2(c.x - h * 0.2f, c.y + h), color);
            dl->AddRectFilled(ImVec2(c.x + h * 0.2f, c.y - h), ImVec2(c.x + h * 0.8f, c.y + h), color);
            break;
        case Glyph::Back:
            dl->AddTriangleFilled(ImVec2(c.x, c.y - h * 0.8f), ImVec2(c.x, c.y + h * 0.8f), ImVec2(c.x - h, c.y),
                                  color);
            dl->AddTriangleFilled(ImVec2(c.x + h, c.y - h * 0.8f), ImVec2(c.x + h, c.y + h * 0.8f), ImVec2(c.x, c.y),
                                  color);
            break;
        case Glyph::Forward:
            dl->AddTriangleFilled(ImVec2(c.x - h, c.y - h * 0.8f), ImVec2(c.x - h, c.y + h * 0.8f), ImVec2(c.x, c.y),
                                  color);
            dl->AddTriangleFilled(ImVec2(c.x, c.y - h * 0.8f), ImVec2(c.x, c.y + h * 0.8f), ImVec2(c.x + h, c.y),
                                  color);
            break;
        case Glyph::Close:
            dl->AddLine(ImVec2(c.x - h * 0.7f, c.y - h * 0.7f), ImVec2(c.x + h * 0.7f, c.y + h * 0.7f), color, t);
            dl->AddLine(ImVec2(c.x - h * 0.7f, c.y + h * 0.7f), ImVec2(c.x + h * 0.7f, c.y - h * 0.7f), color, t);
            break;
        case Glyph::Chevron:
            dl->AddLine(ImVec2(c.x - h * 0.3f, c.y - h * 0.6f), ImVec2(c.x + h * 0.3f, c.y), color, t);
            dl->AddLine(ImVec2(c.x + h * 0.3f, c.y), ImVec2(c.x - h * 0.3f, c.y + h * 0.6f), color, t);
            break;
        case Glyph::Plus:
            dl->AddLine(ImVec2(c.x - h * 0.7f, c.y), ImVec2(c.x + h * 0.7f, c.y), color, t);
            dl->AddLine(ImVec2(c.x, c.y - h * 0.7f), ImVec2(c.x, c.y + h * 0.7f), color, t);
            break;
    }
}

bool glyph_button(const char* id, Glyph glyph, const char* tooltip_text, const char* keys, bool primary) {
    const float h = ImGui::GetFrameHeight();
    const float w = std::floor(h * 1.15f);
    const ImVec2 pos = ImGui::GetCursorScreenPos();
    const bool pressed = ImGui::InvisibleButton(id, ImVec2(w, h));
    const bool hovered = ImGui::IsItemHovered();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float r = ImGui::GetStyle().FrameRounding;
    if (primary) {
        dl->AddRectFilled(pos, ImVec2(pos.x + w, pos.y + h), col(kCyan, hovered ? 0.28f : 0.18f), r);
        dl->AddRect(pos, ImVec2(pos.x + w, pos.y + h), col(kCyan), r);
    } else {
        dl->AddRectFilled(pos, ImVec2(pos.x + w, pos.y + h), col(hovered ? kHover : kField), r);
        dl->AddRect(pos, ImVec2(pos.x + w, pos.y + h), col(kLineStrong), r);
    }
    draw_glyph(dl, glyph, ImVec2(pos.x + w * 0.5f, pos.y + h * 0.5f), std::floor(h * 0.36f),
               col(primary ? kCyan : kText));
    if (tooltip_text) {
        tooltip(tooltip_text, keys);
    }
    return pressed;
}

bool segmented(const char* id, const char* const* labels, int count, int* current, const char* const* keys,
               float item_width) {
    ImGui::PushID(id);
    const ImGuiStyle& style = ImGui::GetStyle();
    const float h = ImGui::GetFrameHeight();
    const ImVec2 start = ImGui::GetCursorScreenPos();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    bool changed = false;
    float x = start.x;
    float widths[16];
    count = std::min(count, 16);
    for (int i = 0; i < count; ++i) {
        const bool sel = *current == i;
        ImGui::PushFont(sel ? g_fonts.ui_bold : g_fonts.ui, 0.0f);
        float w = ImGui::CalcTextSize(labels[i]).x;
        ImGui::PopFont();
        if (keys && keys[i]) {
            ImGui::PushFont(g_fonts.mono, kMonoSmall);
            w += ImGui::CalcTextSize(keys[i]).x + px(5.0f);
            ImGui::PopFont();
        }
        widths[i] = item_width > 0 ? item_width : w + style.FramePadding.x * 2.0f;
    }
    float total = 0;
    for (int i = 0; i < count; ++i) total += widths[i];
    dl->AddRectFilled(start, ImVec2(start.x + total, start.y + h), col(kField), style.FrameRounding);
    for (int i = 0; i < count; ++i) {
        const bool sel = *current == i;
        ImGui::SetCursorScreenPos(ImVec2(x, start.y));
        ImGui::PushID(i);
        if (ImGui::InvisibleButton("##seg", ImVec2(widths[i], h))) {
            if (*current != i) {
                *current = i;
                changed = true;
            }
        }
        const bool hovered = ImGui::IsItemHovered();
        ImGui::PopID();
        const ImVec2 a(x, start.y), b(x + widths[i], start.y + h);
        if (sel) {
            dl->AddRectFilled(a, b, col(kCyan, 0.16f), style.FrameRounding);
        } else if (hovered) {
            dl->AddRectFilled(a, b, col(kHover), style.FrameRounding);
        }
        if (i > 0) {
            dl->AddLine(ImVec2(x, start.y + px(1)), ImVec2(x, start.y + h - px(1)), col(kLineStrong));
        }
        float tx = x + style.FramePadding.x;
        if (item_width > 0) {
            ImGui::PushFont(sel ? g_fonts.ui_bold : g_fonts.ui, 0.0f);
            float w = ImGui::CalcTextSize(labels[i]).x;
            ImGui::PopFont();
            if (keys && keys[i]) {
                ImGui::PushFont(g_fonts.mono, kMonoSmall);
                w += ImGui::CalcTextSize(keys[i]).x + px(5.0f);
                ImGui::PopFont();
            }
            tx = x + std::floor((widths[i] - w) * 0.5f);
        }
        const std::uint32_t fg = sel ? kCyan : kText2;
        if (keys && keys[i]) {
            ImGui::PushFont(g_fonts.mono, kMonoSmall);
            const ImVec2 ks = ImGui::CalcTextSize(keys[i]);
            dl->AddText(ImVec2(tx, start.y + std::floor((h - ks.y) * 0.5f)), col(fg, sel ? 1.0f : 0.7f), keys[i]);
            ImGui::PopFont();
            tx += ks.x + px(5.0f);
        }
        ImGui::PushFont(sel ? g_fonts.ui_bold : g_fonts.ui, 0.0f);
        const ImVec2 ls = ImGui::CalcTextSize(labels[i]);
        dl->AddText(ImVec2(tx, start.y + std::floor((h - ls.y) * 0.5f)), col(sel ? kCyan : kText), labels[i]);
        ImGui::PopFont();
        x += widths[i];
    }
    dl->AddRect(start, ImVec2(start.x + total, start.y + h), col(kLineStrong), style.FrameRounding);
    ImGui::SetCursorScreenPos(start);
    ImGui::Dummy(ImVec2(total, h));
    ImGui::PopID();
    return changed;
}

ImVec2 badge_size(const char* text) {
    ImGui::PushFont(g_fonts.ui_bold, kSmallSize);
    const ImVec2 ts = ImGui::CalcTextSize(text);
    ImGui::PopFont();
    return ImVec2(ts.x + px(12.0f), ts.y + px(4.0f));
}

void draw_badge(ImDrawList* dl, ImVec2 pos, const char* text, BadgeKind kind) {
    const ImVec2 sz = badge_size(text);
    std::uint32_t edge = kLineStrong, fill = kField, fg = kText2;
    float fill_a = 1.0f;
    switch (kind) {
        case BadgeKind::Accepted: edge = kCyan; fill = kCyan; fill_a = 0.10f; fg = kCyan; break;
        case BadgeKind::Rejected: edge = kCoral; fill = kCoral; fill_a = 0.10f; fg = kCoral; break;
        case BadgeKind::Rendered: edge = kCyan; fill = kCyan; fg = kCyanInk; break;
        case BadgeKind::Stale: edge = kAmber; fill = kAmber; fg = kAmberInk; break;
        case BadgeKind::Warn: edge = kAmber; fill = kAmber; fill_a = 0.10f; fg = kAmber; break;
        case BadgeKind::Info: edge = kLineStrong; fill = kField; fg = kText; break;
        default: break;
    }
    const ImVec2 b(pos.x + sz.x, pos.y + sz.y);
    dl->AddRectFilled(pos, b, col(fill, fill_a), px(2.0f));
    dl->AddRect(pos, b, col(edge), px(2.0f));
    ImGui::PushFont(g_fonts.ui_bold, kSmallSize);
    dl->AddText(ImVec2(pos.x + px(6.0f), pos.y + px(2.0f)), col(fg), text);
    ImGui::PopFont();
}

void badge(const char* text, BadgeKind kind) {
    const ImVec2 sz = badge_size(text);
    ImVec2 pos = ImGui::GetCursorScreenPos();
    const float line_h = ImGui::GetFrameHeight();
    const float y_off = std::max(0.0f, std::floor((line_h - sz.y) * 0.5f));
    ImGui::Dummy(ImVec2(sz.x, std::max(sz.y, line_h)));
    draw_badge(ImGui::GetWindowDrawList(), ImVec2(pos.x, pos.y + y_off), text, kind);
}

bool begin_card(const char* id, ImVec2 size, bool padded, std::uint32_t bg) {
    ImGui::PushStyleColor(ImGuiCol_ChildBg, vec(bg));
    ImGui::PushStyleColor(ImGuiCol_Border, vec(kLine));
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, px(3.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, padded ? ImVec2(px(12), px(10)) : ImVec2(0, 0));
    const bool open = ImGui::BeginChild(id, size, ImGuiChildFlags_Borders | (padded ? ImGuiChildFlags_AlwaysUseWindowPadding : 0));
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor(2);
    return open;
}

void end_card() { ImGui::EndChild(); }

void section_title(const char* text, IconId icon, const char* right_note) {
    const float line_h = ImGui::GetTextLineHeight();
    if (icon != IconId::Count) {
        const float s = std::floor(line_h * 1.15f);
        const ImVec2 p = ImGui::GetCursorScreenPos();
        ImGui::Dummy(ImVec2(s, line_h));
        icons::draw(ImGui::GetWindowDrawList(), icon, ImVec2(p.x, p.y + std::floor((line_h - s) * 0.5f)), s,
                    col(kCyan));
        ImGui::SameLine(0, px(6));
    }
    ImGui::PushFont(g_fonts.ui_bold, 0.0f);
    ImGui::TextUnformatted(text);
    ImGui::PopFont();
    if (right_note) {
        ImGui::PushFont(g_fonts.ui, kSmallSize);
        const float w = ImGui::CalcTextSize(right_note).x;
        ImGui::SameLine(std::max(ImGui::GetCursorPosX(), ImGui::GetContentRegionMax().x - w));
        ImGui::AlignTextToFramePadding();
        ImGui::PushStyleColor(ImGuiCol_Text, vec(kText2));
        ImGui::SetCursorPosY(ImGui::GetCursorPosY() - ImGui::GetStyle().FramePadding.y + px(1));
        ImGui::TextUnformatted(right_note);
        ImGui::PopStyleColor();
        ImGui::PopFont();
    }
}

void hairline() {
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const float w = ImGui::GetContentRegionAvail().x;
    ImGui::GetWindowDrawList()->AddLine(p, ImVec2(p.x + w, p.y), col(kLine));
    ImGui::Dummy(ImVec2(w, 1.0f));
}

void toolbar_separator() {
    ImGui::SameLine(0, px(8));
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const float h = ImGui::GetFrameHeight();
    ImGui::GetWindowDrawList()->AddLine(ImVec2(p.x, p.y + h * 0.15f), ImVec2(p.x, p.y + h * 0.85f), col(kLine));
    ImGui::Dummy(ImVec2(1, h));
    ImGui::SameLine(0, px(8));
}

void field_label(const char* label, float label_width) {
    ImGui::AlignTextToFramePadding();
    ImGui::PushStyleColor(ImGuiCol_Text, vec(kText2));
    ImGui::TextUnformatted(label);
    ImGui::PopStyleColor();
    ImGui::SameLine(label_width);
}

float wordmark(float height) {
    const float total = draw_wordmark(ImGui::GetWindowDrawList(), ImGui::GetCursorScreenPos(), height);
    ImGui::Dummy(ImVec2(total, height));
    return total;
}

float draw_wordmark(ImDrawList* dl, ImVec2 pos, float height) {
    const float icon = std::floor(height);
    icons::draw(dl, icon < 28.0f ? IconId::AppLogoSmall : IconId::AppLogo, pos, icon, IM_COL32_WHITE);
    const float text_size = height * 0.92f / std::max(0.01f, g_dpi);
    ImGui::PushFont(g_fonts.display, text_size);
    const char* room = "room";
    const char* tone = "tone";
    const ImVec2 rs = ImGui::CalcTextSize(room);
    const ImVec2 ts = ImGui::CalcTextSize(tone);
    const float tx = pos.x + icon + px(7.0f);
    const float ty = pos.y + std::floor((height - rs.y) * 0.5f) - px(1.0f);
    dl->AddText(ImVec2(tx, ty), col(kText), room);
    dl->AddText(ImVec2(tx + rs.x, ty), col(kText), tone);
    // The joint: a short cyan bar under the seam between the two halves.
    const float bar_w = std::max(px(5.0f), rs.x * 0.16f);
    const float bar_y = ty + rs.y - px(2.5f);
    dl->AddRectFilled(ImVec2(tx + rs.x - bar_w * 0.5f, bar_y), ImVec2(tx + rs.x + bar_w * 0.5f, bar_y + px(2.0f)),
                      col(kCyan));
    ImGui::PopFont();
    return icon + px(7.0f) + rs.x + ts.x;
}

}  // namespace theme
