// Polish workspace: the repair + mastering chain as a strip of stage chips in
// processing order, settings for the selected stage, the before/after
// loudness table and short-term loudness curve, render and export actions.
// Also the MP3 export dialog.

#include "AppCommon.hpp"

#include "audio_core/Loudness.hpp"

#include <imgui.h>
#include <imgui_internal.h>
#include <implot.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>

namespace fs = std::filesystem;
using theme::px;

namespace {

struct StageInfo {
    const char* name;
    const char* description;
    IconId icon;
};

constexpr StageInfo kStages[10] = {
    {"Declip", "Rebuild clipped peaks (LSAR)", IconId::Declip},
    {"De-hum", "50/60 Hz mains hum notches", IconId::Dehum},
    {"HPF / plosive", "Rumble high-pass + pop suppression", IconId::HighPass},
    {"Click repair", "Re-synthesise detected clicks", IconId::ClickRepair},
    {"Denoise", "Spectral subtraction", IconId::NoiseReduction},
    {"De-ess", "Split-band sibilance control", IconId::DeEsser},
    {"Breaths", "Attenuate or fill with room tone", IconId::RoomTone},
    {"Cuts", "Remove marked regions", IconId::PauseTrim},
    {"Leveler", "Slow speech gain riding", IconId::Leveler},
    {"Loudness", "Normalize + true-peak limit", IconId::LoudnessMeter},
};

void draw_checkbox(ImDrawList* dl, ImVec2 p, float s, bool on) {
    if (on) {
        dl->AddRectFilled(p, ImVec2(p.x + s, p.y + s), theme::col(theme::kCyan), px(2));
        const ImVec2 c(p.x + s * 0.5f, p.y + s * 0.5f);
        const ImVec2 pts[3] = {ImVec2(c.x - s * 0.3f, c.y), ImVec2(c.x - s * 0.07f, c.y + s * 0.24f),
                               ImVec2(c.x + s * 0.32f, c.y - s * 0.26f)};
        dl->AddPolyline(pts, 3, theme::col(theme::kCyanInk), ImDrawFlags_None, std::max(1.2f, s * 0.14f));
    } else {
        dl->AddRect(p, ImVec2(p.x + s, p.y + s), theme::col(theme::kText3), px(2));
    }
}

void dashed_rect(ImDrawList* dl, ImVec2 a, ImVec2 b, ImU32 col, float dash) {
    for (float x = a.x; x < b.x; x += dash * 2) {
        dl->AddLine(ImVec2(x, a.y + 0.5f), ImVec2(std::min(b.x, x + dash), a.y + 0.5f), col);
        dl->AddLine(ImVec2(x, b.y - 0.5f), ImVec2(std::min(b.x, x + dash), b.y - 0.5f), col);
    }
    for (float y = a.y; y < b.y; y += dash * 2) {
        dl->AddLine(ImVec2(a.x + 0.5f, y), ImVec2(a.x + 0.5f, std::min(b.y, y + dash)), col);
        dl->AddLine(ImVec2(b.x - 0.5f, y), ImVec2(b.x - 0.5f, std::min(b.y, y + dash)), col);
    }
}

}  // namespace

void App::render_polish(const UiSnapshot& snap) {
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(px(12), px(10)));
    ImGui::BeginChild("##polish", ImVec2(0, 0), ImGuiChildFlags_AlwaysUseWindowPadding);
    ImGui::PopStyleVar();

    // Header: title + hint, Recommended + Render on the right.
    {
        ImGui::AlignTextToFramePadding();
        ImGui::PushFont(theme::fonts().ui_bold, 15.0f);
        ImGui::TextUnformatted("Polish chain");
        ImGui::PopFont();
        ImGui::SameLine();
        ImGui::AlignTextToFramePadding();
        ImGui::PushFont(theme::fonts().ui, theme::kSmallSize);
        theme::text_dim("Fixed order, left to right. Click a stage to edit; untick to bypass.");
        ImGui::PopFont();
        const float render_w = px(170), rec_w = px(118);
        ImGui::SameLine(ImGui::GetContentRegionMax().x - render_w - rec_w - ImGui::GetStyle().ItemSpacing.x);
        if (theme::button("Recommended", {theme::ButtonKind::Default, nullptr, IconId::Count, rec_w})) {
            app::apply_recommended_polish(polish_cfg_);
        }
        theme::tooltip("Enable the same stages as the CLI's --polish-all:\n"
                       "declip, de-hum, high-pass, click repair, denoise, de-ess, leveler, loudness.");
        ImGui::SameLine();
        ImGui::BeginDisabled(!has_audio_ || analyzing_ || polishing_);
        if (theme::button("Render polished", {theme::ButtonKind::Primary, "Ctrl+R", IconId::Count, render_w})) {
            run_polish();
        }
        ImGui::EndDisabled();
        theme::tooltip("Render the enabled stages in chain order. Rejected markers are never touched.", "Ctrl+R");
    }
    ImGui::Dummy(ImVec2(0, px(2)));
    render_stage_strip(snap);
    ImGui::Dummy(ImVec2(0, px(6)));
    {
        // Full-width hairline under the strip.
        const ImVec2 p = ImGui::GetCursorScreenPos();
        ImGui::GetWindowDrawList()->AddLine(ImVec2(p.x - px(12), p.y), ImVec2(p.x + ImGui::GetContentRegionAvail().x + px(12), p.y),
                                            theme::col(theme::kLine));
        ImGui::Dummy(ImVec2(0, px(8)));
    }

    const float left_w = std::floor(px(372));
    ImGui::BeginChild("##polish_left", ImVec2(left_w, 0), ImGuiChildFlags_None);
    render_stage_settings(snap);
    ImGui::EndChild();
    ImGui::SameLine(0, px(16));
    ImGui::BeginChild("##polish_right", ImVec2(0, 0), ImGuiChildFlags_None);
    render_loudness_card(snap);
    ImGui::EndChild();

    ImGui::EndChild();
}

void App::render_stage_strip(const UiSnapshot& snap) {
    auto& p = polish_cfg_;
    bool* enabled[10] = {&p.declip, &p.dehum, &p.highpass, &p.repair_clicks, &p.denoise, &p.deess,
                         nullptr,   &polish_apply_cuts_, &p.level, &p.normalize};
    const bool has_markers = !snap.markers.all().empty();

    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float chevron_w = px(14);
    const float avail = ImGui::GetContentRegionAvail().x;
    const float chip_w = std::max(px(98), std::floor((avail - chevron_w * 9) / 10.0f));
    const float chip_h = std::floor(px(74));
    const float total_w = chip_w * 10 + chevron_w * 9;
    ImGui::BeginChild("##strip", ImVec2(0, chip_h + (total_w > avail ? px(12) : 0.0f)), ImGuiChildFlags_None,
                      ImGuiWindowFlags_HorizontalScrollbar);
    dl = ImGui::GetWindowDrawList();
    for (int i = 0; i < 10; ++i) {
        bool on = false;
        std::string state;
        bool warn = false;
        char buf[64];
        switch (i) {
            case 0: on = p.declip; state = "on"; break;
            case 1:
                on = p.dehum;
                if (p.hum.auto_detect || p.hum.fundamental_hz <= 0.0) state = "auto 50/60";
                else { std::snprintf(buf, sizeof(buf), "%.0f Hz", p.hum.fundamental_hz); state = buf; }
                break;
            case 2:
                on = p.highpass;
                std::snprintf(buf, sizeof(buf), "%.0f Hz", p.plosive.highpass_hz);
                state = buf;
                break;
            case 3:
                on = p.repair_clicks;
                state = "LSAR";
                warn = on && !has_markers;
                break;
            case 4:
                on = p.denoise;
                std::snprintf(buf, sizeof(buf), "%.1f dB", p.noise.reduction_db);
                state = buf;
                break;
            case 5:
                on = p.deess;
                std::snprintf(buf, sizeof(buf), "%.0f-%.0f kHz", p.deess_cfg.low_hz / 1000.0, p.deess_cfg.high_hz / 1000.0);
                state = buf;
                break;
            case 6:
                on = p.breath_mode != audio_core::BreathMode::Keep;
                state = p.breath_mode == audio_core::BreathMode::RoomTone ? "room tone" : "attenuate";
                warn = on && !has_markers;
                break;
            case 7: {
                on = polish_apply_cuts_;
                std::string kinds;
                if (edit_cfg_.cut_pauses) kinds += "pauses ";
                if (edit_cfg_.cut_clicks) kinds += "clicks ";
                if (edit_cfg_.cut_breaths) kinds += "breaths ";
                if (edit_cfg_.cut_fillers) kinds += "fillers ";
                if (edit_cfg_.cut_repeats) kinds += "repeats ";
                if (kinds.empty()) kinds = "none ";
                kinds.pop_back();
                if (edit_cfg_.cut_pauses && edit_cfg_.pause_keep_sec > 0.0) {
                    std::snprintf(buf, sizeof(buf), " \xE2\x86\x92 %.2f s", edit_cfg_.pause_keep_sec);
                    kinds += buf;
                }
                state = kinds;
                warn = on && !has_markers;
                break;
            }
            case 8:
                on = p.level;
                std::snprintf(buf, sizeof(buf), "%.0f dBFS", p.leveler.target_rms_dbfs);
                state = buf;
                break;
            case 9:
                on = p.normalize;
                std::snprintf(buf, sizeof(buf), "%.0f / %.0f dBTP", p.loudness.target_lufs,
                              p.loudness.true_peak_ceiling_dbtp);
                state = buf;
                break;
            default: break;
        }
        if (!on) state = "bypassed";
        if (warn) state = "needs Analyze";

        const ImVec2 cp = ImGui::GetCursorScreenPos();
        const ImVec2 ce(cp.x + chip_w, cp.y + chip_h);
        ImGui::PushID(i);
        const bool clicked = ImGui::InvisibleButton("##chip", ImVec2(chip_w, chip_h));
        const bool hovered = ImGui::IsItemHovered();
        ImGui::PopID();
        const float box = std::floor(px(13));
        const ImVec2 box_p(cp.x + px(9), cp.y + px(9));
        if (clicked) {
            const ImVec2 m = ImGui::GetIO().MousePos;
            const bool on_box = m.x >= box_p.x - px(4) && m.x <= box_p.x + box + px(24) && m.y >= box_p.y - px(4) &&
                                m.y <= box_p.y + box + px(4);
            if (on_box) {
                if (enabled[i]) {
                    *enabled[i] = !*enabled[i];
                } else {
                    if (p.breath_mode == audio_core::BreathMode::Keep) {
                        p.breath_mode = last_breath_mode_;
                    } else {
                        last_breath_mode_ = p.breath_mode;
                        p.breath_mode = audio_core::BreathMode::Keep;
                    }
                }
            } else {
                selected_stage_ = i;
            }
        }
        {
            char tip[160];
            std::snprintf(tip, sizeof(tip), "%02d %s: %s", i + 1, kStages[i].name, kStages[i].description);
            theme::tooltip(tip, "Click: edit settings  \xC2\xB7  checkbox: bypass");
        }
        const bool sel = selected_stage_ == i;
        if (on) {
            dl->AddRectFilled(cp, ce, theme::col(sel ? theme::kHover : (hovered ? theme::kHover : theme::kField)), px(3));
            dl->AddRect(cp, ce, theme::col(sel ? theme::kCyan : theme::kLineStrong), px(3), 0, sel ? px(1.5f) : 1.0f);
        } else {
            if (sel || hovered) dl->AddRectFilled(cp, ce, theme::col(theme::kField, 0.6f), px(3));
            dashed_rect(dl, cp, ce, theme::col(sel ? theme::kCyan : theme::kLineStrong), px(3));
        }
        draw_checkbox(dl, box_p, box, on);
        ImGui::PushFont(theme::fonts().mono, theme::kMonoSmall);
        char num[4];
        std::snprintf(num, sizeof(num), "%02d", i + 1);
        dl->AddText(ImVec2(box_p.x + box + px(6), box_p.y + std::floor((box - ImGui::GetFontSize()) * 0.5f)),
                    theme::col(theme::kText2), num);
        ImGui::PopFont();
        const float icon = std::floor(px(16));
        icons::draw(dl, kStages[i].icon, ImVec2(ce.x - icon - px(8), cp.y + px(7)), icon,
                    theme::col(on ? theme::kCyan : theme::kText3));
        ImGui::PushFont(theme::fonts().ui_bold, 13.0f);
        dl->PushClipRect(cp, ImVec2(ce.x - px(4), ce.y), true);
        dl->AddText(ImVec2(cp.x + px(9), cp.y + px(28)), theme::col(on ? theme::kText : theme::kText3), kStages[i].name);
        ImGui::PopFont();
        ImGui::PushFont(theme::fonts().mono, theme::kMonoSmall);
        dl->AddText(ImVec2(cp.x + px(9), cp.y + px(48)),
                    theme::col(warn ? theme::kAmber : on ? theme::kCyan : theme::kText3), state.c_str());
        ImGui::PopFont();
        dl->PopClipRect();
        if (warn) {
            dl->AddRectFilled(ImVec2(cp.x + 1, ce.y - px(3)), ImVec2(ce.x - 1, ce.y - 1), theme::col(theme::kAmber), px(1));
        }
        if (i < 9) {
            ImGui::SameLine(0, 0);
            const ImVec2 ch = ImGui::GetCursorScreenPos();
            theme::draw_glyph(dl, theme::Glyph::Chevron, ImVec2(ch.x + chevron_w * 0.5f, ch.y + chip_h * 0.5f), px(12),
                              theme::col(theme::kText2));
            ImGui::Dummy(ImVec2(chevron_w, chip_h));
            ImGui::SameLine(0, 0);
        }
    }
    ImGui::EndChild();
}

void App::render_stage_settings(const UiSnapshot& snap) {
    auto& p = polish_cfg_;
    const int s = std::clamp(selected_stage_, 0, 9);
    const float label_w = px(118);
    theme::begin_card("##stage_settings", ImVec2(0, px(292)), true);
    {
        char title[64];
        std::snprintf(title, sizeof(title), "%02d %s", s + 1, kStages[s].name);
        theme::section_title(title, kStages[s].icon, kStages[s].description);
        ImGui::Dummy(ImVec2(0, px(4)));
        ImGui::PushItemWidth(-1);
        switch (s) {
            case 0:
                ImGui::Checkbox("Enabled", &p.declip);
                app::slider_field("Clip level", &p.declip_cfg.level_fraction, 0.90, 1.0, "%.3f", label_w);
                theme::tooltip("Samples at or above this fraction of the peak count as clipped.");
                app::slider_field("Longest run (ms)", &p.declip_cfg.max_run_ms, 1.0, 30.0, "%.1f", label_w);
                ImGui::Checkbox("Make headroom (scale to 0.98 peak)", &p.declip_cfg.apply_headroom);
                if (snap.source_stats) {
                    const auto& clip = snap.source_stats->clipping;
                    if (clip.regions.empty()) {
                        theme::text_dim("No clipping detected in the source.");
                    } else {
                        theme::text_colored(theme::kAmber, "Source: %.3f %% clipped, %d regions", clip.clipped_percent,
                                            static_cast<int>(clip.regions.size()));
                    }
                }
                break;
            case 1: {
                ImGui::Checkbox("Enabled", &p.dehum);
                theme::field_label("Mains", label_w);
                int mode = p.hum.auto_detect || p.hum.fundamental_hz <= 0.0 ? 0 : (p.hum.fundamental_hz < 55.0 ? 1 : 2);
                const char* modes[] = {"Auto (50 or 60 Hz)", "50 Hz", "60 Hz"};
                if (ImGui::Combo("##mains", &mode, modes, 3)) {
                    p.hum.auto_detect = mode == 0;
                    p.hum.fundamental_hz = mode == 0 ? 0.0 : (mode == 1 ? 50.0 : 60.0);
                }
                theme::field_label("Harmonics", label_w);
                ImGui::SliderInt("##harm", &p.hum.harmonics, 1, 16);
                app::slider_field("Notch Q", &p.hum.q, 5.0, 80.0, "%.0f", label_w);
                theme::text_dim("Auto is a no-op when no hum is found.");
                break;
            }
            case 2:
                ImGui::Checkbox("Enabled", &p.highpass);
                app::slider_field("High-pass (Hz)", &p.plosive.highpass_hz, 20.0, 200.0, "%.0f", label_w);
                ImGui::Checkbox("Suppress plosives (p/b pops)", &p.plosive.suppress_plosives);
                app::slider_field("Pop threshold", &p.plosive.plosive_threshold_db, 2.0, 18.0, "%.1f dB", label_w);
                app::slider_field("Max reduction", &p.plosive.max_reduction_db, 0.0, 30.0, "%.1f dB", label_w);
                break;
            case 3:
                ImGui::Checkbox("Enabled", &p.repair_clicks);
                app::slider_field("Longest gap (ms)", &p.click_repair.max_gap_ms, 2.0, 60.0, "%.1f", label_w);
                app::slider_field("Context (ms)", &p.click_repair.context_ms, 5.0, 60.0, "%.1f", label_w);
                app::slider_field("Pad (ms)", &p.click_repair.pad_ms, 0.0, 5.0, "%.1f", label_w);
                theme::text_dim("Uses accepted + pending click markers (run Analyze).");
                break;
            case 4:
                ImGui::Checkbox("Enabled", &p.denoise);
                app::slider_field("Reduction", &p.noise.reduction_db, 0.0, 30.0, "%.1f dB", label_w);
                app::slider_field("Sensitivity", &p.noise.sensitivity_db, 0.0, 18.0, "%.1f dB", label_w);
                app::slider_field("Profile (%)", &p.noise.profile_quietest_percent, 2.0, 40.0, "%.0f", label_w);
                theme::tooltip("Share of the quietest frames the noise profile is learned from.");
                theme::field_label("Noise profile", label_w);
                theme::text_dim("Learned from quiet frames");
                break;
            case 5:
                ImGui::Checkbox("Enabled", &p.deess);
                app::slider_field("Band low (Hz)", &p.deess_cfg.low_hz, 2500.0, 9000.0, "%.0f", label_w);
                app::slider_field("Band high (Hz)", &p.deess_cfg.high_hz, 5000.0, 16000.0, "%.0f", label_w);
                app::slider_field("Threshold", &p.deess_cfg.threshold_db, 0.0, 18.0, "%.1f dB", label_w);
                app::slider_field("Max reduction", &p.deess_cfg.max_reduction_db, 0.0, 24.0, "%.1f dB", label_w);
                break;
            case 6: {
                theme::field_label("Breaths", label_w);
                int mode = static_cast<int>(p.breath_mode);
                const char* modes[] = {"Keep (bypass)", "Attenuate", "Room tone"};
                if (ImGui::Combo("##breath_mode", &mode, modes, 3)) {
                    p.breath_mode = static_cast<audio_core::BreathMode>(mode);
                    if (p.breath_mode != audio_core::BreathMode::Keep) last_breath_mode_ = p.breath_mode;
                }
                theme::tooltip("Room tone replaces breaths with noise captured from the recording's pauses.");
                app::slider_field("Longest fill (s)", &p.room_tone_max_sec, 0.2, 5.0, "%.1f", label_w);
                app::slider_field("Tone gain", &p.room_tone.tone_gain, 0.0, 2.0, "%.2f", label_w);
                app::slider_field("Ramp (ms)", &p.room_tone.ramp_ms, 1.0, 40.0, "%.0f", label_w);
                break;
            }
            case 7: {
                ImGui::Checkbox("Apply cuts in the polished render", &polish_apply_cuts_);
                bool dirty = false;
                dirty |= ImGui::Checkbox("Pauses", &edit_cfg_.cut_pauses);
                ImGui::SameLine();
                dirty |= ImGui::Checkbox("Clicks", &edit_cfg_.cut_clicks);
                ImGui::SameLine();
                dirty |= ImGui::Checkbox("Breaths", &edit_cfg_.cut_breaths);
                dirty |= ImGui::Checkbox("Fillers", &edit_cfg_.cut_fillers);
                ImGui::SameLine();
                dirty |= ImGui::Checkbox("Repeats", &edit_cfg_.cut_repeats);
                dirty |= app::slider_field("Pause keep (s)", &edit_cfg_.pause_keep_sec, 0.0, 1.5, "%.2f", label_w);
                theme::tooltip("When cutting pauses, shorten them to this length instead of removing them.");
                dirty |= app::slider_field("Crossfade (ms)", &edit_cfg_.crossfade_ms, 0.0, 30.0, "%.1f", label_w);
                if (dirty) {
                    std::lock_guard<std::mutex> lock(data_mutex_);
                    edited_cache_dirty_ = true;
                }
                break;
            }
            case 8:
                ImGui::Checkbox("Enabled", &p.level);
                app::slider_field("Target RMS", &p.leveler.target_rms_dbfs, -30.0, -12.0, "%.1f dBFS", label_w);
                app::slider_field("Max boost", &p.leveler.max_boost_db, 0.0, 24.0, "%.1f dB", label_w);
                app::slider_field("Max cut", &p.leveler.max_cut_db, 0.0, 24.0, "%.1f dB", label_w);
                break;
            case 9: {
                ImGui::Checkbox("Enabled", &p.normalize);
                theme::field_label("Target", label_w);
                const int preset = lufs_custom_ ? -1 : app::lufs_preset_index(p.loudness.target_lufs);
                if (ImGui::BeginCombo("##lufs_target_stage", preset >= 0 ? app::kLufsPresets[preset].label : "Custom")) {
                    for (int i = 0; i < app::kLufsPresetCount; ++i) {
                        if (ImGui::Selectable(app::kLufsPresets[i].label, preset == i)) {
                            p.loudness.target_lufs = app::kLufsPresets[i].lufs;
                            lufs_custom_ = false;
                        }
                    }
                    if (ImGui::Selectable("Custom", preset < 0)) lufs_custom_ = true;
                    ImGui::EndCombo();
                }
                if (preset < 0) {
                    app::slider_field("Custom LUFS", &p.loudness.target_lufs, -40.0, -5.0, "%.1f", label_w);
                }
                app::slider_field("True-peak ceiling", &p.loudness.true_peak_ceiling_dbtp, -6.0, 0.0, "%.1f dBTP",
                                  label_w);
                break;
            }
            default: break;
        }
        ImGui::PopItemWidth();
    }
    theme::end_card();

    ImGui::Dummy(ImVec2(0, px(6)));
    theme::begin_card("##render_report", ImVec2(0, 0), true);
    theme::text_bold("Last render report");
    const audio_core::PolishReport* report = snap.polish_report.get();
    if (!report) {
        theme::text_dim(has_audio_ ? "Not rendered yet. Ctrl+R renders the chain." : "Open a file first.");
        if (has_audio_ && snap.markers.all().empty() && !snap.source_stats) {
            theme::text_dim("Tip: Analyze first so clicks, breaths and");
            theme::text_dim("pauses can be repaired.");
        }
    } else {
        ImGui::PushFont(theme::fonts().ui, 13.0f);
        const auto line = [](const char* fmt, auto... args) {
            ImGui::PushStyleColor(ImGuiCol_Text, theme::vec(theme::kText));
            ImGui::Text(fmt, args...);
            ImGui::PopStyleColor();
        };
        if (report->stages_run.empty()) line("%s", "No stages enabled (copy of the source)");
        if (app::stage_ran(*report, "declip")) line("Declip: %d region(s) repaired", report->clip_regions_repaired);
        if (app::stage_ran(*report, "dehum")) {
            if (report->hum_detected) line("Hum @ %.0f Hz removed", report->hum_fundamental_hz);
            else line("%s", "No hum detected");
        }
        if (app::stage_ran(*report, "highpass")) line("Plosives suppressed: %d", report->plosives_suppressed);
        if (app::stage_ran(*report, "repair_clicks"))
            line("Clicks repaired: %d (%d skipped)", report->clicks_repaired, report->clicks_skipped);
        if (app::stage_ran(*report, "denoise"))
            line("Noise floor %.1f \xE2\x86\x92 %.1f dBFS", report->noise_floor_before_dbfs, report->noise_floor_after_dbfs);
        if (app::stage_ran(*report, "deess")) line("Sibilance events: %d", report->sibilance_events);
        if (app::stage_ran(*report, "breaths:room_tone")) line("Breaths filled with room tone: %d", report->breaths_filled);
        if (app::stage_ran(*report, "breaths:attenuate")) line("%s", "Breaths attenuated");
        if (app::stage_ran(*report, "cuts")) line("Cut %d region(s), %.2f s removed", report->regions_cut, report->removed_sec);
        if (app::stage_ran(*report, "level"))
            line("Leveler gain %+.1f .. %+.1f dB", report->leveler_min_gain_db, report->leveler_max_gain_db);
        if (app::stage_ran(*report, "normalize")) line("Normalize gain %+.1f dB", report->normalize_gain_db);
        ImGui::PopFont();
        theme::text_mono_colored(theme::kText2, "Rendered %.2f s of audio", snap.polished_sec);
    }
    theme::end_card();
}

void App::render_loudness_card(const UiSnapshot& snap) {
    auto& p = polish_cfg_;
    const audio_core::PolishReport* report = snap.polish_report.get();
    const audio_core::LoudnessStats* src =
        snap.source_stats ? &snap.source_stats->loudness : (report ? &report->loudness_before : nullptr);

    // Title row with target + ceiling controls and the render state badge.
    {
        ImGui::AlignTextToFramePadding();
        theme::text_bold("Loudness \xC2\xB7 BS.1770-4");
        ImGui::SameLine(0, px(14));
        ImGui::AlignTextToFramePadding();
        theme::text_dim("Target");
        ImGui::SameLine();
        ImGui::SetNextItemWidth(px(196));
        const int preset = lufs_custom_ ? -1 : app::lufs_preset_index(p.loudness.target_lufs);
        if (ImGui::BeginCombo("##lufs_target", preset >= 0 ? app::kLufsPresets[preset].label : "Custom")) {
            for (int i = 0; i < app::kLufsPresetCount; ++i) {
                if (ImGui::Selectable(app::kLufsPresets[i].label, preset == i)) {
                    p.loudness.target_lufs = app::kLufsPresets[i].lufs;
                    lufs_custom_ = false;
                }
            }
            if (ImGui::Selectable("Custom", preset < 0)) lufs_custom_ = true;
            ImGui::EndCombo();
        }
        if (preset < 0) {
            ImGui::SameLine();
            ImGui::SetNextItemWidth(px(84));
            ImGui::PushFont(theme::fonts().mono, theme::kMonoSize);
            if (ImGui::InputDouble("##lufs_custom", &p.loudness.target_lufs, 0.0, 0.0, "%.1f")) {
                p.loudness.target_lufs = std::clamp(p.loudness.target_lufs, -40.0, -5.0);
            }
            ImGui::PopFont();
        }
        ImGui::SameLine(0, px(12));
        ImGui::AlignTextToFramePadding();
        theme::text_dim("Ceiling");
        ImGui::SameLine();
        ImGui::SetNextItemWidth(px(92));
        ImGui::PushFont(theme::fonts().mono, theme::kMonoSize);
        if (ImGui::InputDouble("##tp_ceiling", &p.loudness.true_peak_ceiling_dbtp, 0.0, 0.0, "%.1f dBTP")) {
            p.loudness.true_peak_ceiling_dbtp = std::clamp(p.loudness.true_peak_ceiling_dbtp, -6.0, 0.0);
        }
        ImGui::PopFont();
        const char* badge = !report ? "Not rendered" : snap.polish_stale ? "Stale \xC2\xB7 re-render" : "Rendered";
        const auto kind = !report ? theme::BadgeKind::Neutral
                          : snap.polish_stale ? theme::BadgeKind::Stale
                                              : theme::BadgeKind::Rendered;
        const float bw = theme::badge_size(badge).x;
        ImGui::SameLine(std::max(ImGui::GetCursorPosX(), ImGui::GetContentRegionMax().x - bw));
        theme::badge(badge, kind);
        if (snap.polish_stale) theme::tooltip("Settings or markers changed since this render.", "Ctrl+R");
    }
    ImGui::Dummy(ImVec2(0, px(2)));

    // Measurements table.
    theme::begin_card("##loud_table", ImVec2(0, px(292)), false);
    {
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const ImVec2 o = ImGui::GetCursorScreenPos();
        const float w = ImGui::GetContentRegionAvail().x;
        const float head_h = std::floor(px(32));
        const float row_h = std::floor(px(51));
        const float c_measure = o.x + px(12);
        const float c_orig_r = o.x + w * 0.52f;
        const float c_pol_r = o.x + w * 0.79f;
        const float c_tgt_r = o.x + w - px(12);
        dl->AddRectFilled(ImVec2(o.x + w * 0.80f, o.y), ImVec2(o.x + w, o.y + head_h + row_h * 5),
                          theme::col(theme::kPanel));
        ImGui::PushFont(theme::fonts().ui, theme::kSmallSize);
        const float hy = o.y + std::floor((head_h - ImGui::GetFontSize()) * 0.5f);
        const auto rtext = [&](float right, float y, std::uint32_t c, const char* t) {
            dl->AddText(ImVec2(right - ImGui::CalcTextSize(t).x, y), theme::col(c), t);
        };
        dl->AddText(ImVec2(c_measure, hy), theme::col(theme::kText2), "Measure");
        rtext(c_orig_r, hy, theme::kCoral, "Original");
        rtext(c_pol_r, hy, theme::kCyan, "Polished");
        rtext(c_tgt_r, hy, theme::kText2, "Target");
        ImGui::PopFont();
        dl->AddLine(ImVec2(o.x, o.y + head_h), ImVec2(o.x + w, o.y + head_h), theme::col(theme::kLine));

        char tgt_lufs[32], tgt_tp[32];
        std::snprintf(tgt_lufs, sizeof(tgt_lufs), "%.1f LUFS", p.loudness.target_lufs);
        std::snprintf(tgt_tp, sizeof(tgt_tp), "\xE2\x89\xA4 %.1f dBTP", p.loudness.true_peak_ceiling_dbtp);
        const auto pct = [](double v) {
            char b[32];
            if (v <= 0.0) std::snprintf(b, sizeof(b), "0");
            else std::snprintf(b, sizeof(b), "%.3f", v);
            return std::string(b);
        };
        const auto lu = [](double v) {
            char b[32];
            std::snprintf(b, sizeof(b), "%.1f", v);
            return std::string(b);
        };
        const bool denoised = report && app::stage_ran(*report, "denoise");
        char nf_before[32] = "--", nf_after[32] = "--";
        if (denoised) {
            std::snprintf(nf_before, sizeof(nf_before), "%.1f", report->noise_floor_before_dbfs);
            std::snprintf(nf_after, sizeof(nf_after), "%.1f", report->noise_floor_after_dbfs);
        }
        struct Row {
            const char* name;
            std::string orig;
            std::string pol;
            const char* target;
            bool orig_warn;
            bool pol_warn;
        };
        const Row rows[5] = {
            {"Integrated", src ? app::format_lufs(src->integrated_lufs) : "--",
             report ? app::format_lufs(report->loudness_after.integrated_lufs) : "--", tgt_lufs, false, false},
            {"True peak", src ? app::format_peak(src->true_peak_dbtp) : "--",
             report ? app::format_peak(report->loudness_after.true_peak_dbtp) : "--", tgt_tp,
             src && src->true_peak_dbtp > app::kTruePeakWarnDbtp,
             report && report->loudness_after.true_peak_dbtp > app::kTruePeakWarnDbtp},
            {"Loudness range", src ? lu(src->loudness_range_lu) : "--",
             report ? lu(report->loudness_after.loudness_range_lu) : "--", "LU", false, false},
            {"Noise floor", nf_before, nf_after, "dBFS", false, false},
            {"Clipped", snap.source_stats ? pct(snap.source_stats->clipping.clipped_percent) : "--",
             snap.polish_extras ? pct(snap.polish_extras->polished_clipped_percent) : "--", "% samples",
             snap.source_stats && snap.source_stats->clipping.clipped_percent > 0.0,
             snap.polish_extras && snap.polish_extras->polished_clipped_percent > 0.0},
        };
        for (int r = 0; r < 5; ++r) {
            const float ry = o.y + head_h + row_h * r;
            if (r > 0) dl->AddLine(ImVec2(o.x, ry), ImVec2(o.x + w, ry), theme::col(theme::kLine));
            ImGui::PushFont(theme::fonts().ui, 0.0f);
            dl->AddText(ImVec2(c_measure, ry + px(10)), theme::col(theme::kText), rows[r].name);
            ImGui::PopFont();
            ImGui::PushFont(theme::fonts().mono, 21.0f);
            const float vy = ry + std::floor((row_h - ImGui::GetFontSize()) * 0.5f) + px(2);
            rtext(c_orig_r, vy, rows[r].orig_warn ? theme::kAmber : theme::kText, rows[r].orig.c_str());
            if (rows[r].orig_warn) {
                const float vw = ImGui::CalcTextSize(rows[r].orig.c_str()).x;
                ImGui::PopFont();
                const char* tag = r == 4 ? "CLIP" : "OVER";
                const ImVec2 bs = theme::badge_size(tag);
                theme::draw_badge(dl, ImVec2(c_orig_r - vw - bs.x - px(6), ry + std::floor((row_h - bs.y) * 0.5f) + px(2)),
                                  tag, theme::BadgeKind::Stale);
                ImGui::PushFont(theme::fonts().mono, 21.0f);
            }
            rtext(c_pol_r, vy, rows[r].pol_warn ? theme::kAmber : theme::kCyan, rows[r].pol.c_str());
            ImGui::PopFont();
            ImGui::PushFont(theme::fonts().mono, theme::kMonoSmall);
            rtext(c_tgt_r, ry + std::floor((row_h - ImGui::GetFontSize()) * 0.5f), theme::kText2, rows[r].target);
            ImGui::PopFont();
        }
        ImGui::Dummy(ImVec2(w, head_h + row_h * 5));
    }
    theme::end_card();
    if (src && src->true_peak_dbtp > app::kTruePeakWarnDbtp && !report) {
        theme::text_colored(theme::kAmber, "Source true peak is above -1 dBTP: enable Loudness to limit it.");
    } else if (!src && !report) {
        theme::text_dim("Run Analyze to measure the source; render to compare.");
    }

    ImGui::Dummy(ImVec2(0, px(4)));
    // Short-term loudness, original vs polished vs target.
    theme::begin_card("##shortterm", ImVec2(0, std::max(px(150), ImGui::GetContentRegionAvail().y)), true);
    {
        ImGui::PushFont(theme::fonts().ui, 13.0f);
        theme::text_dim("Short-term loudness (3 s)");
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const auto legend = [&](std::uint32_t c, const char* text, bool dashed) {
            ImGui::SameLine(0, px(16));
            const ImVec2 lp = ImGui::GetCursorScreenPos();
            const float ly = lp.y + ImGui::GetFontSize() * 0.55f;
            if (dashed) {
                for (float x = 0; x < px(16); x += px(4)) dl->AddLine(ImVec2(lp.x + x, ly), ImVec2(lp.x + x + px(2), ly), theme::col(c));
            } else {
                dl->AddLine(ImVec2(lp.x, ly), ImVec2(lp.x + px(16), ly), theme::col(c), px(3));
            }
            ImGui::Dummy(ImVec2(px(20), ImGui::GetFontSize()));
            ImGui::SameLine(0, px(2));
            theme::text_dim("%s", text);
        };
        legend(theme::kCoral, "Original", false);
        legend(theme::kCyan, "Polished", false);
        char tgt[32];
        std::snprintf(tgt, sizeof(tgt), "%.0f target", p.loudness.target_lufs);
        legend(theme::kText2, tgt, true);
        ImGui::PopFont();

        const auto* ex = snap.polish_extras.get();
        if (ImPlot::BeginPlot("##stl", ImVec2(-1, -1),
                              ImPlotFlags_NoTitle | ImPlotFlags_NoLegend | ImPlotFlags_NoMenus | ImPlotFlags_NoBoxSelect |
                                  ImPlotFlags_NoMouseText | ImPlotFlags_NoFrame)) {
            ImPlot::SetupAxes(nullptr, nullptr, ImPlotAxisFlags_NoTickLabels | ImPlotAxisFlags_NoTickMarks | ImPlotAxisFlags_NoGridLines,
                              ImPlotAxisFlags_NoTickMarks | ImPlotAxisFlags_NoGridLines);
            ImPlot::PushStyleColor(ImPlotCol_PlotBg, theme::vec(theme::kPanel));
            const double y_lo = std::min(-40.0, p.loudness.target_lufs - 18.0), y_hi = std::max(-6.0, p.loudness.target_lufs + 8.0);
            ImPlot::SetupAxisLimits(ImAxis_Y1, y_lo, y_hi, ImGuiCond_Always);
            const double dur = std::max(1.0, snap.duration);
            ImPlot::SetupAxisLimits(ImAxis_X1, 0.0, dur, ImGuiCond_Always);
            ImPlot::SetupAxisFormat(ImAxis_Y1, "%.0f");
            ImPlot::SetupFinish();
            ImPlot::PopStyleColor();
            if (ex && !ex->times.empty()) {
                ImPlot::PlotLine("orig", ex->times.data(), ex->source_lufs.data(), static_cast<int>(ex->times.size()),
                                 ImPlotSpec(ImPlotProp_LineColor, theme::vec(theme::kCoral), ImPlotProp_LineWeight, px(1.75f)));
                const int n = static_cast<int>(std::min(ex->times.size(), ex->polished_lufs.size()));
                ImPlot::PlotLine("pol", ex->times.data(), ex->polished_lufs.data(), n,
                                 ImPlotSpec(ImPlotProp_LineColor, theme::vec(theme::kCyan), ImPlotProp_LineWeight, px(2.0f)));
            } else {
                const ImVec2 pp = ImPlot::GetPlotPos();
                ImPlot::GetPlotDrawList()->AddText(ImVec2(pp.x + px(10), pp.y + px(8)), theme::col(theme::kText3),
                                                   "Render to compare original and polished loudness over time.");
            }
            ImDrawList* pdl = ImPlot::GetPlotDrawList();
            ImPlot::PushPlotClipRect();
            const float ty = ImPlot::PlotToPixels(0, p.loudness.target_lufs).y;
            const ImVec2 pp = ImPlot::GetPlotPos(), ps = ImPlot::GetPlotSize();
            for (float x = pp.x; x < pp.x + ps.x; x += px(8)) {
                pdl->AddLine(ImVec2(x, ty), ImVec2(x + px(4), ty), theme::col(theme::kText, 0.7f), px(1.25f));
            }
            ImPlot::PopPlotClipRect();
            ImPlot::EndPlot();
        }
    }
    theme::end_card();
}

void App::render_polish_footer(const UiSnapshot& snap) {
    const bool busy = analyzing_ || polishing_;
    ImGui::AlignTextToFramePadding();
    theme::text_dim("Listen");
    ImGui::SameLine();
    const char* labels[] = {"A \xC2\xB7 Original", "B \xC2\xB7 Polished"};
    int ab = playback_source_ == PlaybackSource::Polished ? 1 : 0;
    ImGui::BeginDisabled(!has_audio_);
    if (theme::segmented("##ab", labels, 2, &ab)) {
        playback_source_ = ab == 1 ? PlaybackSource::Polished : PlaybackSource::Original;
        const bool was_playing = playing_;
        stop_playback();
        if (was_playing) start_playback();
    }
    ImGui::EndDisabled();
    theme::tooltip("Switch the playback source; playback continues from the playhead.", "B");
    ImGui::SameLine(0, px(10));
    ImGui::BeginDisabled(snap.polished_sec <= 0.0 || busy);
    if (theme::button("Export polished WAV")) export_polished_wav();
    ImGui::SameLine();
    if (theme::button("Export MP3...", {theme::ButtonKind::Default, nullptr, IconId::Mp3Chapters})) open_mp3_dialog();
    ImGui::EndDisabled();
    if (snap.polished_sec > 0.0) {
        ImGui::SameLine(0, px(12));
        ImGui::AlignTextToFramePadding();
        if (snap.polish_stale) {
            theme::text_colored(theme::kAmber, "Render is stale");
        } else {
            theme::text_mono_colored(theme::kText2, "%.2f s rendered", snap.polished_sec);
        }
    }
}

void App::open_mp3_dialog() {
    if (!has_audio_) {
        return;
    }
    const fs::path src(file_path_);
    if (mp3_.title[0] == '\0') {
        app::copy_to_buffer(mp3_.title, src.stem().string());
    }
    if (mp3_.save_path[0] == '\0') {
        std::error_code ec;
        fs::path out = fs::absolute(src.parent_path() / (src.stem().string() + ".polished.mp3"), ec);
        if (ec) out = src.parent_path() / (src.stem().string() + ".polished.mp3");
        app::copy_to_buffer(mp3_.save_path, out.lexically_normal().make_preferred().string());
    }
    open_mp3_popup_ = true;
}

void App::render_mp3_popup(const UiSnapshot& snap) {
    if (open_mp3_popup_) {
        ImGui::OpenPopup("##export_mp3");
        open_mp3_popup_ = false;
    }
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(ImVec2(vp->WorkPos.x + vp->WorkSize.x * 0.5f, vp->WorkPos.y + vp->WorkSize.y * 0.5f),
                            ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(px(820), 0), ImGuiCond_Appearing);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::PushStyleColor(ImGuiCol_PopupBg, theme::vec(theme::kPanel));
    ImGui::PushStyleColor(ImGuiCol_Border, theme::vec(theme::kLineStrong));
    const bool open = ImGui::BeginPopupModal("##export_mp3", nullptr,
                                             ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoSavedSettings |
                                                 ImGuiWindowFlags_AlwaysAutoResize);
    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar();
    if (!open) {
        return;
    }
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float dw = px(820);
    bool do_export = false;
    bool do_close = false;

    // Header.
    {
        const ImVec2 o = ImGui::GetCursorScreenPos();
        const float h = std::floor(px(36));
        dl->AddLine(ImVec2(o.x, o.y + h), ImVec2(o.x + dw, o.y + h), theme::col(theme::kLine));
        icons::draw(dl, IconId::Mp3Chapters, ImVec2(o.x + px(14), o.y + std::floor((h - px(16)) * 0.5f)), std::floor(px(16)),
                    theme::col(theme::kCyan));
        ImGui::PushFont(theme::fonts().ui_bold, 0.0f);
        const float ty = o.y + std::floor((h - ImGui::GetFontSize()) * 0.5f);
        dl->AddText(ImVec2(o.x + px(38), ty), theme::col(theme::kText), "Export MP3");
        const float tw = ImGui::CalcTextSize("Export MP3").x;
        ImGui::PopFont();
        ImGui::PushFont(theme::fonts().mono, theme::kMonoSmall);
        const std::string from = "from Polished \xC2\xB7 " + fs::path(file_path_).filename().string();
        dl->AddText(ImVec2(o.x + px(46) + tw, ty + px(1)), theme::col(theme::kText2), from.c_str());
        ImGui::PopFont();
        ImGui::SetCursorScreenPos(ImVec2(o.x + dw - px(40), o.y + std::floor((h - ImGui::GetFrameHeight()) * 0.5f)));
        if (theme::glyph_button("##close_mp3", theme::Glyph::Close, "Cancel", "Esc")) do_close = true;
        ImGui::SetCursorScreenPos(ImVec2(o.x, o.y + h + 1));
        ImGui::Dummy(ImVec2(dw, 0));
    }

    ImGui::SetCursorPos(ImVec2(px(16), ImGui::GetCursorPosY() + px(12)));
    ImGui::BeginGroup();
    // Cover art.
    const float cover = std::floor(px(200));
    {
        theme::text_dim("Cover art");
        const ImVec2 cp = ImGui::GetCursorScreenPos();
        for (float x = cp.x; x < cp.x + cover; x += px(6)) {
            dl->AddLine(ImVec2(x, cp.y), ImVec2(std::min(cp.x + cover, x + px(3)), cp.y), theme::col(theme::kLineStrong));
            dl->AddLine(ImVec2(x, cp.y + cover), ImVec2(std::min(cp.x + cover, x + px(3)), cp.y + cover), theme::col(theme::kLineStrong));
        }
        for (float y = cp.y; y < cp.y + cover; y += px(6)) {
            dl->AddLine(ImVec2(cp.x, y), ImVec2(cp.x, std::min(cp.y + cover, y + px(3))), theme::col(theme::kLineStrong));
            dl->AddLine(ImVec2(cp.x + cover, y), ImVec2(cp.x + cover, std::min(cp.y + cover, y + px(3))), theme::col(theme::kLineStrong));
        }
        dl->AddRectFilled(ImVec2(cp.x + 1, cp.y + 1), ImVec2(cp.x + cover - 1, cp.y + cover - 1), theme::col(theme::kGround));
        const float logo = std::floor(px(56));
        icons::draw(dl, IconId::AppLogo, ImVec2(cp.x + (cover - logo) * 0.5f, cp.y + px(46)), logo, IM_COL32_WHITE);
        ImGui::PushFont(theme::fonts().ui, theme::kSmallSize);
        std::string l1 = "Drop JPEG or PNG", l2 = "square, 1400\xE2\x80\x93" "3000 px";
        std::uint32_t c2 = theme::kText2;
        if (mp3_.cover_path[0]) {
            l1 = fs::path(mp3_.cover_path).filename().string();
            std::error_code ec;
            const auto bytes = fs::file_size(mp3_.cover_path, ec);
            char b[64];
            if (ec) {
                std::snprintf(b, sizeof(b), "file not found");
                c2 = theme::kCoral;
            } else {
                std::snprintf(b, sizeof(b), "%.0f KB%s", bytes / 1024.0, bytes > 500 * 1024 ? " \xC2\xB7 over 500 KB" : "");
                if (bytes > 500 * 1024) c2 = theme::kAmber;
            }
            l2 = b;
        }
        ImVec2 ts = ImGui::CalcTextSize(l1.c_str());
        dl->PushClipRect(cp, ImVec2(cp.x + cover, cp.y + cover), true);
        dl->AddText(ImVec2(cp.x + (cover - ts.x) * 0.5f, cp.y + px(116)), theme::col(theme::kText), l1.c_str());
        ts = ImGui::CalcTextSize(l2.c_str());
        dl->AddText(ImVec2(cp.x + (cover - ts.x) * 0.5f, cp.y + px(134)), theme::col(c2), l2.c_str());
        dl->PopClipRect();
        ImGui::PopFont();
        ImGui::Dummy(ImVec2(cover, cover + px(6)));
        if (mp3_.cover_path[0]) {
            const float half = std::floor((cover - ImGui::GetStyle().ItemSpacing.x) * 0.5f);
            if (theme::button("Browse...##cover", {theme::ButtonKind::Default, nullptr, IconId::Count, half})) {
                const auto path = app::open_cover_dialog();
                if (!path.empty()) app::copy_to_buffer(mp3_.cover_path, path);
            }
            ImGui::SameLine();
            if (theme::button("Remove##cover", {theme::ButtonKind::Ghost, nullptr, IconId::Count, half})) mp3_.cover_path[0] = 0;
        } else if (theme::button("Browse...##cover", {theme::ButtonKind::Default, nullptr, IconId::Count, cover})) {
            const auto path = app::open_cover_dialog();
            if (!path.empty()) app::copy_to_buffer(mp3_.cover_path, path);
        }
        theme::tooltip("Some podcast apps reject cover art above 500 KB.");
    }
    ImGui::EndGroup();
    ImGui::SameLine(0, px(16));
    ImGui::BeginGroup();
    {
        const float label_w = px(100);
        const float fields_w = dw - px(16) - cover - px(16) - px(16);
        ImGui::Dummy(ImVec2(fields_w, px(4)));
        const auto field = [&](const char* label, char* buf, std::size_t size, ImGuiInputTextFlags flags = 0,
                               float width = -1.0f) {
            ImGui::PushID(label);
            theme::field_label(label, label_w);
            ImGui::SetNextItemWidth(width > 0 ? width : fields_w - label_w);
            ImGui::InputText("##f", buf, size, flags);
            ImGui::PopID();
        };
        field("Title", mp3_.title, sizeof(mp3_.title));
        field("Artist", mp3_.artist, sizeof(mp3_.artist));
        field("Album", mp3_.album, sizeof(mp3_.album));
        ImGui::PushFont(theme::fonts().mono, theme::kMonoSize);
        field("Year", mp3_.year, sizeof(mp3_.year), ImGuiInputTextFlags_CharsDecimal, px(90));
        ImGui::PopFont();
        theme::field_label("Bitrate", label_w);
        const char* bitrate_labels[] = {"64 kbps", "96 kbps", "128 kbps", "192 kbps"};
        ImGui::SetNextItemWidth(px(140));
        ImGui::Combo("##mp3_bitrate", &mp3_.bitrate_index, bitrate_labels, 4);
        ImGui::SameLine(0, px(10));
        ImGui::AlignTextToFramePadding();
        ImGui::PushFont(theme::fonts().ui, theme::kSmallSize);
        theme::text_dim("CBR \xC2\xB7 mono \xC2\xB7 %s", app::rate_label(snap.audio->sample_rate).c_str());
        ImGui::PopFont();
        theme::field_label("Save to", label_w);
        const float browse_w = px(80);
        ImGui::SetNextItemWidth(fields_w - label_w - browse_w - ImGui::GetStyle().ItemSpacing.x);
        ImGui::PushFont(theme::fonts().mono, theme::kMonoSize);
        ImGui::InputText("##mp3_save", mp3_.save_path, sizeof(mp3_.save_path));
        ImGui::PopFont();
        ImGui::SameLine();
        if (theme::button("Browse##save", {theme::ButtonKind::Default, nullptr, IconId::Count, browse_w})) {
            const auto path = app::save_mp3_dialog(fs::path(mp3_.save_path).filename().string());
            if (!path.empty()) app::copy_to_buffer(mp3_.save_path, path);
        }
    }
    ImGui::EndGroup();

    // Chapters.
    ImGui::SetCursorPosX(px(16));
    ImGui::Dummy(ImVec2(0, px(4)));
    ImGui::SetCursorPosX(px(16));
    const float chapters_h = px(70) + px(30) * static_cast<float>(std::max<std::size_t>(1, std::min<std::size_t>(mp3_.chapters.size(), 8)));
    theme::begin_card("##chapters", ImVec2(dw - px(32), chapters_h), true, theme::kPanel);
    {
        theme::text_bold("Chapters");
        ImGui::SameLine();
        ImGui::PushFont(theme::fonts().ui, theme::kSmallSize);
        ImGui::AlignTextToFramePadding();
        theme::text_dim("ID3 CHAP + CTOC \xC2\xB7 %d chapters", static_cast<int>(mp3_.chapters.size()));
        ImGui::PopFont();
        const float b1 = px(150), b2 = px(140);
        ImGui::SameLine(ImGui::GetContentRegionMax().x - b1 - b2 - ImGui::GetStyle().ItemSpacing.x);
        if (theme::button("Import .json / .txt...", {theme::ButtonKind::Default, nullptr, IconId::Count, b1})) {
            const auto path = app::open_chapters_dialog();
            if (!path.empty()) {
                try {
                    const auto loaded = audio_core::load_chapters(path);
                    mp3_.chapters.clear();
                    for (const auto& ch : loaded) {
                        Mp3Fields::ChapterRow row;
                        app::copy_to_buffer(row.start, theme::timecode(ch.start_sec, false));
                        app::copy_to_buffer(row.title, ch.title);
                        mp3_.chapters.push_back(row);
                    }
                } catch (const std::exception& ex) {
                    set_error(std::string("Chapters: ") + ex.what());
                }
            }
        }
        ImGui::SameLine();
        if (theme::button("+ Add at playhead", {theme::ButtonKind::Default, nullptr, IconId::Count, b2})) {
            Mp3Fields::ChapterRow row;
            app::copy_to_buffer(row.start, theme::timecode(playhead_sec_.load(), false));
            mp3_.chapters.push_back(row);
        }
        ImGui::Dummy(ImVec2(0, px(2)));
        ImGui::BeginChild("##chapter_rows", ImVec2(0, 0), ImGuiChildFlags_None);
        if (mp3_.chapters.empty()) {
            theme::text_dim("No chapters. Import a Podlove JSON / \"HH:MM:SS Title\" file or add one at the playhead.");
        } else if (ImGui::BeginTable("##chap", 4, ImGuiTableFlags_SizingFixedFit)) {
            ImGui::TableSetupColumn("#", ImGuiTableColumnFlags_WidthFixed, px(24));
            ImGui::TableSetupColumn("Start", ImGuiTableColumnFlags_WidthFixed, px(120));
            ImGui::TableSetupColumn("Title", ImGuiTableColumnFlags_WidthStretch);
            ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthFixed, ImGui::GetFrameHeight());
            int remove = -1;
            for (std::size_t i = 0; i < mp3_.chapters.size(); ++i) {
                auto& row = mp3_.chapters[i];
                ImGui::PushID(static_cast<int>(i));
                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                ImGui::AlignTextToFramePadding();
                theme::text_mono_colored(theme::kText2, "%d", static_cast<int>(i + 1));
                ImGui::TableNextColumn();
                ImGui::SetNextItemWidth(-1);
                ImGui::PushFont(theme::fonts().mono, theme::kMonoSize);
                ImGui::InputText("##start", row.start, sizeof(row.start));
                ImGui::PopFont();
                theme::tooltip("mm:ss.mmm or hh:mm:ss.mmm");
                ImGui::TableNextColumn();
                ImGui::SetNextItemWidth(-1);
                ImGui::InputText("##title", row.title, sizeof(row.title));
                ImGui::TableNextColumn();
                if (theme::glyph_button("##rm", theme::Glyph::Close, "Remove chapter")) remove = static_cast<int>(i);
                ImGui::PopID();
            }
            ImGui::EndTable();
            if (remove >= 0) mp3_.chapters.erase(mp3_.chapters.begin() + remove);
        }
        ImGui::EndChild();
    }
    theme::end_card();

    // Footer: the last render's loudness, Cancel / Export.
    ImGui::Dummy(ImVec2(0, px(8)));
    {
        const ImVec2 o = ImGui::GetCursorScreenPos();
        const float h = std::floor(px(52));
        dl->AddLine(ImVec2(o.x, o.y), ImVec2(o.x + dw, o.y), theme::col(theme::kLine));
        ImGui::SetCursorScreenPos(ImVec2(o.x + px(16), o.y + std::floor((h - ImGui::GetFrameHeight()) * 0.5f)));
        const float icon = std::floor(px(15));
        const ImVec2 ip = ImGui::GetCursorScreenPos();
        ImGui::Dummy(ImVec2(icon, ImGui::GetFrameHeight()));
        icons::draw(dl, IconId::LoudnessMeter, ImVec2(ip.x, ip.y + std::floor((ImGui::GetFrameHeight() - icon) * 0.5f)), icon,
                    theme::col(theme::kCyan));
        ImGui::SameLine(0, px(8));
        ImGui::AlignTextToFramePadding();
        if (snap.polish_report) {
            const auto& a = snap.polish_report->loudness_after;
            theme::text_mono("%s LUFS \xC2\xB7 %s dBTP \xC2\xB7 LRA %.1f LU", app::format_lufs(a.integrated_lufs).c_str(),
                             app::format_peak(a.true_peak_dbtp).c_str(), a.loudness_range_lu);
            ImGui::SameLine(0, px(10));
            ImGui::AlignTextToFramePadding();
            ImGui::PushFont(theme::fonts().ui, theme::kSmallSize);
            theme::text_dim(snap.polish_stale ? "from last render (stale)" : "from last render");
            ImGui::PopFont();
        } else {
            theme::text_dim("No polished render yet");
        }
        const float bw = px(120);
        ImGui::SameLine(dw - px(16) - bw * 2 - ImGui::GetStyle().ItemSpacing.x);
        if (theme::button("Cancel", {theme::ButtonKind::Default, "Esc", IconId::Count, bw})) do_close = true;
        ImGui::SameLine();
        ImGui::BeginDisabled(snap.polished_sec <= 0.0 || polishing_);
        if (theme::button("Export", {theme::ButtonKind::Primary, "Enter", IconId::Count, bw})) do_export = true;
        ImGui::EndDisabled();
        ImGui::SetCursorScreenPos(ImVec2(o.x, o.y + h));
        ImGui::Dummy(ImVec2(dw, 0));
    }

    if (!app::text_input_active()) {
        if (ImGui::IsKeyPressed(ImGuiKey_Escape)) do_close = true;
        if ((ImGui::IsKeyPressed(ImGuiKey_Enter) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter)) && snap.polished_sec > 0.0 &&
            !polishing_) {
            do_export = true;
        }
    }
    if (do_export) {
        ImGui::CloseCurrentPopup();
        export_polished_mp3();
    } else if (do_close) {
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
}
