#pragma once

// roomtone "Control Room" visual system: colour tokens, fonts, ImGui/ImPlot
// style and the small set of custom widgets the screens are built from
// (buttons with shortcut hints, segmented controls, badges, marker glyphs).

#include "Icons.hpp"

#include "audio_core/Markers.hpp"

#include <imgui.h>

#include <cstdint>
#include <string>

namespace theme {

// ---------------------------------------------------------------------------
// Colour tokens (sRGB hex). Depth is expressed by surface steps, never shadows.
constexpr std::uint32_t kGround = 0x0A0D0F;
constexpr std::uint32_t kPanel = 0x11161A;
constexpr std::uint32_t kField = 0x182025;
constexpr std::uint32_t kHover = 0x212B31;
constexpr std::uint32_t kLine = 0x2B363C;
constexpr std::uint32_t kLineStrong = 0x3D4A51;
constexpr std::uint32_t kText = 0xE9EEF0;
constexpr std::uint32_t kText2 = 0xA7B3B9;
constexpr std::uint32_t kText3 = 0x87949B;
// Signal roles: coral = issue / raw, cyan = fixed / primary, amber = warning.
constexpr std::uint32_t kCoral = 0xFF7A5C;
constexpr std::uint32_t kCoralInk = 0x2A0D06;
constexpr std::uint32_t kCyan = 0x4FD1E0;
constexpr std::uint32_t kCyanHi = 0x8FE6F0;
constexpr std::uint32_t kCyanInk = 0x06262B;
constexpr std::uint32_t kAmber = 0xF2B84B;
constexpr std::uint32_t kAmberInk = 0x2A1D02;
// Marker types: a lightness ladder so they separate in greyscale too.
constexpr std::uint32_t kPause = 0x7F86FF;
constexpr std::uint32_t kClick = 0xFF7A5C;
constexpr std::uint32_t kBreath = 0xC5A3FF;
constexpr std::uint32_t kFiller = 0xFFC4DA;
// Repeat / stutter: the one hue left that does not collide with the signal
// roles; sits between breath and filler on the lightness ladder.
constexpr std::uint32_t kRepeat = 0xA8E08F;
constexpr std::uint32_t kWave = 0xA7B3B9;

inline ImVec4 vec(std::uint32_t rgb, float a = 1.0f) {
    return ImVec4(static_cast<float>((rgb >> 16) & 0xFF) / 255.0f, static_cast<float>((rgb >> 8) & 0xFF) / 255.0f,
                  static_cast<float>(rgb & 0xFF) / 255.0f, a);
}
// Packed colour with the current style alpha applied (honours BeginDisabled).
inline ImU32 col(std::uint32_t rgb, float a = 1.0f) { return ImGui::GetColorU32(vec(rgb, a)); }

// ---------------------------------------------------------------------------
// Fonts: IBM Plex Sans for UI, Plex Sans Condensed Bold for display, Plex Mono
// for every number and timecode.
struct Fonts {
    ImFont* ui = nullptr;
    ImFont* ui_bold = nullptr;  // SemiBold
    ImFont* display = nullptr;  // Condensed Bold
    ImFont* mono = nullptr;
};
const Fonts& fonts();

// Base sizes in unscaled pixels (DPI scaling is applied by style.FontScaleDpi).
constexpr float kUiSize = 14.0f;
constexpr float kSmallSize = 12.5f;
constexpr float kMonoSize = 13.5f;
constexpr float kMonoSmall = 12.0f;

// Loads the bundled fonts into the ImGui atlas. Call once after CreateContext.
void load_fonts();
// Applies colours and metrics for a DPI scale (1.0 = 96 dpi). Re-callable.
void apply_style(float dpi_scale);
float dpi();  // the scale last passed to apply_style
inline float px(float v) { return v * dpi(); }

struct FontScope {
    FontScope(ImFont* f, float size) { ImGui::PushFont(f, size); }
    ~FontScope() { ImGui::PopFont(); }
    FontScope(const FontScope&) = delete;
    FontScope& operator=(const FontScope&) = delete;
};

// ---------------------------------------------------------------------------
// Marker presentation.
std::uint32_t marker_rgb(audio_core::MarkerType type);
char marker_glyph_char(audio_core::MarkerType type);
const char* marker_name(audio_core::MarkerType type);
// Small filled square with the type letter (P C B F R), like the design list.
void marker_glyph(audio_core::MarkerType type, float size, bool dim = false);
void draw_marker_glyph(ImDrawList* dl, ImVec2 pos, audio_core::MarkerType type, float size, bool dim = false);

// ---------------------------------------------------------------------------
// Text helpers.
void text_mono(const char* fmt, ...) IM_FMTARGS(1);
void text_mono_colored(std::uint32_t rgb, const char* fmt, ...) IM_FMTARGS(2);
void text_colored(std::uint32_t rgb, const char* fmt, ...) IM_FMTARGS(2);
void text_dim(const char* fmt, ...) IM_FMTARGS(1);
void text_bold(const char* fmt, ...) IM_FMTARGS(1);
// "HH:MM:SS.mmm"
std::string timecode(double sec, bool with_hours = true);
// Compact duration: "4 ms", "0.40 s", "1:02.5"
std::string duration_label(double sec);
// Tooltip on the last item; `keys` (optional) is shown as a dimmed shortcut.
void tooltip(const char* text, const char* keys = nullptr);

// ---------------------------------------------------------------------------
// Widgets.
enum class ButtonKind { Default, Primary, Accept, Reject, Ghost, Toggle };

struct ButtonOpts {
    ButtonKind kind = ButtonKind::Default;
    const char* key = nullptr;  // shortcut hint drawn after the label (mono, dim)
    IconId icon = IconId::Count;
    float width = 0.0f;         // 0 = fit content, < 0 = fill available
    bool selected = false;      // Toggle kind: pressed state
    float height = 0.0f;        // 0 = frame height
};
bool button(const char* label, const ButtonOpts& opts = {});
// Square icon-only button (transport, toolbar).
enum class Glyph { Play, Stop, Pause, Back, Forward, Close, Chevron, Plus };
bool glyph_button(const char* id, Glyph glyph, const char* tooltip_text = nullptr, const char* keys = nullptr,
                  bool primary = false);
void draw_glyph(ImDrawList* dl, Glyph glyph, ImVec2 center, float size, ImU32 color);

// Joined row of toggle buttons; returns true when *current changed.
// `keys` may be null or have `count` entries drawn as a mono prefix.
bool segmented(const char* id, const char* const* labels, int count, int* current, const char* const* keys = nullptr,
               float item_width = 0.0f);

enum class BadgeKind { Neutral, Accepted, Rejected, Rendered, Stale, Warn, Info };
void badge(const char* text, BadgeKind kind);
ImVec2 badge_size(const char* text);
void draw_badge(ImDrawList* dl, ImVec2 pos, const char* text, BadgeKind kind);

// Bordered panel (BeginChild) with the panel surface and a 1 px line border.
bool begin_card(const char* id, ImVec2 size, bool padded = true, std::uint32_t bg = kPanel);
void end_card();

// Section title: semibold label with an optional icon and right-aligned note.
void section_title(const char* text, IconId icon = IconId::Count, const char* right_note = nullptr);

// Horizontal hairline in the line colour across the available width.
void hairline();

// Vertical separator inside a toolbar row.
void toolbar_separator();

// Label column + control layout used in settings panels.
void field_label(const char* label, float label_width);

// The roomtone wordmark (icon + "roomtone" in Plex Sans Condensed Bold with
// the cyan joint). Returns its width.
float wordmark(float height);
// Draws the wordmark without adding a layout item; returns its width.
float draw_wordmark(ImDrawList* dl, ImVec2 pos, float height);

}  // namespace theme
