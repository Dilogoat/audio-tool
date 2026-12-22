// Review workspace: marker list + review actions on the left, the stacked,
// time-synced plots (episode overview, ruler, waveform, RMS, composite score,
// spectrogram) on the right.

#include "AppCommon.hpp"

#include "audio_core/Formats.hpp"

#include <imgui.h>
#include <imgui_internal.h>
#include <implot.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>

using theme::px;
using audio_core::MarkerType;
using audio_core::ReviewDecision;

namespace {

int type_index(MarkerType t) {
    switch (t) {
        case MarkerType::Pause: return 0;
        case MarkerType::Click: return 1;
        case MarkerType::Breath: return 2;
        case MarkerType::Filler: return 3;
        case MarkerType::Repeat: return 4;
        default: return 5;
    }
}

constexpr MarkerType kFilterTypes[] = {MarkerType::Pause, MarkerType::Click, MarkerType::Breath, MarkerType::Filler,
                                       MarkerType::Repeat};

void draw_check(ImDrawList* dl, ImVec2 c, float s, ImU32 col) {
    const ImVec2 pts[3] = {ImVec2(c.x - s * 0.45f, c.y), ImVec2(c.x - s * 0.1f, c.y + s * 0.35f),
                           ImVec2(c.x + s * 0.5f, c.y - s * 0.4f)};
    dl->AddPolyline(pts, 3, col, ImDrawFlags_None, std::max(1.2f, s * 0.16f));
}

// Nice tick step (1-2-5 series) for roughly `target` ticks across `span`.
double nice_step(double span, double target) {
    const double raw = span / std::max(1.0, target);
    const double mag = std::pow(10.0, std::floor(std::log10(raw)));
    const double norm = raw / mag;
    double step = norm < 1.5 ? 1.0 : norm < 3.5 ? 2.0 : norm < 7.5 ? 5.0 : 10.0;
    step *= mag;
    // Prefer whole-minute steps over e.g. 50 s.
    if (step > 30.0 && step < 60.0) step = 60.0;
    return step;
}

std::string ruler_label(double t, double step) {
    char buf[32];
    const int total = static_cast<int>(std::floor(t + 1e-6));
    const int h = total / 3600, m = (total / 60) % 60, s = total % 60;
    if (step < 1.0) {
        std::snprintf(buf, sizeof(buf), "%02d:%06.3f", h * 60 + m, std::fmod(t, 60.0));
    } else if (h > 0) {
        std::snprintf(buf, sizeof(buf), "%d:%02d:%02d", h, m, s);
    } else {
        std::snprintf(buf, sizeof(buf), "%02d:%02d", m, s);
    }
    return buf;
}

// Marker region in a plot lane, shaped by type so it reads without colour:
// pause = solid band, click = tick, breath = hatched band, filler = band,
// repeat = dashed outline.
void draw_marker_region(ImDrawList* dl, const audio_core::Marker& m, float x0, float x1, float y0, float y1,
                        float alpha, bool selected) {
    const std::uint32_t rgb = theme::marker_rgb(m.type);
    const float a = alpha;
    const float edge_w = selected ? px(1.5f) : 1.0f;
    if (m.type == MarkerType::Click || x1 - x0 < 3.0f) {
        const float cx = std::floor((x0 + x1) * 0.5f) + 0.5f;
        if (x1 - x0 >= 3.0f) {
            dl->AddRectFilled(ImVec2(x0, y0), ImVec2(x1, y1), theme::col(rgb, 0.22f * a));
        }
        dl->AddLine(ImVec2(cx, y0), ImVec2(cx, y1), theme::col(rgb, 0.95f * a), selected ? px(2.0f) : px(1.5f));
        return;
    }
    switch (m.type) {
        case MarkerType::Pause:
            dl->AddRectFilled(ImVec2(x0, y0), ImVec2(x1, y1), theme::col(rgb, 0.16f * a));
            break;
        case MarkerType::Breath: {
            dl->AddRectFilled(ImVec2(x0, y0), ImVec2(x1, y1), theme::col(rgb, 0.07f * a));
            dl->PushClipRect(ImVec2(x0, y0), ImVec2(x1, y1), true);
            const float step = px(6.0f);
            for (float x = x0 - (y1 - y0); x < x1; x += step) {
                dl->AddLine(ImVec2(x, y1), ImVec2(x + (y1 - y0), y0), theme::col(rgb, 0.45f * a), 1.0f);
            }
            dl->PopClipRect();
            break;
        }
        case MarkerType::Filler:
            dl->AddRectFilled(ImVec2(x0, y0), ImVec2(x1, y1), theme::col(rgb, 0.18f * a));
            break;
        case MarkerType::Repeat: {
            dl->AddRectFilled(ImVec2(x0, y0), ImVec2(x1, y1), theme::col(rgb, 0.12f * a));
            const float dash = px(4.0f);
            for (float y = y0; y < y1; y += dash * 2) {
                dl->AddLine(ImVec2(x0 + 0.5f, y), ImVec2(x0 + 0.5f, std::min(y1, y + dash)), theme::col(rgb, 0.8f * a));
                dl->AddLine(ImVec2(x1 - 0.5f, y), ImVec2(x1 - 0.5f, std::min(y1, y + dash)), theme::col(rgb, 0.8f * a));
            }
            return;
        }
        default:
            dl->AddRectFilled(ImVec2(x0, y0), ImVec2(x1, y1), theme::col(rgb, 0.12f * a));
            break;
    }
    dl->AddLine(ImVec2(x0 + 0.5f, y0), ImVec2(x0 + 0.5f, y1), theme::col(rgb, 0.7f * a), edge_w);
    dl->AddLine(ImVec2(x1 - 0.5f, y0), ImVec2(x1 - 0.5f, y1), theme::col(rgb, 0.7f * a), edge_w);
}

}  // namespace

std::vector<int> App::visible_marker_indices(const UiSnapshot& snap) const {
    std::vector<int> out;
    const auto& all = snap.markers.all();
    out.reserve(all.size());
    for (int i = 0; i < static_cast<int>(all.size()); ++i) {
        if (type_filter_[type_index(all[static_cast<std::size_t>(i)].type)]) {
            out.push_back(i);
        }
    }
    std::stable_sort(out.begin(), out.end(), [&](int a, int b) {
        return all[static_cast<std::size_t>(a)].start_sec < all[static_cast<std::size_t>(b)].start_sec;
    });
    return out;
}

void App::select_marker(int index, double duration, bool seek) {
    std::lock_guard<std::mutex> lock(data_mutex_);
    if (index < 0 || index >= static_cast<int>(markers_.all().size())) {
        return;
    }
    selected_marker_ = index;
    const auto& m = markers_.all()[static_cast<std::size_t>(index)];
    // Keep the zoom; scroll so the marker sits in view (Z zooms to it).
    const double span = view_end_sec_ - view_start_sec_;
    if (m.start_sec < view_start_sec_ || m.end_sec > view_end_sec_) {
        const double center = (m.start_sec + m.end_sec) * 0.5;
        view_start_sec_ = std::clamp(center - span * 0.5, 0.0, (std::max)(0.0, duration - span));
        view_end_sec_ = view_start_sec_ + span;
    }
    if (seek && !playing_) {
        playhead_sec_ = m.start_sec;
    }
    follow_playhead_ = false;
}

void App::render_review(const UiSnapshot& snap) {
    const float panel_w = std::floor(px(310));
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    const ImVec2 avail = ImGui::GetContentRegionAvail();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(origin, ImVec2(origin.x + panel_w, origin.y + avail.y), theme::col(theme::kPanel));
    dl->AddLine(ImVec2(origin.x + panel_w, origin.y), ImVec2(origin.x + panel_w, origin.y + avail.y),
                theme::col(theme::kLine));

    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(px(10), px(10)));
    ImGui::BeginChild("##review_left", ImVec2(panel_w, avail.y), ImGuiChildFlags_AlwaysUseWindowPadding,
                      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    ImGui::PopStyleVar();
    render_marker_panel(snap);
    ImGui::EndChild();

    ImGui::SameLine(0, 0);
    ImGui::SetCursorScreenPos(ImVec2(origin.x + panel_w + 1, origin.y));
    ImGui::BeginChild("##review_plots", ImVec2(avail.x - panel_w - 1, avail.y), ImGuiChildFlags_None,
                      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    render_timeline(snap);
    ImGui::EndChild();
}

void App::render_marker_panel(const UiSnapshot& snap) {
    const auto& all = snap.markers.all();
    int in_view = 0, reviewed = 0;
    int counts[6] = {0, 0, 0, 0, 0, 0};
    for (std::size_t i = 0; i < all.size(); ++i) {
        if (all[i].end_sec >= view_start_sec_ && all[i].start_sec <= view_end_sec_) ++in_view;
        if (i < snap.review.size() && snap.review[i] != ReviewDecision::Pending) ++reviewed;
        ++counts[type_index(all[i].type)];
    }
    char note[64];
    std::snprintf(note, sizeof(note), "%d in view \xC2\xB7 %d reviewed", in_view, reviewed);
    theme::section_title("Markers", IconId::Count, all.empty() ? nullptr : note);

    // Type filter chips: checkbox + glyph + name + count, shown for the types
    // the file has (pause/click/breath always, filler/repeat once present).
    ImGui::Dummy(ImVec2(0, px(2)));
    ImDrawList* dl = ImGui::GetWindowDrawList();
    float row_x = ImGui::GetCursorPosX();
    for (int k = 0; k < 5; ++k) {
        const MarkerType t = kFilterTypes[k];
        if (k >= 3 && counts[k] == 0) continue;
        char label[48];
        std::snprintf(label, sizeof(label), "%s %d", theme::marker_name(t), counts[k]);
        const float glyph = std::floor(ImGui::GetFontSize());
        const float box = std::floor(ImGui::GetFontSize() * 0.95f);
        const float w = box + glyph + ImGui::CalcTextSize(label).x + px(6) * 3 + px(8);
        const float h = ImGui::GetFrameHeight() - px(2);
        if (row_x + w > ImGui::GetContentRegionMax().x) {
            ImGui::NewLine();
            row_x = ImGui::GetCursorPosX();
        } else if (row_x > ImGui::GetCursorPosX() + 1.0f || k > 0) {
            ImGui::SameLine(0, px(4));
        }
        const ImVec2 p = ImGui::GetCursorScreenPos();
        ImGui::PushID(k);
        if (ImGui::InvisibleButton("##chip", ImVec2(w, h))) {
            type_filter_[k] = !type_filter_[k];
        }
        const bool hovered = ImGui::IsItemHovered();
        ImGui::PopID();
        theme::tooltip(type_filter_[k] ? "Hide this marker type from the list" : "Show this marker type");
        const bool on = type_filter_[k];
        dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h), theme::col(hovered ? theme::kHover : theme::kField), px(3));
        dl->AddRect(p, ImVec2(p.x + w, p.y + h), theme::col(theme::kLineStrong), px(3));
        float x = p.x + px(6);
        const float by = p.y + std::floor((h - box) * 0.5f);
        if (on) {
            dl->AddRectFilled(ImVec2(x, by), ImVec2(x + box, by + box), theme::col(theme::kCyan), px(2));
            draw_check(dl, ImVec2(x + box * 0.5f, by + box * 0.5f), box * 0.7f, theme::col(theme::kCyanInk));
        } else {
            dl->AddRect(ImVec2(x, by), ImVec2(x + box, by + box), theme::col(theme::kText3), px(2));
        }
        x += box + px(6);
        const char letter[2] = {theme::marker_glyph_char(t), 0};
        ImGui::PushFont(theme::fonts().ui_bold, 0.0f);
        const float ty = p.y + std::floor((h - ImGui::GetFontSize()) * 0.5f);
        dl->AddText(ImVec2(x, ty), theme::col(theme::marker_rgb(t), on ? 1.0f : 0.5f), letter);
        x += ImGui::CalcTextSize(letter).x + px(5);
        ImGui::PopFont();
        dl->AddText(ImVec2(x, ty), theme::col(on ? theme::kText : theme::kText3), label);
        row_x = ImGui::GetCursorPosX() + w;
    }

    ImGui::Dummy(ImVec2(0, px(4)));

    // Heights: list takes what the card and settings leave.
    const float settings_h = ImGui::GetFrameHeight() + px(12);
    const float card_h = px(150);
    const float avail_h = ImGui::GetContentRegionAvail().y;
    static bool settings_open = false;
    const float settings_open_h = settings_open ? std::min(px(360), avail_h * 0.45f) : 0.0f;
    const float list_h = std::max(px(120), avail_h - card_h - settings_h - settings_open_h - px(16));

    // Marker table.
    theme::begin_card("##marker_list", ImVec2(0, list_h), false, theme::kGround);
    {
        ImDrawList* ldl = ImGui::GetWindowDrawList();
        const float row_h = std::floor(px(24));
        const float content_w = ImGui::GetContentRegionAvail().x;
        const float col_glyph = px(8), col_type = px(32), col_start = px(112), col_len = px(214);
        const float col_status = content_w - px(18);
        // Header.
        {
            const ImVec2 p = ImGui::GetCursorScreenPos();
            ImGui::Dummy(ImVec2(content_w, row_h - px(2)));
            ldl->AddLine(ImVec2(p.x, p.y + row_h - px(2)), ImVec2(p.x + content_w, p.y + row_h - px(2)),
                         theme::col(theme::kLine));
            ImGui::PushFont(theme::fonts().ui, theme::kSmallSize);
            const float ty = p.y + std::floor((row_h - px(2) - ImGui::GetFontSize()) * 0.5f);
            ldl->AddText(ImVec2(p.x + col_type, ty), theme::col(theme::kText2), "Type");
            ldl->AddText(ImVec2(p.x + col_start, ty), theme::col(theme::kText2), "Start");
            ldl->AddText(ImVec2(p.x + col_len, ty), theme::col(theme::kText2), "Length");
            ImGui::PopFont();
        }
        ImGui::BeginChild("##rows", ImVec2(0, 0), ImGuiChildFlags_None);
        ImDrawList* rdl = ImGui::GetWindowDrawList();
        const auto visible = visible_marker_indices(snap);
        if (all.empty()) {
            ImGui::Dummy(ImVec2(0, px(8)));
            ImGui::Indent(px(10));
            theme::text_dim(has_audio_ ? "Run Analyze to detect events." : "Open an audio file to begin.");
            ImGui::Unindent(px(10));
        }
        ImGuiListClipper clipper;
        clipper.Begin(static_cast<int>(visible.size()), row_h);
        if (scroll_to_selected_) {
            const auto it = std::find(visible.begin(), visible.end(), selected_marker_);
            if (it != visible.end()) {
                clipper.IncludeItemByIndex(static_cast<int>(it - visible.begin()));
            }
        }
        while (clipper.Step()) {
            for (int r = clipper.DisplayStart; r < clipper.DisplayEnd; ++r) {
                const int i = visible[static_cast<std::size_t>(r)];
                const auto& m = all[static_cast<std::size_t>(i)];
                const ReviewDecision d =
                    i < static_cast<int>(snap.review.size()) ? snap.review[static_cast<std::size_t>(i)]
                                                             : ReviewDecision::Pending;
                const ImVec2 p = ImGui::GetCursorScreenPos();
                const float w = ImGui::GetContentRegionAvail().x;
                ImGui::PushID(i);
                if (ImGui::InvisibleButton("##row", ImVec2(w, row_h))) {
                    select_marker(i, snap.duration);
                }
                const bool hovered = ImGui::IsItemHovered();
                if (hovered && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
                    preview_marker_request_ = i;
                }
                if (ImGui::BeginPopupContextItem("##ctx")) {
                    if (ImGui::MenuItem("Accept", "A")) request_decision(i, ReviewDecision::Accepted);
                    if (ImGui::MenuItem("Reject", "R")) request_decision(i, ReviewDecision::Rejected);
                    if (ImGui::MenuItem("Reset", "U")) request_decision(i, ReviewDecision::Pending);
                    if (ImGui::MenuItem("Preview", "P")) preview_marker_request_ = i;
                    ImGui::Separator();
                    if (ImGui::MenuItem("Delete", "Del")) marker_remove_request_ = i;
                    ImGui::EndPopup();
                }
                if (selected_marker_ == i && scroll_to_selected_) {
                    ImGui::SetScrollHereY(0.5f);
                    scroll_to_selected_ = false;
                }
                ImGui::PopID();
                const bool sel = selected_marker_ == i;
                if (sel) {
                    rdl->AddRectFilled(p, ImVec2(p.x + w, p.y + row_h), theme::col(theme::kHover));
                    rdl->AddRect(p, ImVec2(p.x + w, p.y + row_h), theme::col(theme::kCyan));
                } else if (hovered) {
                    rdl->AddRectFilled(p, ImVec2(p.x + w, p.y + row_h), theme::col(theme::kHover, 0.6f));
                }
                const bool rejected = d == ReviewDecision::Rejected;
                const float gs = std::floor(px(14));
                theme::draw_marker_glyph(rdl, ImVec2(p.x + col_glyph, p.y + std::floor((row_h - gs) * 0.5f)), m.type,
                                         gs, rejected);
                const float ty = p.y + std::floor((row_h - ImGui::GetFontSize()) * 0.5f);
                std::string name = theme::marker_name(m.type);
                if (!m.label.empty()) name = "\xE2\x80\x9C" + m.label + "\xE2\x80\x9D";
                const std::uint32_t name_col = rejected ? theme::kText3 : theme::kText;
                rdl->PushClipRect(ImVec2(p.x, p.y), ImVec2(p.x + col_start - px(6), p.y + row_h), true);
                rdl->AddText(ImVec2(p.x + col_type, ty), theme::col(name_col), name.c_str());
                rdl->PopClipRect();
                if (rejected) {
                    const float nw = std::min(ImGui::CalcTextSize(name.c_str()).x, col_start - col_type - px(6));
                    const float sy = std::floor(ty + ImGui::GetFontSize() * 0.55f);
                    rdl->AddLine(ImVec2(p.x + col_type, sy), ImVec2(p.x + col_type + nw, sy), theme::col(theme::kText3));
                }
                ImGui::PushFont(theme::fonts().mono, theme::kMonoSize);
                const float my = p.y + std::floor((row_h - ImGui::GetFontSize()) * 0.5f);
                rdl->AddText(ImVec2(p.x + col_start, my), theme::col(rejected ? theme::kText3 : theme::kText),
                             theme::timecode(m.start_sec).c_str());
                rdl->AddText(ImVec2(p.x + col_len, my), theme::col(rejected ? theme::kText3 : theme::kText2),
                             theme::duration_label(m.end_sec - m.start_sec).c_str());
                ImGui::PopFont();
                const ImVec2 sc(p.x + col_status + px(5), p.y + row_h * 0.5f);
                if (d == ReviewDecision::Accepted) {
                    draw_check(rdl, sc, px(11), theme::col(theme::kCyan));
                } else if (rejected) {
                    theme::draw_glyph(rdl, theme::Glyph::Close, sc, px(10), theme::col(theme::kCoral));
                } else {
                    rdl->AddCircleFilled(sc, px(1.5f), theme::col(theme::kText3));
                }
            }
        }
        if (scroll_to_selected_ && std::find(visible.begin(), visible.end(), selected_marker_) == visible.end()) {
            scroll_to_selected_ = false;
        }
        ImGui::EndChild();
    }
    theme::end_card();

    ImGui::Dummy(ImVec2(0, px(4)));
    render_marker_card(snap);
    ImGui::Dummy(ImVec2(0, px(4)));

    // Detector settings (collapsible; keeps the list usable when closed).
    theme::begin_card("##detector_hdr", ImVec2(0, settings_h + settings_open_h), true, theme::kPanel);
    {
        const ImVec2 p = ImGui::GetCursorScreenPos();
        if (ImGui::InvisibleButton("##toggle_settings", ImVec2(ImGui::GetContentRegionAvail().x, ImGui::GetFontSize() + px(2)))) {
            settings_open = !settings_open;
        }
        ImDrawList* cdl = ImGui::GetWindowDrawList();
        ImGui::PushFont(theme::fonts().ui_bold, 0.0f);
        cdl->AddText(p, theme::col(theme::kText), "Detector settings");
        ImGui::PopFont();
        const float cw = ImGui::GetContentRegionAvail().x;
        theme::draw_glyph(cdl, theme::Glyph::Chevron, ImVec2(p.x + cw - px(6), p.y + ImGui::GetFontSize() * 0.5f),
                          px(12), theme::col(theme::kText2));
        if (settings_open) {
            ImGui::Dummy(ImVec2(0, px(4)));
            ImGui::BeginChild("##detector_body", ImVec2(0, 0), ImGuiChildFlags_None);
            render_detector_settings();
            ImGui::EndChild();
        }
    }
    theme::end_card();
}

void App::render_marker_card(const UiSnapshot& snap) {
    theme::begin_card("##marker_card", ImVec2(0, px(150)), true, theme::kPanel);
    const bool can = has_audio_ && selected_marker_ >= 0 &&
                     selected_marker_ < static_cast<int>(snap.markers.all().size()) &&
                     selected_marker_ < static_cast<int>(snap.review.size());
    if (!can) {
        theme::text_bold("No marker selected");
        theme::text_dim("Click a row, or use \xE2\x86\x91 / \xE2\x86\x93.");
        theme::text_dim("Double-click previews with 1 s pre-roll.");
        theme::end_card();
        return;
    }
    const auto& m = snap.markers.all()[static_cast<std::size_t>(selected_marker_)];
    const ReviewDecision d = snap.review[static_cast<std::size_t>(selected_marker_)];
    char title[96];
    std::snprintf(title, sizeof(title), "%s \xC2\xB7 %s", theme::marker_name(m.type),
                  theme::duration_label(m.end_sec - m.start_sec).c_str());
    theme::text_bold("%s", title);
    {
        char score[32];
        std::snprintf(score, sizeof(score), "score %.2f", m.score);
        ImGui::PushFont(theme::fonts().mono, theme::kMonoSize);
        const float w = ImGui::CalcTextSize(score).x;
        ImGui::SameLine(ImGui::GetContentRegionMax().x - w);
        ImGui::PushStyleColor(ImGuiCol_Text, theme::vec(theme::kText2));
        ImGui::TextUnformatted(score);
        ImGui::PopStyleColor();
        ImGui::PopFont();
    }
    ImGui::PushFont(theme::fonts().mono, theme::kMonoSmall);
    ImGui::PushStyleColor(ImGuiCol_Text, theme::vec(theme::kText2));
    ImGui::Text("%s \xE2\x86\x92 %s", theme::timecode(m.start_sec).c_str(), theme::timecode(m.end_sec).c_str());
    ImGui::PopStyleColor();
    ImGui::PopFont();
    {
        const char* state = d == ReviewDecision::Accepted   ? "Accepted"
                            : d == ReviewDecision::Rejected ? "Rejected"
                                                            : "Pending";
        const auto kind = d == ReviewDecision::Accepted   ? theme::BadgeKind::Accepted
                          : d == ReviewDecision::Rejected ? theme::BadgeKind::Rejected
                                                          : theme::BadgeKind::Neutral;
        theme::badge(state, kind);
        if (!m.label.empty()) {
            ImGui::SameLine();
            ImGui::AlignTextToFramePadding();
            theme::text_dim("\xE2\x80\x9C%s\xE2\x80\x9D", m.label.c_str());
        }
    }
    const float bw = std::floor((ImGui::GetContentRegionAvail().x - ImGui::GetStyle().ItemSpacing.x * 2) / 3.0f);
    if (theme::button("Accept", {theme::ButtonKind::Accept, "A", IconId::Count, bw})) {
        request_decision(selected_marker_, ReviewDecision::Accepted);
    }
    theme::tooltip("Keep this detection: it is cleaned / cut / repaired.", "A  \xC2\xB7  Shift+A: all visible of this type");
    ImGui::SameLine();
    if (theme::button("Reject", {theme::ButtonKind::Reject, "R", IconId::Count, bw})) {
        request_decision(selected_marker_, ReviewDecision::Rejected);
    }
    theme::tooltip("False positive: never touched by exports or the polished render.", "R  \xC2\xB7  Shift+R: all visible of this type");
    ImGui::SameLine();
    if (theme::button("Reset", {theme::ButtonKind::Default, "U", IconId::Count, bw})) {
        request_decision(selected_marker_, ReviewDecision::Pending);
    }
    theme::tooltip("Back to pending.", "U");
    if (theme::button("Preview with 1 s pre-roll", {theme::ButtonKind::Default, "P", IconId::Count, -1.0f})) {
        preview_marker_request_ = selected_marker_;
    }
    theme::tooltip("Plays the marker with 1 s before and after, from the selected source.", "P");
    theme::end_card();
}

void App::render_detector_settings() {
    const float label_w = px(112);
    ImGui::PushItemWidth(-1);
    ImGui::Checkbox("Pauses", &detect_pauses_);
    ImGui::SameLine();
    ImGui::Checkbox("Clicks", &detect_clicks_);
    ImGui::SameLine();
    ImGui::Checkbox("Breaths", &detect_breaths_);
    theme::tooltip("Detectors run by Analyze. Re-run Analyze after changing settings.");
    theme::field_label("Pause RMS", label_w);
    app::slider_double("##prms", &pause_cfg_.rms_threshold, 0.001, 0.1, "%.4f");
    theme::tooltip("Also draggable on the RMS lane (dashed line).");
    theme::field_label("Pause min (s)", label_w);
    app::slider_double("##pdur", &pause_cfg_.min_duration_sec, 0.1, 3.0, "%.2f");
    theme::field_label("Click spike", label_w);
    app::slider_double("##cspk", &transient_cfg_.spike_ratio, 2.0, 12.0, "%.1f");
    theme::field_label("Breath HF", label_w);
    app::slider_double("##bhf", &breath_cfg_.hf_ratio_threshold, 0.3, 0.9, "%.2f");
    theme::field_label("Clean atten.", label_w);
    app::slider_double("##clean", &clean_cfg_.attenuation, 0.0, 1.0, "%.2f");
    theme::tooltip("Gain dip used by the Cleaned source and Export cleaned WAV.");

    ImGui::Dummy(ImVec2(0, px(4)));
    theme::text_dim("CUT (Edited source / Export edited WAV)");
    bool dirty = false;
    dirty |= ImGui::Checkbox("Pauses##cut", &edit_cfg_.cut_pauses);
    ImGui::SameLine();
    dirty |= ImGui::Checkbox("Clicks##cut", &edit_cfg_.cut_clicks);
    ImGui::SameLine();
    dirty |= ImGui::Checkbox("Breaths##cut", &edit_cfg_.cut_breaths);
    dirty |= ImGui::Checkbox("Fillers##cut", &edit_cfg_.cut_fillers);
    ImGui::SameLine();
    dirty |= ImGui::Checkbox("Repeats##cut", &edit_cfg_.cut_repeats);
    theme::field_label("Crossfade (ms)", label_w);
    dirty |= app::slider_double("##xfade", &edit_cfg_.crossfade_ms, 0.0, 30.0, "%.1f");
    theme::field_label("Pause keep (s)", label_w);
    dirty |= app::slider_double("##pause_keep_r", &edit_cfg_.pause_keep_sec, 0.0, 1.5, "%.2f");
    theme::tooltip("When cutting pauses, shorten them to this length instead of removing them.");
    if (dirty) {
        std::lock_guard<std::mutex> lock(data_mutex_);
        edited_cache_dirty_ = true;
    }
    ImGui::PopItemWidth();
}

void App::render_timeline(const UiSnapshot& snap) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    const ImVec2 avail = ImGui::GetContentRegionAvail();

    if (!has_audio_) {
        // Empty state: the split-take mark and how to start.
        const float icon = std::floor(px(72));
        const ImVec2 c(origin.x + avail.x * 0.5f, origin.y + avail.y * 0.45f);
        icons::draw(dl, IconId::AppLogo, ImVec2(c.x - icon * 0.5f, c.y - icon - px(16)), icon, IM_COL32_WHITE);
        ImGui::PushFont(theme::fonts().display, 22.0f);
        const char* t1 = "Open a recording to begin";
        ImVec2 ts = ImGui::CalcTextSize(t1);
        dl->AddText(ImVec2(c.x - ts.x * 0.5f, c.y), theme::col(theme::kText), t1);
        ImGui::PopFont();
        const std::string formats = audio_core::SupportedFormats::display_list() + " supported \xC2\xB7 Ctrl+O";
        ts = ImGui::CalcTextSize(formats.c_str());
        dl->AddText(ImVec2(c.x - ts.x * 0.5f, c.y + px(34)), theme::col(theme::kText2), formats.c_str());
        ImGui::SetCursorScreenPos(ImVec2(c.x - px(60), c.y + px(64)));
        if (theme::button("Open audio...", {theme::ButtonKind::Primary, nullptr, IconId::Count, px(120)})) {
            open_audio();
        }
        return;
    }

    if (follow_playhead_) {
        const double span = view_end_sec_ - view_start_sec_;
        const double play = playhead_sec_.load();
        view_start_sec_ = (std::max)(0.0, play - span * 0.5);
        view_end_sec_ = view_start_sec_ + span;
    }
    view_end_sec_ = std::min(view_end_sec_, std::max(snap.duration, 0.5));
    view_start_sec_ = std::clamp(view_start_sec_, 0.0, std::max(0.0, view_end_sec_ - 0.01));

    const float gutter = std::floor(px(64));
    const float x0 = origin.x + gutter;
    const float x1 = origin.x + avail.x;
    const float plot_w = x1 - x0;
    const double t0 = view_start_sec_, t1 = view_end_sec_;
    const auto to_x = [&](double t) { return static_cast<float>(x0 + (t - t0) / (t1 - t0) * plot_w); };
    const auto lane_label = [&](float y, const char* title) {
        ImGui::PushFont(theme::fonts().ui_bold, theme::kSmallSize);
        dl->AddText(ImVec2(origin.x + px(8), y + px(5)), theme::col(theme::kText), title);
        ImGui::PopFont();
    };
    const auto tick_label = [&](float y, const char* text) {
        ImGui::PushFont(theme::fonts().mono, theme::kMonoSmall - 1.0f);
        dl->AddText(ImVec2(origin.x + px(8), y - ImGui::GetFontSize() * 0.5f), theme::col(theme::kText3), text);
        ImGui::PopFont();
    };
    const auto& all = snap.markers.all();
    const double play = playhead_sec_.load();

    // --- Episode overview -------------------------------------------------
    float y = origin.y;
    const float overview_h = std::floor(px(30));
    {
        dl->AddRectFilled(ImVec2(origin.x, y), ImVec2(x1, y + overview_h), theme::col(theme::kPanel));
        ImGui::PushFont(theme::fonts().ui, theme::kSmallSize);
        dl->AddText(ImVec2(origin.x + px(8), y + std::floor((overview_h - ImGui::GetFontSize()) * 0.5f)),
                    theme::col(theme::kText2), "Episode");
        ImGui::PopFont();
        const float sx0 = x0, sx1 = x1 - px(10);
        const float sy0 = y + px(8), sy1 = y + overview_h - px(8);
        dl->AddRectFilled(ImVec2(sx0, sy0), ImVec2(sx1, sy1), theme::col(theme::kField), px(2));
        const double dur = std::max(snap.duration, 1e-6);
        const auto ox = [&](double t) { return static_cast<float>(sx0 + t / dur * (sx1 - sx0)); };
        if (snap.peaks) {
            snap.peaks->draw(dl, 0.0, dur, sx0, sx1, sy0 + px(1), sy1 - px(1), theme::col(theme::kWave, 0.35f));
        }
        for (const auto& m : all) {
            const float mx = std::floor(ox((m.start_sec + m.end_sec) * 0.5)) + 0.5f;
            if (m.type == MarkerType::Click || m.type == MarkerType::Filler || m.type == MarkerType::Repeat) {
                dl->AddLine(ImVec2(mx, sy0), ImVec2(mx, sy1), theme::col(theme::marker_rgb(m.type), 0.9f), px(1.5f));
            }
        }
        const float vx0 = ox(t0), vx1 = std::max(ox(t1), ox(t0) + px(4));
        dl->AddRectFilled(ImVec2(vx0, sy0 - px(3)), ImVec2(vx1, sy1 + px(3)), theme::col(theme::kText, 0.08f), px(2));
        dl->AddRect(ImVec2(vx0, sy0 - px(3)), ImVec2(vx1, sy1 + px(3)), theme::col(theme::kText2), px(2));
        const float pxp = ox(play);
        dl->AddLine(ImVec2(pxp, sy0 - px(3)), ImVec2(pxp, sy1 + px(3)), theme::col(theme::kText), 1.0f);
        ImGui::SetCursorScreenPos(ImVec2(sx0, y));
        ImGui::InvisibleButton("##overview", ImVec2(sx1 - sx0, overview_h));
        if (ImGui::IsItemActive()) {
            const double t = (ImGui::GetIO().MousePos.x - sx0) / (sx1 - sx0) * dur;
            const double span = t1 - t0;
            view_start_sec_ = std::clamp(t - span * 0.5, 0.0, std::max(0.0, dur - span));
            view_end_sec_ = view_start_sec_ + span;
            follow_playhead_ = false;
        }
        theme::tooltip("Whole episode: drag to move the view. Ticks = clicks / fillers.");
        y += overview_h;
        dl->AddLine(ImVec2(origin.x, y), ImVec2(x1, y), theme::col(theme::kLine));
    }

    // --- Ruler -----------------------------------------------------------
    const float ruler_h = std::floor(px(24));
    {
        const double step = nice_step(t1 - t0, plot_w / px(110));
        ImGui::PushFont(theme::fonts().mono, theme::kMonoSmall);
        for (double t = std::ceil(t0 / step) * step; t <= t1 + 1e-9; t += step) {
            const float tx = std::floor(to_x(t)) + 0.5f;
            dl->AddLine(ImVec2(tx, y + ruler_h - px(5)), ImVec2(tx, y + ruler_h), theme::col(theme::kLineStrong));
            const std::string label = ruler_label(t, step);
            const float lw = ImGui::CalcTextSize(label.c_str()).x;
            float lx = tx - lw * 0.5f;
            lx = std::clamp(lx, x0 + px(2), x1 - lw - px(4));
            dl->AddText(ImVec2(lx, y + px(4)), theme::col(theme::kText2), label.c_str());
        }
        ImGui::PopFont();
        ImGui::SetCursorScreenPos(ImVec2(x0, y));
        ImGui::InvisibleButton("##ruler", ImVec2(plot_w, ruler_h));
        if (ImGui::IsItemActive()) {
            const double t = t0 + (ImGui::GetIO().MousePos.x - x0) / plot_w * (t1 - t0);
            if (!playing_) playhead_sec_ = std::clamp(t, 0.0, snap.duration);
        }
        if (ImGui::IsItemDeactivated() && playing_) {
            seek_to(t0 + (ImGui::GetIO().MousePos.x - x0) / plot_w * (t1 - t0), false);
        }
        theme::tooltip("Click or drag to move the playhead.");
        const float ppx = to_x(play);
        if (ppx >= x0 && ppx <= x1) {
            dl->AddTriangleFilled(ImVec2(ppx - px(5), y + ruler_h - px(8)), ImVec2(ppx + px(5), y + ruler_h - px(8)),
                                  ImVec2(ppx, y + ruler_h), theme::col(theme::kText));
        }
        y += ruler_h;
        dl->AddLine(ImVec2(origin.x, y), ImVec2(x1, y), theme::col(theme::kLine));
    }

    // --- Lanes -----------------------------------------------------------
    const float lanes_top = y;
    const float lanes_h = origin.y + avail.y - y;
    const float score_h = std::floor(px(28));
    const float wave_h = std::floor((lanes_h - score_h) * 0.40f);
    const float rms_h = std::floor((lanes_h - score_h) * 0.22f);
    const float spec_h = lanes_h - wave_h - rms_h - score_h;

    const ImPlotFlags plot_flags = ImPlotFlags_NoTitle | ImPlotFlags_NoLegend | ImPlotFlags_NoMenus |
                                   ImPlotFlags_NoBoxSelect | ImPlotFlags_NoMouseText | ImPlotFlags_NoFrame;
    const ImPlotAxisFlags x_flags = ImPlotAxisFlags_NoTickLabels | ImPlotAxisFlags_NoTickMarks |
                                    ImPlotAxisFlags_NoLabel | ImPlotAxisFlags_NoHighlight | ImPlotAxisFlags_NoMenus;
    const ImPlotAxisFlags y_flags = ImPlotAxisFlags_NoDecorations | ImPlotAxisFlags_Lock | ImPlotAxisFlags_NoHighlight |
                                    ImPlotAxisFlags_NoMenus;

    int hovered_marker = -1;
    bool any_plot_clicked = false;
    double clicked_t = 0.0;
    const auto plot_markers = [&](bool labels) {
        ImDrawList* pdl = ImPlot::GetPlotDrawList();
        const ImVec2 pp = ImPlot::GetPlotPos();
        const ImVec2 ps = ImPlot::GetPlotSize();
        ImPlot::PushPlotClipRect();
        const bool hovering = ImPlot::IsPlotHovered();
        const double mouse_t = ImPlot::GetPlotMousePos().x;
        for (int i = 0; i < static_cast<int>(all.size()); ++i) {
            const auto& m = all[static_cast<std::size_t>(i)];
            if (m.end_sec < t0 || m.start_sec > t1) continue;
            const ReviewDecision d =
                i < static_cast<int>(snap.review.size()) ? snap.review[static_cast<std::size_t>(i)] : ReviewDecision::Pending;
            const float mx0 = ImPlot::PlotToPixels(m.start_sec, 0).x;
            const float mx1 = ImPlot::PlotToPixels(m.end_sec, 0).x;
            const bool sel = i == selected_marker_;
            draw_marker_region(pdl, m, mx0, mx1, pp.y, pp.y + ps.y, d == ReviewDecision::Rejected ? 0.35f : 1.0f, sel);
            if (hovering) {
                const double pad = (t1 - t0) * 0.003;
                if (mouse_t >= m.start_sec - pad && mouse_t <= m.end_sec + pad) hovered_marker = i;
            }
            if (labels && m.type == MarkerType::Click && mx1 - mx0 < 3.0f) {
                const float cx = std::floor((mx0 + mx1) * 0.5f) + 0.5f;
                pdl->AddTriangleFilled(ImVec2(cx - px(4), pp.y), ImVec2(cx + px(4), pp.y), ImVec2(cx, pp.y + px(6)),
                                       theme::col(theme::kClick, d == ReviewDecision::Rejected ? 0.35f : 1.0f));
            }
            if (labels && sel) {
                char chip[48];
                std::snprintf(chip, sizeof(chip), "%c %s", theme::marker_glyph_char(m.type),
                              theme::duration_label(m.end_sec - m.start_sec).c_str());
                ImGui::PushFont(theme::fonts().mono, theme::kMonoSmall);
                const ImVec2 cs = ImGui::CalcTextSize(chip);
                const ImVec2 a(std::max(mx0, pp.x), pp.y + px(2));
                pdl->AddRectFilled(a, ImVec2(a.x + cs.x + px(10), a.y + cs.y + px(4)),
                                   theme::col(theme::marker_rgb(m.type)), px(2));
                pdl->AddText(ImVec2(a.x + px(5), a.y + px(2)), theme::col(theme::kGround), chip);
                ImGui::PopFont();
            }
        }
        ImPlot::PopPlotClipRect();
        // Click without drag: select the marker under the mouse, else seek.
        if (hovering && ImGui::IsMouseReleased(ImGuiMouseButton_Left) &&
            std::abs(ImGui::GetMouseDragDelta(ImGuiMouseButton_Left, 0.0f).x) < 3.0f) {
            any_plot_clicked = true;
            clicked_t = mouse_t;
        }
    };

    ImPlot::PushStyleVar(ImPlotStyleVar_PlotPadding, ImVec2(0, 0));
    ImPlot::PushStyleColor(ImPlotCol_PlotBg, theme::vec(theme::kGround));

    // Waveform (min/max envelope per pixel column).
    ImGui::SetCursorScreenPos(ImVec2(x0, y));
    if (ImPlot::BeginPlot("##wave", ImVec2(plot_w, wave_h), plot_flags)) {
        ImPlot::SetupAxes(nullptr, nullptr, x_flags, y_flags);
        ImPlot::SetupAxisLinks(ImAxis_X1, &view_start_sec_, &view_end_sec_);
        ImPlot::SetupAxisLimitsConstraints(ImAxis_X1, 0.0, std::max(snap.duration, 0.5));
        ImPlot::SetupAxisZoomConstraints(ImAxis_X1, 0.02, std::max(snap.duration, 0.5));
        ImPlot::SetupAxisLimits(ImAxis_Y1, -1.08, 1.08, ImGuiCond_Always);
        ImPlot::SetupFinish();
        plot_markers(true);
        ImDrawList* pdl = ImPlot::GetPlotDrawList();
        const ImVec2 pp = ImPlot::GetPlotPos();
        const ImVec2 ps = ImPlot::GetPlotSize();
        ImPlot::PushPlotClipRect();
        const float mid = std::floor(pp.y + ps.y * 0.5f) + 0.5f;
        pdl->AddLine(ImVec2(pp.x, mid), ImVec2(pp.x + ps.x, mid), theme::col(theme::kWave, 0.5f));
        // Full-scale guide lines (dashed amber: the clip level).
        const float top = ImPlot::PlotToPixels(0, 1.0).y, bot = ImPlot::PlotToPixels(0, -1.0).y;
        for (float x = pp.x; x < pp.x + ps.x; x += px(6)) {
            pdl->AddLine(ImVec2(x, top), ImVec2(x + px(3), top), theme::col(theme::kAmber, 0.45f));
            pdl->AddLine(ImVec2(x, bot), ImVec2(x + px(3), bot), theme::col(theme::kAmber, 0.45f));
        }
        if (snap.peaks) {
            snap.peaks->draw(pdl, t0, t1, pp.x, pp.x + ps.x, top, bot, theme::col(theme::kWave, 0.92f));
        }
        if (snap.source_stats) {
            for (const auto& r : snap.source_stats->clipping.regions) {
                if (r.end_sec < t0 || r.start_sec > t1) continue;
                const float cx0 = ImPlot::PlotToPixels(r.start_sec, 0).x;
                const float cx1 = std::max(cx0 + px(2), ImPlot::PlotToPixels(r.end_sec, 0).x);
                pdl->AddRectFilled(ImVec2(cx0, pp.y), ImVec2(cx1, pp.y + ps.y), theme::col(theme::kAmber, 0.35f));
            }
        }
        ImPlot::PopPlotClipRect();
        ImPlot::EndPlot();
    }
    lane_label(y, "Wave");
    tick_label(y + wave_h * 0.5f, "-\xE2\x88\x9E");
    // The top full-scale line shares its corner with the lane label, so only
    // the bottom one is labelled.
    tick_label(y + wave_h * (0.5f + 0.5f / 1.08f) - px(9), "0 dB");
    y += wave_h;
    dl->AddLine(ImVec2(origin.x, y), ImVec2(x1, y), theme::col(theme::kLine));

    // RMS (dB) with the draggable pause threshold.
    ImGui::SetCursorScreenPos(ImVec2(x0, y));
    if (ImPlot::BeginPlot("##rms", ImVec2(plot_w, rms_h), plot_flags)) {
        ImPlot::SetupAxes(nullptr, nullptr, x_flags, y_flags);
        ImPlot::SetupAxisLinks(ImAxis_X1, &view_start_sec_, &view_end_sec_);
        ImPlot::SetupAxisLimitsConstraints(ImAxis_X1, 0.0, std::max(snap.duration, 0.5));
        ImPlot::SetupAxisZoomConstraints(ImAxis_X1, 0.02, std::max(snap.duration, 0.5));
        ImPlot::SetupAxisLimits(ImAxis_Y1, -72.0, 0.0, ImGuiCond_Always);
        ImPlot::SetupFinish();
        plot_markers(false);
        if (!snap.rms.empty()) {
            std::vector<double> tx, ry;
            tx.reserve(snap.rms.size());
            ry.reserve(snap.rms.size());
            for (const auto& f : snap.rms) {
                if (f.time_sec < t0 - 1.0 || f.time_sec > t1 + 1.0) continue;
                tx.push_back(f.time_sec);
                ry.push_back(20.0 * std::log10(std::max(1e-6, f.rms)));
            }
            if (!tx.empty()) {
                ImPlot::PlotLine("rms", tx.data(), ry.data(), static_cast<int>(tx.size()),
                                 ImPlotSpec(ImPlotProp_LineColor, theme::vec(theme::kText), ImPlotProp_LineWeight,
                                            px(1.25f)));
            }
        }
        double thr_db = 20.0 * std::log10(std::max(1e-6, pause_cfg_.rms_threshold));
        if (ImPlot::DragLineY(0, &thr_db, theme::vec(theme::kPause), px(1.5f))) {
            pause_cfg_.rms_threshold = std::clamp(std::pow(10.0, thr_db / 20.0), 0.0005, 0.2);
        }
        ImPlot::EndPlot();
    }
    lane_label(y, "RMS");
    tick_label(y + rms_h * (20.0f / 72.0f), "-20");
    tick_label(y + rms_h * (60.0f / 72.0f), "-60");
    y += rms_h;
    dl->AddLine(ImVec2(origin.x, y), ImVec2(x1, y), theme::col(theme::kLine));

    // Composite score as a heat strip (coral at 6..96 % alpha).
    {
        const float sy0 = y, sy1 = y + score_h;
        dl->AddRectFilled(ImVec2(x0, sy0), ImVec2(x1, sy1), theme::col(theme::kPanel));
        if (snap.scores.size() >= 2) {
            const double dt = std::max(1e-3, snap.scores[1].time_sec - snap.scores[0].time_sec);
            dl->PushClipRect(ImVec2(x0, sy0), ImVec2(x1, sy1), true);
            for (const auto& s : snap.scores) {
                if (s.time_sec + dt < t0 || s.time_sec > t1) continue;
                const float a = static_cast<float>(0.06 + 0.90 * std::clamp(s.score, 0.0, 1.0));
                const float sx0 = to_x(s.time_sec - dt * 0.5), sx1 = std::max(sx0 + 1.0f, to_x(s.time_sec + dt * 0.5));
                dl->AddRectFilled(ImVec2(sx0, sy0 + 1), ImVec2(sx1, sy1), theme::col(theme::kCoral, a));
            }
            dl->PopClipRect();
        }
        ImGui::SetCursorScreenPos(ImVec2(x0, sy0));
        ImGui::InvisibleButton("##score", ImVec2(plot_w, score_h));
        if (ImGui::IsItemHovered() && !snap.scores.empty()) {
            const double t = t0 + (ImGui::GetIO().MousePos.x - x0) / plot_w * (t1 - t0);
            const auto it = std::min_element(snap.scores.begin(), snap.scores.end(), [&](const auto& a, const auto& b) {
                return std::abs(a.time_sec - t) < std::abs(b.time_sec - t);
            });
            ImGui::SetTooltip("Composite score %.2f at %s", it->score, theme::timecode(it->time_sec).c_str());
        }
        lane_label(y + std::floor((score_h - px(22)) * 0.5f) - px(1), "Score");
        y += score_h;
        dl->AddLine(ImVec2(origin.x, y), ImVec2(x1, y), theme::col(theme::kLine));
    }

    // Spectrogram.
    ImGui::SetCursorScreenPos(ImVec2(x0, y));
    const double max_hz = snap.spec && snap.spec->cols > 0 ? snap.spec->max_hz : 1.0;
    if (ImPlot::BeginPlot("##spec", ImVec2(plot_w, std::max(spec_h, px(60))), plot_flags)) {
        ImPlot::SetupAxes(nullptr, nullptr, x_flags, y_flags);
        ImPlot::SetupAxisLinks(ImAxis_X1, &view_start_sec_, &view_end_sec_);
        ImPlot::SetupAxisLimitsConstraints(ImAxis_X1, 0.0, std::max(snap.duration, 0.5));
        ImPlot::SetupAxisZoomConstraints(ImAxis_X1, 0.02, std::max(snap.duration, 0.5));
        ImPlot::SetupAxisLimits(ImAxis_Y1, 0.0, max_hz, ImGuiCond_Always);
        ImPlot::SetupFinish();
        if (snap.spec && snap.spec->cols > 0) {
            const auto& img = *snap.spec;
            // Column-major storage makes the visible time range one contiguous
            // slice, so only on-screen columns are submitted each frame.
            const int c0 = std::clamp(static_cast<int>(std::floor(t0 / img.col_sec)), 0, img.cols - 1);
            const int c1 = std::clamp(static_cast<int>(std::ceil(t1 / img.col_sec)), c0 + 1, img.cols);
            ImPlot::PushColormap("roomtone-spectrogram");
            ImPlot::PlotHeatmap("spec", img.values.data() + static_cast<std::size_t>(c0) * img.rows, img.rows, c1 - c0,
                                img.min_v, img.max_v, nullptr, ImPlotPoint(c0 * img.col_sec, 0.0),
                                ImPlotPoint(c1 * img.col_sec, img.max_hz),
                                ImPlotSpec(ImPlotProp_Flags, ImPlotHeatmapFlags_ColMajor));
            ImPlot::PopColormap();
        } else {
            ImPlot::PushPlotClipRect();
            const ImVec2 pp = ImPlot::GetPlotPos();
            ImPlot::GetPlotDrawList()->AddText(ImVec2(pp.x + px(12), pp.y + px(10)), theme::col(theme::kText3),
                                               "Spectrogram appears after Analyze.");
            ImPlot::PopPlotClipRect();
        }
        plot_markers(false);
        ImPlot::EndPlot();
    }
    lane_label(y, "Spec");
    if (snap.spec && snap.spec->cols > 0) {
        char k[16];
        std::snprintf(k, sizeof(k), "%.0fk", max_hz / 2000.0);
        tick_label(y + spec_h * 0.5f, k);
        tick_label(y + spec_h - px(10), "0");
    }
    ImPlot::PopStyleColor();
    ImPlot::PopStyleVar();

    // Playhead across all lanes.
    const float ppx = to_x(play);
    if (ppx >= x0 && ppx <= x1) {
        dl->AddLine(ImVec2(std::floor(ppx) + 0.5f, lanes_top), ImVec2(std::floor(ppx) + 0.5f, lanes_top + lanes_h),
                    theme::col(theme::kText, 0.95f), px(1.5f));
    }

    if (any_plot_clicked) {
        if (hovered_marker >= 0) {
            select_marker(hovered_marker, snap.duration, false);
            scroll_to_selected_ = true;
        }
        if (playing_) {
            seek_to(clicked_t, false);
        } else {
            playhead_sec_ = std::clamp(clicked_t, 0.0, snap.duration);
        }
    }
    if (hovered_marker >= 0 && !ImGui::IsMouseDragging(ImGuiMouseButton_Left)) {
        const auto& m = all[static_cast<std::size_t>(hovered_marker)];
        ImGui::BeginTooltip();
        theme::text_bold("%s%s%s", theme::marker_name(m.type), m.label.empty() ? "" : "  ", m.label.c_str());
        theme::text_mono_colored(theme::kText2, "%s  %s", theme::timecode(m.start_sec).c_str(),
                                 theme::duration_label(m.end_sec - m.start_sec).c_str());
        theme::text_dim("Click to select \xC2\xB7 drag to pan \xC2\xB7 wheel to zoom");
        ImGui::EndTooltip();
    }
}

void App::render_review_footer(const UiSnapshot& snap) {
    ImGui::BeginDisabled(!has_audio_);
    if (theme::glyph_button("##j", theme::Glyph::Back, "Back 5 s", "J")) seek_to(playhead_sec_.load() - 5.0, true);
    ImGui::SameLine(0, px(4));
    if (theme::glyph_button("##k", theme::Glyph::Stop, "Stop", "K")) stop_playback();
    ImGui::SameLine(0, px(4));
    if (theme::glyph_button("##l", theme::Glyph::Forward, "Play", "L")) start_playback();
    ImGui::SameLine(0, px(14));
    ImGui::Checkbox("Follow playhead", &follow_playhead_);
    theme::tooltip("Keep the playhead centred while playing.", "F");
    ImGui::SameLine(0, px(18));
    ImGui::AlignTextToFramePadding();
    theme::text_dim("Zoom");
    ImGui::SameLine();
    const double dur = std::max(0.5, snap.duration);
    double span = std::clamp(view_end_sec_ - view_start_sec_, 0.05, dur);
    float zoom = static_cast<float>(std::log(span));
    ImGui::SetNextItemWidth(px(140));
    if (ImGui::SliderFloat("##zoom", &zoom, static_cast<float>(std::log(0.05)), static_cast<float>(std::log(dur)), "")) {
        const double center = (view_start_sec_ + view_end_sec_) * 0.5;
        span = std::exp(static_cast<double>(zoom));
        view_start_sec_ = std::clamp(center - span * 0.5, 0.0, std::max(0.0, dur - span));
        view_end_sec_ = view_start_sec_ + span;
    }
    theme::tooltip("Visible time span. Mouse wheel over the plots zooms too.", "Z zoom to marker  \xC2\xB7  Ctrl+0 fit");
    ImGui::SameLine();
    ImGui::AlignTextToFramePadding();
    theme::text_mono_colored(theme::kText2, "%.1f s view", view_end_sec_ - view_start_sec_);
    ImGui::EndDisabled();
}
