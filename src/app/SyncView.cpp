// Sync workspace: double-ender alignment. Pick a reference (usually the call
// recording) and one or more locally recorded tracks, estimate offset + clock
// drift on a worker thread (audio_core::estimate_sync, like the CLI's sync
// command), inspect the lanes and anchors, export the aligned WAVs.

#include "AppCommon.hpp"

#include <imgui.h>
#include <imgui_internal.h>
#include <implot.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>

namespace fs = std::filesystem;
using theme::px;

namespace {

std::shared_ptr<const WavePeaks> peaks_for(const std::shared_ptr<const audio_core::AudioData>& a) {
    return WavePeaks::build(std::shared_ptr<const std::vector<float>>(a, &a->samples), a->sample_rate);
}

}  // namespace

void App::set_sync_reference(const std::string& path) {
    if (syncing_) return;
    try {
        auto a = std::make_shared<const audio_core::AudioData>(audio_core::AudioFile::load(path));
        auto pk = peaks_for(a);
        std::lock_guard<std::mutex> lock(data_mutex_);
        sync_ref_path_ = path;
        sync_ref_ = std::move(a);
        sync_ref_peaks_ = std::move(pk);
        for (auto& t : sync_tracks_) {
            t.has_result = false;
            t.error.clear();
        }
        sync_view_start_ = 0.0;
        sync_view_end_ = std::min(30.0, static_cast<double>(sync_ref_->samples.size()) / sync_ref_->sample_rate);
    } catch (const std::exception& ex) {
        set_error(std::string("Could not open reference: ") + ex.what());
    }
}

void App::add_sync_track(const std::string& path) {
    if (syncing_) return;
    try {
        SyncTrack t;
        t.path = path;
        t.audio = std::make_shared<const audio_core::AudioData>(audio_core::AudioFile::load(path));
        t.peaks = peaks_for(t.audio);
        std::lock_guard<std::mutex> lock(data_mutex_);
        sync_tracks_.push_back(std::move(t));
        sync_selected_ = static_cast<int>(sync_tracks_.size()) - 1;
    } catch (const std::exception& ex) {
        set_error(std::string("Could not open track: ") + ex.what());
    }
}

void App::run_sync() {
    if (syncing_ || !sync_ref_ || sync_tracks_.empty()) {
        return;
    }
    if (sync_thread_.joinable()) {
        sync_thread_.join();
    }
    std::shared_ptr<const audio_core::AudioData> ref;
    std::vector<std::shared_ptr<const audio_core::AudioData>> tracks;
    {
        std::lock_guard<std::mutex> lock(data_mutex_);
        ref = sync_ref_;
        for (const auto& t : sync_tracks_) tracks.push_back(t.audio);
        status_error_.clear();
    }
    audio_core::SyncConfig cfg = sync_cfg_;
    if (sync_auto_hop_) {
        // Same rule as the CLI: short files still get enough measurement
        // points for a drift fit.
        const double ref_sec = static_cast<double>(ref->samples.size()) / ref->sample_rate;
        cfg.hop_sec = std::clamp(ref_sec / 20.0, cfg.window_sec, 30.0);
    }
    sync_task_ = "Analyzing sync";
    syncing_ = true;
    sync_thread_ = std::thread([this, ref, tracks, cfg]() {
        for (std::size_t i = 0; i < tracks.size(); ++i) {
            audio_core::SyncResult r;
            std::string error;
            try {
                const auto& track = *tracks[i];
                if (track.sample_rate == ref->sample_rate) {
                    r = audio_core::estimate_sync(ref->samples, track.samples, ref->sample_rate, cfg);
                } else {
                    const auto at_ref_rate = audio_core::resample_to(track.samples, track.sample_rate, ref->sample_rate);
                    r = audio_core::estimate_sync(ref->samples, at_ref_rate, ref->sample_rate, cfg);
                }
            } catch (const std::exception& ex) {
                error = ex.what();
            }
            std::lock_guard<std::mutex> lock(data_mutex_);
            // Tracks cannot be added or removed while syncing_, so i is stable.
            if (i < sync_tracks_.size() && sync_tracks_[i].audio == tracks[i]) {
                sync_tracks_[i].result = std::move(r);
                sync_tracks_[i].has_result = error.empty();
                sync_tracks_[i].error = error;
            }
        }
        {
            std::lock_guard<std::mutex> lock(data_mutex_);
            int aligned = 0;
            for (const auto& t : sync_tracks_) aligned += t.has_result ? 1 : 0;
            status_message_ = "Sync: " + std::to_string(aligned) + " of " + std::to_string(sync_tracks_.size()) +
                              " track(s) aligned";
        }
        syncing_ = false;
    });
}

void App::export_synced() {
    if (syncing_ || !sync_ref_) {
        return;
    }
    std::shared_ptr<const audio_core::AudioData> ref;
    std::vector<SyncTrack> tracks;
    {
        std::lock_guard<std::mutex> lock(data_mutex_);
        ref = sync_ref_;
        tracks = sync_tracks_;
    }
    const fs::path ref_path(sync_ref_path_);
    std::string dir = app::pick_folder_dialog("Folder for the synced WAVs");
    if (dir.empty()) {
        return;
    }
    if (sync_thread_.joinable()) {
        sync_thread_.join();
    }
    sync_task_ = "Writing synced WAVs";
    syncing_ = true;
    sync_thread_ = std::thread([this, ref, tracks, dir, ref_path]() {
        int written = 0;
        std::string error;
        nlohmann::json report{{"reference", ref_path.string()},
                              {"sample_rate", ref->sample_rate},
                              {"duration_sec", static_cast<double>(ref->samples.size()) / ref->sample_rate},
                              {"tracks", nlohmann::json::array()}};
        for (const auto& t : tracks) {
            if (!t.has_result) continue;
            const fs::path out = fs::path(dir) / (fs::path(t.path).stem().string() + ".synced.wav");
            try {
                std::error_code ec;
                if (fs::weakly_canonical(out, ec) == fs::weakly_canonical(fs::path(t.path), ec)) {
                    throw std::runtime_error("refusing to overwrite the source file");
                }
                fs::create_directories(dir);
                // Render from the original-rate track so audio is interpolated once.
                const auto aligned =
                    audio_core::apply_sync(t.audio->samples, t.audio->sample_rate, t.result, ref->samples.size(), ref->sample_rate);
                audio_core::AudioFile::save_mono(out.string(), aligned, ref->sample_rate);
                ++written;
                nlohmann::json anchors = nlohmann::json::array();
                for (const auto& an : t.result.anchors) {
                    anchors.push_back({{"ref_sec", an.ref_sec},
                                       {"offset_sec", an.offset_sec},
                                       {"confidence", an.confidence},
                                       {"used", an.used}});
                }
                report["tracks"].push_back({{"input", t.path},
                                            {"output", out.string()},
                                            {"offset_sec", t.result.offset_sec},
                                            {"drift_ppm", t.result.drift_ppm},
                                            {"coarse_offset_sec", t.result.coarse_offset_sec},
                                            {"residual_ms", t.result.residual_ms},
                                            {"anchors_used", t.result.anchors_used},
                                            {"reliable", t.result.reliable},
                                            {"anchors", anchors}});
            } catch (const std::exception& ex) {
                error = fs::path(t.path).filename().string() + ": " + ex.what();
            }
        }
        if (written > 0) {
            std::ofstream(fs::path(dir) / "sync-report.json") << report.dump(2);
        }
        {
            std::lock_guard<std::mutex> lock(data_mutex_);
            if (!error.empty()) status_error_ = "Sync export: " + error;
            status_message_ = "Wrote " + std::to_string(written) + " synced WAV(s) to " + dir;
        }
        syncing_ = false;
    });
}

void App::render_sync() {
    std::shared_ptr<const audio_core::AudioData> ref;
    std::shared_ptr<const WavePeaks> ref_peaks;
    std::vector<SyncTrack> tracks;
    {
        std::lock_guard<std::mutex> lock(data_mutex_);
        ref = sync_ref_;
        ref_peaks = sync_ref_peaks_;
        tracks = sync_tracks_;
    }
    sync_selected_ = std::clamp(sync_selected_, 0, std::max(0, static_cast<int>(tracks.size()) - 1));
    const SyncTrack* sel = tracks.empty() ? nullptr : &tracks[static_cast<std::size_t>(sync_selected_)];
    const bool any_result = std::any_of(tracks.begin(), tracks.end(), [](const SyncTrack& t) { return t.has_result; });
    const double ref_dur = ref ? static_cast<double>(ref->samples.size()) / ref->sample_rate : 0.0;

    // Header row.
    {
        const ImVec2 p0 = ImGui::GetCursorScreenPos();
        const float w = ImGui::GetContentRegionAvail().x;
        const float h = ImGui::GetFrameHeight() + px(14);
        ImDrawList* dl = ImGui::GetWindowDrawList();
        dl->AddRectFilled(p0, ImVec2(p0.x + w, p0.y + h), theme::col(theme::kPanel));
        dl->AddLine(ImVec2(p0.x, p0.y + h - 1), ImVec2(p0.x + w, p0.y + h - 1), theme::col(theme::kLine));
        ImGui::SetCursorScreenPos(ImVec2(p0.x + px(10), p0.y + px(7)));
        ImGui::BeginDisabled(syncing_);
        if (theme::button("Set reference...")) {
            const auto path = app::open_audio_dialog("Reference (call / backup recording)");
            if (!path.empty()) set_sync_reference(path);
        }
        theme::tooltip("The recording that contains everyone, usually the call recording.");
        ImGui::SameLine();
        if (theme::button("Add track...", {theme::ButtonKind::Default, nullptr, IconId::Multitrack})) {
            const auto path = app::open_audio_dialog("Add a locally recorded track");
            if (!path.empty()) add_sync_track(path);
        }
        theme::tooltip("A guest's local recording to align to the reference.");
        ImGui::SameLine();
        ImGui::BeginDisabled(!ref || tracks.empty());
        if (theme::button("Analyze sync", {any_result ? theme::ButtonKind::Default : theme::ButtonKind::Primary, nullptr,
                                           IconId::DoubleEnderSync})) {
            run_sync();
        }
        ImGui::EndDisabled();
        ImGui::EndDisabled();
        theme::tooltip("Cross-correlate anchors along the file and fit offset + clock drift (background thread).");
        theme::toolbar_separator();
        ImGui::AlignTextToFramePadding();
        theme::text_dim("Show");
        ImGui::SameLine();
        const char* shows[] = {"As recorded", "Synced", "Both"};
        theme::segmented("##sync_show", shows, 3, &sync_show_);

        const float export_w = px(180);
        ImGui::SameLine(std::max(ImGui::GetCursorPosX() + px(10), ImGui::GetContentRegionMax().x - export_w - px(10)));
        ImGui::BeginDisabled(!any_result || syncing_);
        if (theme::button("Export synced WAVs", {theme::ButtonKind::Primary, nullptr, IconId::Count, export_w})) {
            export_synced();
        }
        ImGui::EndDisabled();
        theme::tooltip("Resample each track by its drift and shift it by its offset onto the reference timeline: "
                       "<track>.synced.wav + sync-report.json.");
        ImGui::SetCursorScreenPos(ImVec2(p0.x, p0.y + h));
        ImGui::Dummy(ImVec2(0, 0));
    }

    const float panel_w = std::floor(px(310));
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    const ImVec2 avail = ImGui::GetContentRegionAvail();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(origin, ImVec2(origin.x + panel_w, origin.y + avail.y), theme::col(theme::kPanel));
    dl->AddLine(ImVec2(origin.x + panel_w, origin.y), ImVec2(origin.x + panel_w, origin.y + avail.y), theme::col(theme::kLine));

    // ---- Left: tracks, readout, settings --------------------------------
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(px(10), px(10)));
    ImGui::BeginChild("##sync_left", ImVec2(panel_w, avail.y), ImGuiChildFlags_AlwaysUseWindowPadding);
    ImGui::PopStyleVar();
    theme::section_title("Tracks");
    ImGui::Dummy(ImVec2(0, px(2)));
    const auto track_card = [&](const char* id, const char* name, const std::string& path,
                                const std::shared_ptr<const audio_core::AudioData>& a, const char* badge,
                                theme::BadgeKind kind, bool selected, bool removable) -> int {
        int action = 0;  // 1 = clicked, 2 = remove
        ImGui::PushID(id);
        const ImVec2 p = ImGui::GetCursorScreenPos();
        const float w = ImGui::GetContentRegionAvail().x;
        const float h = std::floor(px(52));
        if (ImGui::InvisibleButton("##card", ImVec2(w, h))) action = 1;
        const bool hovered = ImGui::IsItemHovered();
        ImDrawList* cdl = ImGui::GetWindowDrawList();
        cdl->AddRectFilled(p, ImVec2(p.x + w, p.y + h), theme::col(selected || hovered ? theme::kHover : theme::kField), px(3));
        cdl->AddRect(p, ImVec2(p.x + w, p.y + h), theme::col(selected ? theme::kCyan : theme::kLine), px(3));
        ImGui::PushFont(theme::fonts().ui_bold, 0.0f);
        cdl->AddText(ImVec2(p.x + px(10), p.y + px(8)), theme::col(theme::kText), name);
        ImGui::PopFont();
        char info[256];
        std::snprintf(info, sizeof(info), "%s \xC2\xB7 %s", fs::path(path).filename().string().c_str(),
                      a ? app::rate_label(a->sample_rate).c_str() : "--");
        ImGui::PushFont(theme::fonts().mono, theme::kMonoSmall);
        cdl->PushClipRect(p, ImVec2(p.x + w - px(30), p.y + h), true);
        cdl->AddText(ImVec2(p.x + px(10), p.y + px(28)), theme::col(theme::kText2), info);
        cdl->PopClipRect();
        ImGui::PopFont();
        const ImVec2 bs = theme::badge_size(badge);
        theme::draw_badge(cdl, ImVec2(p.x + w - bs.x - px(8) - (removable ? px(22) : 0.0f), p.y + px(7)), badge, kind);
        if (removable) {
            ImGui::SetCursorScreenPos(ImVec2(p.x + w - px(26), p.y + px(4)));
            ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(px(2), px(2)));
            if (ImGui::InvisibleButton("##rm", ImVec2(px(20), px(20)))) action = 2;
            theme::draw_glyph(cdl, theme::Glyph::Close, ImVec2(p.x + w - px(16), p.y + px(14)), px(9),
                              theme::col(ImGui::IsItemHovered() ? theme::kCoral : theme::kText3));
            theme::tooltip("Remove track");
            ImGui::PopStyleVar();
            ImGui::SetCursorScreenPos(ImVec2(p.x, p.y + h));
        }
        ImGui::Dummy(ImVec2(0, px(2)));
        ImGui::PopID();
        return action;
    };
    if (ref) {
        track_card("ref", "Reference", sync_ref_path_, ref, "Reference", theme::BadgeKind::Info, false, false);
    } else {
        theme::text_dim("1  Set the reference (call recording).");
        if (has_audio_ && theme::button("Use the open file", {theme::ButtonKind::Ghost})) set_sync_reference(file_path_);
    }
    int remove = -1;
    for (int i = 0; i < static_cast<int>(tracks.size()); ++i) {
        const auto& t = tracks[static_cast<std::size_t>(i)];
        const char* badge = !t.error.empty()      ? "Error"
                            : !t.has_result        ? "Pending"
                            : t.result.reliable    ? "Synced"
                                                   : "Low confidence";
        const auto kind = !t.error.empty()     ? theme::BadgeKind::Rejected
                          : !t.has_result       ? theme::BadgeKind::Neutral
                          : t.result.reliable   ? theme::BadgeKind::Accepted
                                                : theme::BadgeKind::Warn;
        char id[16], name[32];
        std::snprintf(id, sizeof(id), "t%d", i);
        std::snprintf(name, sizeof(name), "Track %d", i + 1);
        const int action = track_card(id, name, t.path, t.audio, badge, kind, i == sync_selected_, !syncing_);
        if (action == 1) sync_selected_ = i;
        if (action == 2) remove = i;
    }
    if (remove >= 0 && !syncing_) {
        std::lock_guard<std::mutex> lock(data_mutex_);
        if (remove < static_cast<int>(sync_tracks_.size())) sync_tracks_.erase(sync_tracks_.begin() + remove);
    }
    if (tracks.empty()) {
        theme::text_dim("2  Add each guest's local recording.");
    }

    ImGui::Dummy(ImVec2(0, px(6)));
    theme::begin_card("##readout", ImVec2(0, px(254)), true);
    if (sel && sel->has_result) {
        const auto& r = sel->result;
        const auto big = [&](const char* label, const char* value, const char* unit, std::uint32_t color) {
            theme::text_dim("%s", label);
            ImGui::PushFont(theme::fonts().mono, 26.0f);
            ImGui::PushStyleColor(ImGuiCol_Text, theme::vec(color));
            ImGui::TextUnformatted(value);
            ImGui::PopStyleColor();
            ImGui::PopFont();
            ImGui::SameLine(0, px(8));
            ImGui::SetCursorPosY(ImGui::GetCursorPosY() + px(10));
            theme::text_mono_colored(theme::kText2, "%s", unit);
        };
        char v[32];
        std::snprintf(v, sizeof(v), "%+.4f", r.offset_sec);
        big("Offset", v, "s", theme::kText);
        std::snprintf(v, sizeof(v), "%+.1f", r.drift_ppm);
        big("Clock drift", v, "ppm", theme::kText);
        theme::text_mono_colored(theme::kText2, "= %+.0f ms over %.0f min", r.drift_ppm * 1e-6 * ref_dur * 1000.0,
                                 ref_dur / 60.0);
        std::snprintf(v, sizeof(v), "%.2f", r.residual_ms);
        big("Residual after fit", v, "ms", r.reliable ? theme::kCyan : theme::kAmber);
        int rejected = 0;
        for (const auto& a : r.anchors) rejected += a.used ? 0 : 1;
        ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x);
        ImGui::PushFont(theme::fonts().ui, theme::kSmallSize);
        theme::text_dim("%d of %d anchors used; %d low-confidence or outlier anchors excluded.%s", r.anchors_used,
                        static_cast<int>(r.anchors.size()), rejected,
                        r.reliable ? "" : " Check that this track is audible in the reference.");
        ImGui::PopFont();
        ImGui::PopTextWrapPos();
    } else if (sel && !sel->error.empty()) {
        theme::text_colored(theme::kCoral, "Sync failed");
        ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x);
        theme::text_dim("%s", sel->error.c_str());
        ImGui::PopTextWrapPos();
    } else {
        theme::text_bold("Offset \xC2\xB7 drift \xC2\xB7 residual");
        ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x);
        theme::text_dim(syncing_ ? "Analyzing..." : "Run Analyze sync to estimate where each track lines up "
                                                    "against the reference, including clock drift.");
        ImGui::PopTextWrapPos();
    }
    theme::end_card();

    ImGui::Dummy(ImVec2(0, px(6)));
    theme::begin_card("##sync_settings", ImVec2(0, 0), true);
    theme::text_bold("Settings");
    ImGui::BeginDisabled(syncing_);
    const float label_w = px(130);
    const auto num = [&](const char* label, double* v, double lo, double hi, const char* fmt) {
        ImGui::PushID(label);
        theme::field_label(label, label_w);
        ImGui::SetNextItemWidth(-1);
        ImGui::PushFont(theme::fonts().mono, theme::kMonoSize);
        if (ImGui::InputDouble("##v", v, 0.0, 0.0, fmt)) *v = std::clamp(*v, lo, hi);
        ImGui::PopFont();
        ImGui::PopID();
    };
    num("Search range (s)", &sync_cfg_.max_offset_sec, 1.0, 600.0, "\xC2\xB1%.0f");
    theme::tooltip("Largest start offset searched in either direction.");
    num("Window (s)", &sync_cfg_.window_sec, 1.0, 20.0, "%.1f");
    ImGui::Checkbox("Auto anchor spacing", &sync_auto_hop_);
    theme::tooltip("Like the CLI: length / 20, between the window and 30 s.");
    if (!sync_auto_hop_) num("Anchor spacing (s)", &sync_cfg_.hop_sec, 2.0, 600.0, "%.0f");
    num("Min confidence", &sync_cfg_.min_confidence, 1.0, 50.0, "%.1f");
    theme::tooltip("GCC-PHAT peak-to-mean ratio an anchor needs to be used.");
    ImGui::Checkbox("Correct drift (resample track)", &sync_cfg_.estimate_drift);
    ImGui::EndDisabled();
    theme::end_card();
    ImGui::EndChild();

    // ---- Right: lanes + anchors -----------------------------------------
    ImGui::SetCursorScreenPos(ImVec2(origin.x + panel_w + 1, origin.y));
    ImGui::BeginChild("##sync_right", ImVec2(avail.x - panel_w - 1, avail.y), ImGuiChildFlags_None,
                      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    ImDrawList* rdl = ImGui::GetWindowDrawList();
    const ImVec2 ro = ImGui::GetCursorScreenPos();
    const float rw = ImGui::GetContentRegionAvail().x;
    const float rh = ImGui::GetContentRegionAvail().y;
    if (!ref) {
        const float icon = std::floor(px(64));
        const ImVec2 c(ro.x + rw * 0.5f, ro.y + rh * 0.4f);
        icons::draw(rdl, IconId::DoubleEnderSync, ImVec2(c.x - icon * 0.5f, c.y - icon - px(12)), icon,
                    theme::col(theme::kCyan));
        ImGui::PushFont(theme::fonts().display, 22.0f);
        const char* t = "Double-ender sync";
        const ImVec2 ts = ImGui::CalcTextSize(t);
        rdl->AddText(ImVec2(c.x - ts.x * 0.5f, c.y), theme::col(theme::kText), t);
        ImGui::PopFont();
        const char* t2 = "Set a reference, add each guest's local track, then Analyze sync.";
        const ImVec2 ts2 = ImGui::CalcTextSize(t2);
        rdl->AddText(ImVec2(c.x - ts2.x * 0.5f, c.y + px(34)), theme::col(theme::kText2), t2);
        ImGui::EndChild();
        return;
    }

    const float gutter = std::floor(px(92));
    const float x0 = ro.x + gutter, x1 = ro.x + rw;
    const float plot_w = x1 - x0;
    sync_view_end_ = std::min(sync_view_end_, std::max(ref_dur, 0.5));
    sync_view_start_ = std::clamp(sync_view_start_, 0.0, std::max(0.0, sync_view_end_ - 0.01));
    const double t0 = sync_view_start_, t1 = sync_view_end_;
    const auto to_x = [&](double t) { return static_cast<float>(x0 + (t - t0) / (t1 - t0) * plot_w); };
    float y = ro.y;
    const float ruler_h = std::floor(px(22));
    {
        double step = (t1 - t0) / std::max(1.0, static_cast<double>(plot_w / px(110)));
        const double mag = std::pow(10.0, std::floor(std::log10(step)));
        const double n = step / mag;
        step = (n < 1.5 ? 1.0 : n < 3.5 ? 2.0 : n < 7.5 ? 5.0 : 10.0) * mag;
        ImGui::PushFont(theme::fonts().mono, theme::kMonoSmall);
        for (double t = std::ceil(t0 / step) * step; t <= t1 + 1e-9; t += step) {
            const std::string label = theme::timecode(t, false).substr(0, step < 1.0 ? 9 : 5);
            const float lw = ImGui::CalcTextSize(label.c_str()).x;
            rdl->AddText(ImVec2(std::clamp(to_x(t) - lw * 0.5f, x0 + px(2), x1 - lw - px(4)), y + px(4)),
                         theme::col(theme::kText2), label.c_str());
        }
        ImGui::PopFont();
        y += ruler_h;
        rdl->AddLine(ImVec2(ro.x, y), ImVec2(x1, y), theme::col(theme::kLine));
    }
    const float lanes_top = y;
    const float lane_h = std::floor(std::min(px(86), (rh - ruler_h) * 0.18f));
    const auto lane = [&](const char* name, const char* sub, std::uint32_t sub_col, const WavePeaks* pk, std::uint32_t wave_col,
                          double offset, double rate, const char* note) {
        ImGui::PushFont(theme::fonts().ui_bold, theme::kSmallSize);
        rdl->AddText(ImVec2(ro.x + px(8), y + px(10)), theme::col(theme::kText), name);
        ImGui::PopFont();
        ImGui::PushFont(theme::fonts().ui, 12.0f);
        rdl->AddText(ImVec2(ro.x + px(8), y + px(27)), theme::col(sub_col), sub);
        ImGui::PopFont();
        if (pk) {
            rdl->PushClipRect(ImVec2(x0, y), ImVec2(x1, y + lane_h), true);
            pk->draw(rdl, t0, t1, x0, x1, y + px(8), y + lane_h - px(8), theme::col(wave_col, 0.9f), 1.0f, offset, rate);
            rdl->PopClipRect();
        }
        if (note) {
            ImGui::PushFont(theme::fonts().mono, theme::kMonoSmall);
            const ImVec2 ns = ImGui::CalcTextSize(note);
            rdl->AddRectFilled(ImVec2(x0 + px(4), y + px(6)), ImVec2(x0 + px(12) + ns.x, y + px(8) + ns.y),
                               theme::col(theme::kGround, 0.8f), px(2));
            rdl->AddText(ImVec2(x0 + px(8), y + px(7)), theme::col(theme::kCoral), note);
            ImGui::PopFont();
        }
        y += lane_h;
        rdl->AddLine(ImVec2(ro.x, y), ImVec2(x1, y), theme::col(theme::kLine));
    };
    lane("Reference", fs::path(sync_ref_path_).stem().string().c_str(), theme::kText2, ref_peaks.get(), theme::kWave, 0.0,
         1.0, nullptr);
    if (sel) {
        char note[64] = "";
        const bool has = sel->has_result;
        if (has) {
            std::snprintf(note, sizeof(note), "%+.4f s %s", sel->result.offset_sec, sel->result.offset_sec >= 0 ? "late" : "early");
        }
        const std::string name = fs::path(sel->path).stem().string();
        if (sync_show_ == 0 || sync_show_ == 2 || !has) {
            lane(name.c_str(), "as recorded", theme::kCoral, sel->peaks.get(), theme::kCoral, 0.0, 1.0, has ? note : nullptr);
        }
        if (has && (sync_show_ == 1 || sync_show_ == 2)) {
            lane(name.c_str(), "synced", theme::kCyan, sel->peaks.get(), theme::kCyan, sel->result.offset_sec,
                 1.0 + sel->result.drift_ppm * 1e-6, nullptr);
        }
    }
    // Pan (drag) / zoom (wheel) over the lanes.
    {
        ImGui::SetCursorScreenPos(ImVec2(x0, ro.y));
        ImGui::InvisibleButton("##sync_nav", ImVec2(plot_w, std::max(1.0f, y - ro.y)));
        const double dur = std::max(ref_dur, 0.5);
        if (ImGui::IsItemActive() && ImGui::IsMouseDragging(ImGuiMouseButton_Left, 1.0f)) {
            const double dt = -ImGui::GetIO().MouseDelta.x / plot_w * (t1 - t0);
            const double span = t1 - t0;
            sync_view_start_ = std::clamp(sync_view_start_ + dt, 0.0, std::max(0.0, dur - span));
            sync_view_end_ = sync_view_start_ + span;
        }
        if (ImGui::IsItemHovered()) {
            const float wheel = ImGui::GetIO().MouseWheel;
            if (wheel != 0.0f) {
                const double mt = t0 + (ImGui::GetIO().MousePos.x - x0) / plot_w * (t1 - t0);
                const double span = std::clamp((t1 - t0) * (wheel > 0 ? 0.8 : 1.25), 0.5, dur);
                const double frac = (mt - t0) / (t1 - t0);
                sync_view_start_ = std::clamp(mt - frac * span, 0.0, std::max(0.0, dur - span));
                sync_view_end_ = sync_view_start_ + span;
            }
            ImGui::SetTooltip("Drag to pan \xC2\xB7 wheel to zoom");
        }
    }
    (void)lanes_top;

    // Anchor plot.
    ImGui::SetCursorScreenPos(ImVec2(ro.x + px(12), y + px(12)));
    theme::begin_card("##anchors", ImVec2(rw - px(24), std::max(px(160), ro.y + rh - y - px(24))), true);
    {
        const bool has = sel && sel->has_result;
        theme::text_bold("Anchor offsets across the recording");
        ImDrawList* cdl = ImGui::GetWindowDrawList();
        const auto legend_dot = [&](std::uint32_t c, const char* text) {
            ImGui::SameLine(0, px(16));
            const ImVec2 lp = ImGui::GetCursorScreenPos();
            cdl->AddCircleFilled(ImVec2(lp.x + px(5), lp.y + ImGui::GetFontSize() * 0.55f), px(4.5f), theme::col(c));
            ImGui::Dummy(ImVec2(px(12), ImGui::GetFontSize()));
            ImGui::SameLine(0, px(4));
            ImGui::PushFont(theme::fonts().ui, theme::kSmallSize);
            theme::text_dim("%s", text);
            ImGui::PopFont();
        };
        legend_dot(theme::kCyan, "anchor (size = confidence)");
        legend_dot(theme::kAmber, "excluded from the fit");
        if (has) {
            ImGui::SameLine(0, px(16));
            const ImVec2 lp = ImGui::GetCursorScreenPos();
            cdl->AddLine(ImVec2(lp.x, lp.y + ImGui::GetFontSize() * 0.55f), ImVec2(lp.x + px(16), lp.y + ImGui::GetFontSize() * 0.55f),
                         theme::col(theme::kText), px(2));
            ImGui::Dummy(ImVec2(px(20), ImGui::GetFontSize()));
            ImGui::SameLine(0, px(4));
            ImGui::PushFont(theme::fonts().ui, theme::kSmallSize);
            theme::text_dim("fit: %+.4f s %+.1f ppm \xC2\xB7 t", sel->result.offset_sec, sel->result.drift_ppm);
            ImGui::PopFont();
        }
        const bool minutes = ref_dur > 180.0;
        const double xs = minutes ? 1.0 / 60.0 : 1.0;
        // Y range: every anchor and the fit line, padded so the extreme dots
        // stay clear of the plot edges.
        double y_lo = 0.0, y_hi = 0.0;
        if (has) {
            const auto& r = sel->result;
            y_lo = y_hi = r.offset_sec * 1000.0;
            const double y_end = (r.offset_sec + r.drift_ppm * 1e-6 * ref_dur) * 1000.0;
            y_lo = std::min(y_lo, y_end);
            y_hi = std::max(y_hi, y_end);
            for (const auto& a : r.anchors) {
                y_lo = std::min(y_lo, a.offset_sec * 1000.0);
                y_hi = std::max(y_hi, a.offset_sec * 1000.0);
            }
        }
        const double y_pad = std::max(1.0, (y_hi - y_lo) * 0.15);
        const bool plot_open = ImPlot::BeginPlot("##anchor_plot", ImVec2(-1, -1),
                              ImPlotFlags_NoTitle | ImPlotFlags_NoLegend | ImPlotFlags_NoMenus | ImPlotFlags_NoBoxSelect |
                                  ImPlotFlags_NoFrame);
        if (plot_open) {
            ImPlot::PushStyleColor(ImPlotCol_PlotBg, theme::vec(theme::kPanel));
            ImPlot::SetupAxes(minutes ? "min" : "s", "ms", ImPlotAxisFlags_NoLabel, ImPlotAxisFlags_NoLabel);
            ImPlot::SetupAxisLimits(ImAxis_Y1, y_lo - y_pad, y_hi + y_pad, ImGuiCond_Always);
            ImPlot::SetupAxisLimits(ImAxis_X1, 0.0, std::max(ref_dur * xs, 1e-3), ImGuiCond_Always);
            ImPlot::SetupAxisFormat(ImAxis_Y1, "%.1f ms");
            ImPlot::SetupAxisFormat(ImAxis_X1, minutes ? "%g min" : "%g s");
            ImPlot::SetupFinish();
            ImPlot::PopStyleColor();
            if (has) {
                const auto& r = sel->result;
                // Fit line: tau(t) - t = offset + drift * t.
                const double fx[2] = {0.0, ref_dur * xs};
                const double fy[2] = {r.offset_sec * 1000.0, (r.offset_sec + r.drift_ppm * 1e-6 * ref_dur) * 1000.0};
                ImPlot::PlotLine("fit", fx, fy, 2, ImPlotSpec(ImPlotProp_LineColor, theme::vec(theme::kText), ImPlotProp_LineWeight, px(1.5f)));
                // Anchors: size by confidence (custom draw so each dot has its own radius).
                ImDrawList* pdl = ImPlot::GetPlotDrawList();
                ImPlot::PushPlotClipRect();
                double max_conf = 1.0;
                for (const auto& a : r.anchors) max_conf = std::max(max_conf, a.confidence);
                for (const auto& a : r.anchors) {
                    const ImVec2 pp = ImPlot::PlotToPixels(a.ref_sec * xs, a.offset_sec * 1000.0);
                    const float rad = px(3.0f) + px(4.0f) * static_cast<float>(std::sqrt(a.confidence / max_conf));
                    pdl->AddCircleFilled(pp, rad, theme::col(a.used ? theme::kCyan : theme::kAmber, a.used ? 1.0f : 0.8f));
                }
                ImPlot::PopPlotClipRect();
            } else {
                const ImVec2 pp = ImPlot::GetPlotPos();
                ImPlot::GetPlotDrawList()->AddText(ImVec2(pp.x + px(10), pp.y + px(8)), theme::col(theme::kText3),
                                                   sel ? "Analyze sync to measure anchors." : "Add a track to align.");
            }
            ImPlot::EndPlot();
        }
    }
    theme::end_card();
    ImGui::EndChild();
}
