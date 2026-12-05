// Transcript workspace. The GUI does not transcribe (whisper runs in the CLI);
// it loads <name>.transcript.json, shows the words on the timeline and as
// text with fillers / repeats highlighted, turns them into review markers via
// audio_core::detect_fillers and exports SRT / VTT captions.

#include "AppCommon.hpp"

#include <imgui.h>
#include <imgui_internal.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <map>

namespace fs = std::filesystem;
using theme::px;
using audio_core::ReviewDecision;

namespace {

bool is_repeat(const audio_core::FillerHit& h) { return h.type == audio_core::MarkerType::Repeat; }

std::string lower(std::string s) {
    for (auto& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

void dashed_hline(ImDrawList* dl, float x0, float x1, float y, ImU32 col, float dash, float thickness) {
    for (float x = x0; x < x1; x += dash * 2) {
        dl->AddLine(ImVec2(x, y), ImVec2(std::min(x1, x + dash), y), col, thickness);
    }
}

}  // namespace

// ---------------------------------------------------------------------------
// Loading

bool App::load_transcript(const std::string& path, bool quiet) {
    try {
        auto t = std::make_shared<audio_core::Transcript>(audio_core::load_transcript_json(path));
        transcript_ = std::move(t);
        transcript_path_ = path;
        transcript_error_.clear();
        rebuild_filler_hits();
        selected_hit_ = -1;
        selected_filler_group_ = -1;
        if (!quiet) {
            set_status("Loaded " + fs::path(path).filename().string());
        }
        return true;
    } catch (const std::exception& ex) {
        if (!quiet) {
            transcript_error_ = ex.what();
            set_error(std::string("Transcript: ") + ex.what());
        }
        return false;
    }
}

void App::autodetect_transcript(const std::string& extra_dir) {
    transcript_.reset();
    transcript_path_.clear();
    transcript_error_.clear();
    words_.clear();
    filler_hits_.clear();
    selected_hit_ = -1;
    if (file_path_.empty()) {
        return;
    }
    const fs::path src(file_path_);
    const std::string name = src.stem().string() + ".transcript.json";
    // Next to the audio, in the CLI's default output folder, or next to the
    // session file that was loaded.
    std::vector<fs::path> candidates = {src.parent_path() / name, src.parent_path() / "audio-tool-out" / name};
    if (!extra_dir.empty()) {
        candidates.insert(candidates.begin(), fs::path(extra_dir) / name);
    }
    for (const auto& c : candidates) {
        std::error_code ec;
        if (fs::exists(c, ec) && load_transcript(c.string(), true)) {
            set_status("Transcript found: " + c.filename().string());
            return;
        }
    }
}

void App::rebuild_filler_hits() {
    words_.clear();
    filler_hits_.clear();
    if (!transcript_) {
        return;
    }
    filler_hits_ = audio_core::find_fillers(*transcript_, filler_cfg_);
    for (int s = 0; s < static_cast<int>(transcript_->segments.size()); ++s) {
        for (const auto& w : transcript_->segments[static_cast<std::size_t>(s)].words) {
            FlatWord fw;
            fw.text = w.text;
            // Whisper keeps the leading space on words; trim it for display.
            while (!fw.text.empty() && fw.text.front() == ' ') fw.text.erase(fw.text.begin());
            fw.start_sec = w.start_sec;
            fw.end_sec = w.end_sec;
            fw.segment = s;
            words_.push_back(std::move(fw));
        }
    }
    // A word belongs to a hit when it lies inside the hit's word span.
    std::size_t h = 0;
    for (auto& w : words_) {
        while (h < filler_hits_.size() && filler_hits_[h].end_sec < w.start_sec - 1e-6) ++h;
        for (std::size_t k = h; k < filler_hits_.size() && filler_hits_[k].start_sec <= w.end_sec + 1e-6; ++k) {
            const double mid = (w.start_sec + w.end_sec) * 0.5;
            if (mid >= filler_hits_[k].start_sec - 1e-6 && mid <= filler_hits_[k].end_sec + 1e-6) {
                w.hit = static_cast<int>(k);
                break;
            }
        }
    }
}

int App::marker_for_hit(const UiSnapshot& snap, int hit) const {
    if (hit < 0 || hit >= static_cast<int>(filler_hits_.size())) {
        return -1;
    }
    const auto& h = filler_hits_[static_cast<std::size_t>(hit)];
    const auto& all = snap.markers.all();
    int best = -1;
    double best_overlap = 0.0;
    for (int i = 0; i < static_cast<int>(all.size()); ++i) {
        const auto& m = all[static_cast<std::size_t>(i)];
        if (m.type != h.type) continue;
        const double overlap = std::min(m.end_sec, h.end_sec) - std::max(m.start_sec, h.start_sec);
        if (overlap > best_overlap) {
            best_overlap = overlap;
            best = i;
        }
    }
    return best;
}

void App::add_fillers_to_review() {
    if (!transcript_ || !has_audio_) {
        return;
    }
    std::shared_ptr<const audio_core::AudioData> audio;
    {
        std::lock_guard<std::mutex> lock(data_mutex_);
        audio = audio_;
    }
    const auto found = audio_core::detect_fillers(*transcript_, audio->samples, audio->sample_rate, filler_cfg_);
    std::lock_guard<std::mutex> lock(data_mutex_);
    // Replace earlier transcript markers, keeping review decisions on the
    // ones that still match (same type, overlapping).
    const audio_core::Session prior = build_session_snapshot();
    std::vector<audio_core::Marker> merged;
    for (const auto& m : markers_.all()) {
        if (m.type != audio_core::MarkerType::Filler && m.type != audio_core::MarkerType::Repeat) merged.push_back(m);
    }
    merged.insert(merged.end(), found.begin(), found.end());
    markers_ = {};
    markers_.merge(merged);
    markers_.sort_by_time();
    audio_core::Session next = build_session_snapshot();
    for (auto& sm : next.markers) sm.decision = ReviewDecision::Pending;
    audio_core::merge_decisions(next, prior, nullptr);
    review_decisions_.clear();
    for (const auto& sm : next.markers) review_decisions_.push_back(sm.decision);
    selected_marker_ = -1;
    edited_cache_dirty_ = true;
    ++markers_revision_;
    int fillers = 0, repeats = 0;
    for (const auto& m : found) (m.type == audio_core::MarkerType::Repeat ? repeats : fillers)++;
    status_message_ = std::to_string(fillers) + " filler and " + std::to_string(repeats) +
                      " repeat marker(s) added to review";
}

void App::export_captions() {
    if (!transcript_) {
        return;
    }
    const bool vtt = caption_format_ == 1;
    const auto stem = fs::path(file_path_.empty() ? transcript_path_ : file_path_).stem().string();
    const auto path = app::save_caption_dialog(stem + (vtt ? ".vtt" : ".srt"), vtt);
    if (path.empty()) {
        return;
    }
    try {
        if (vtt) {
            audio_core::save_vtt(path, *transcript_, caption_cfg_);
        } else {
            audio_core::save_srt(path, *transcript_, caption_cfg_);
        }
        set_status("Wrote " + fs::path(path).filename().string());
    } catch (const std::exception& ex) {
        set_error(std::string("Captions: ") + ex.what());
    }
}

// ---------------------------------------------------------------------------
// UI

void App::render_transcript(const UiSnapshot& snap) {
    if (!transcript_) {
        render_transcript_empty(snap);
        return;
    }
    const float panel_w = std::floor(px(310));
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    const ImVec2 avail = ImGui::GetContentRegionAvail();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(origin, ImVec2(origin.x + panel_w, origin.y + avail.y), theme::col(theme::kPanel));
    dl->AddLine(ImVec2(origin.x + panel_w, origin.y), ImVec2(origin.x + panel_w, origin.y + avail.y),
                theme::col(theme::kLine));

    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(px(10), px(10)));
    ImGui::BeginChild("##tr_left", ImVec2(panel_w, avail.y), ImGuiChildFlags_AlwaysUseWindowPadding,
                      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    ImGui::PopStyleVar();
    render_filler_panel(snap);
    ImGui::EndChild();

    ImGui::SetCursorScreenPos(ImVec2(origin.x + panel_w + 1, origin.y));
    ImGui::BeginChild("##tr_right", ImVec2(avail.x - panel_w - 1, avail.y), ImGuiChildFlags_None,
                      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    // Header row: source, counts, actions, find.
    {
        const ImVec2 p0 = ImGui::GetCursorScreenPos();
        const float w = ImGui::GetContentRegionAvail().x;
        const float h = ImGui::GetFrameHeight() + px(14);
        ImDrawList* hdl = ImGui::GetWindowDrawList();
        hdl->AddRectFilled(p0, ImVec2(p0.x + w, p0.y + h), theme::col(theme::kPanel));
        hdl->AddLine(ImVec2(p0.x, p0.y + h - 1), ImVec2(p0.x + w, p0.y + h - 1), theme::col(theme::kLine));
        ImGui::SetCursorScreenPos(ImVec2(p0.x + px(10), p0.y + px(7)));
        if (theme::button("Load transcript...", {theme::ButtonKind::Default, nullptr, IconId::Transcript})) {
            const auto path = app::open_transcript_dialog();
            if (!path.empty()) load_transcript(path, false);
        }
        theme::tooltip("Load a <name>.transcript.json written by audio_tool_cli --transcribe.");
        ImGui::SameLine();
        ImGui::BeginDisabled(!has_audio_);
        if (theme::button("Add fillers to review", {theme::ButtonKind::Primary, nullptr, IconId::FillerWords})) {
            add_fillers_to_review();
        }
        ImGui::EndDisabled();
        theme::tooltip("Create Filler (F) and Repeat (R) markers, boundaries snapped to silence, for review, "
                       "cutting (CUT: Fillers / Repeats) and exports. Decisions on earlier filler markers are kept.");
        ImGui::SameLine();
        if (ImGui::Checkbox("Discourse \"like\"", &filler_cfg_.detect_like)) rebuild_filler_hits();
        theme::tooltip("Also flag \"like\" when it is set off by commas or pauses (conservative).");
        ImGui::SameLine();
        if (ImGui::Checkbox("Phrases", &filler_cfg_.detect_phrases)) rebuild_filler_hits();
        theme::tooltip("\"you know\", \"I mean\", \"sort of\", \"kind of\" when set off by commas.");

        const float find_w = px(220);
        ImGui::SameLine(std::max(ImGui::GetCursorPosX() + px(10), ImGui::GetContentRegionMax().x - find_w - px(48)));
        ImGui::AlignTextToFramePadding();
        theme::text_dim("Find");
        ImGui::SameLine();
        ImGui::SetNextItemWidth(find_w);
        if (focus_find_) {
            ImGui::SetKeyboardFocusHere();
            focus_find_ = false;
        }
        if (ImGui::InputTextWithHint("##find", "Ctrl+F", transcript_find_, sizeof(transcript_find_),
                                     ImGuiInputTextFlags_EnterReturnsTrue)) {
            // Enter: jump to the next match after the playhead.
            const std::string needle = lower(transcript_find_);
            if (!needle.empty()) {
                const double now = playhead_sec_.load();
                const FlatWord* first = nullptr;
                const FlatWord* next = nullptr;
                for (const auto& w : words_) {
                    if (lower(w.text).find(needle) == std::string::npos) continue;
                    if (!first) first = &w;
                    if (w.start_sec > now + 0.01) {
                        next = &w;
                        break;
                    }
                }
                if (!next) next = first;
                if (next) seek_to(next->start_sec, true);
            }
            ImGui::SetKeyboardFocusHere(-1);
        }
        ImGui::SetCursorScreenPos(ImVec2(p0.x, p0.y + h));
        ImGui::Dummy(ImVec2(0, 0));
    }
    render_word_lane(snap);
    render_transcript_text(snap);
    ImGui::EndChild();
}

void App::render_transcript_empty(const UiSnapshot& snap) {
    (void)snap;
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    const ImVec2 avail = ImGui::GetContentRegionAvail();
    const float card_w = std::min(avail.x - px(40), px(720));
    ImGui::SetCursorScreenPos(ImVec2(origin.x + (avail.x - card_w) * 0.5f, origin.y + std::max(px(40), avail.y * 0.16f)));
    theme::begin_card("##tr_empty", ImVec2(card_w, px(330)), true);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    {
        const ImVec2 p = ImGui::GetCursorScreenPos();
        icons::draw(dl, IconId::Transcript, p, std::floor(px(32)), theme::col(theme::kCyan));
        ImGui::Dummy(ImVec2(px(32), px(32)));
        ImGui::SameLine(0, px(12));
        ImGui::BeginGroup();
        ImGui::PushFont(theme::fonts().display, 22.0f);
        if (!has_audio_) {
            ImGui::TextUnformatted("No recording open");
        } else {
            ImGui::Text("No transcript for %s", fs::path(file_path_).filename().string().c_str());
        }
        ImGui::PopFont();
        theme::text_dim("Transcription runs locally in the command-line tool (whisper.cpp); the app reads its output.");
        ImGui::EndGroup();
    }
    ImGui::Dummy(ImVec2(0, px(8)));
    theme::text_bold("1  Transcribe with the CLI");
    const fs::path src = has_audio_ ? fs::path(file_path_) : fs::path("episode.wav");
    const std::string cmd = "audio_tool_cli analyze \"" + src.string() + "\" --transcribe --fillers --model ggml-base.en.bin";
    {
        ImGui::PushFont(theme::fonts().mono, theme::kMonoSize);
        const ImVec2 p = ImGui::GetCursorScreenPos();
        const float w = ImGui::GetContentRegionAvail().x;
        ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + w - px(110));
        const ImVec2 ts = ImGui::CalcTextSize(cmd.c_str(), nullptr, false, w - px(130));
        const float box_h = ts.y + px(16);
        dl->AddRectFilled(p, ImVec2(p.x + w, p.y + box_h), theme::col(theme::kGround), px(3));
        dl->AddRect(p, ImVec2(p.x + w, p.y + box_h), theme::col(theme::kLine), px(3));
        ImGui::SetCursorScreenPos(ImVec2(p.x + px(10), p.y + px(8)));
        ImGui::PushStyleColor(ImGuiCol_Text, theme::vec(theme::kCyan));
        ImGui::TextUnformatted(cmd.c_str());
        ImGui::PopStyleColor();
        ImGui::PopTextWrapPos();
        ImGui::PopFont();
        ImGui::SetCursorScreenPos(ImVec2(p.x + w - px(96), p.y + std::floor((box_h - ImGui::GetFrameHeight()) * 0.5f)));
        if (theme::button("Copy", {theme::ButtonKind::Default, nullptr, IconId::Count, px(86)})) {
            ImGui::SetClipboardText(cmd.c_str());
            set_status("Command copied to the clipboard");
        }
        ImGui::SetCursorScreenPos(ImVec2(p.x, p.y + box_h + px(6)));
        ImGui::Dummy(ImVec2(0, 0));
    }
    ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x);
    theme::text_dim("Get a ggml model once (ggml-base.en.bin, 148 MB) from huggingface.co/ggerganov/whisper.cpp, "
                    "or set AUDIO_TOOL_WHISPER_MODEL. The CLI writes %s.transcript.json (plus .srt / .vtt) to "
                    "audio-tool-out next to the audio.",
                    src.stem().string().c_str());
    ImGui::PopTextWrapPos();
    ImGui::Dummy(ImVec2(0, px(6)));
    theme::text_bold("2  Open it here");
    theme::text_dim("roomtone looks for it next to the audio, in audio-tool-out and next to a loaded session.");
    ImGui::Dummy(ImVec2(0, px(2)));
    if (theme::button("Load transcript...", {theme::ButtonKind::Primary, nullptr, IconId::Transcript})) {
        const auto path = app::open_transcript_dialog();
        if (!path.empty()) load_transcript(path, false);
    }
    ImGui::SameLine();
    ImGui::BeginDisabled(!has_audio_);
    if (theme::button("Look again")) autodetect_transcript(session_dir_);
    ImGui::EndDisabled();
    theme::tooltip("Re-check the usual folders, e.g. after running the CLI.");
    theme::end_card();
}

void App::render_filler_panel(const UiSnapshot& snap) {
    theme::section_title("Fillers & stutters", IconId::FillerWords);
    ImGui::Dummy(ImVec2(0, px(2)));

    // Group hits by normalized text, in order of frequency.
    struct Group {
        std::string text;
        std::string kind;
        int count = 0;
        int first = -1;
        int cut = 0;
    };
    std::vector<Group> groups;
    std::map<std::string, std::size_t> index;
    std::vector<int> hit_marker(filler_hits_.size(), -1);
    for (int i = 0; i < static_cast<int>(filler_hits_.size()); ++i) {
        hit_marker[static_cast<std::size_t>(i)] = marker_for_hit(snap, i);
        const auto& h = filler_hits_[static_cast<std::size_t>(i)];
        const std::string key = is_repeat(h) ? std::string("stutter") : h.text;
        auto it = index.find(key);
        if (it == index.end()) {
            it = index.emplace(key, groups.size()).first;
            groups.push_back({key, h.kind, 0, i, 0});
        }
        auto& g = groups[it->second];
        ++g.count;
        const int m = hit_marker[static_cast<std::size_t>(i)];
        if (m >= 0 && m < static_cast<int>(snap.review.size()) &&
            snap.review[static_cast<std::size_t>(m)] == ReviewDecision::Accepted) {
            ++g.cut;
        }
    }
    std::stable_sort(groups.begin(), groups.end(), [](const Group& a, const Group& b) { return a.count > b.count; });

    const float table_h = std::min(px(230), ImGui::GetFrameHeight() * (static_cast<float>(groups.size()) + 1.6f));
    theme::begin_card("##groups", ImVec2(0, std::max(px(90), table_h)), false, theme::kGround);
    if (ImGui::BeginTable("##filler_groups", 3, ImGuiTableFlags_ScrollY | ImGuiTableFlags_RowBg)) {
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn("Word", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableSetupColumn("Found", ImGuiTableColumnFlags_WidthFixed, px(48));
        ImGui::TableSetupColumn("Cut", ImGuiTableColumnFlags_WidthFixed, px(70));
        ImGui::PushFont(theme::fonts().ui, theme::kSmallSize);
        ImGui::TableHeadersRow();
        ImGui::PopFont();
        if (groups.empty()) {
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            theme::text_dim("No fillers found.");
        }
        for (int g = 0; g < static_cast<int>(groups.size()); ++g) {
            const auto& grp = groups[static_cast<std::size_t>(g)];
            ImGui::TableNextRow(0, ImGui::GetFrameHeight());
            ImGui::TableNextColumn();
            ImGui::PushID(g);
            const bool sel = selected_filler_group_ == g;
            ImGui::PushFont(theme::fonts().mono, theme::kMonoSize);
            if (ImGui::Selectable(grp.text.c_str(), sel, ImGuiSelectableFlags_SpanAllColumns,
                                  ImVec2(0, ImGui::GetFrameHeight() - px(6)))) {
                selected_filler_group_ = g;
                selected_hit_ = grp.first;
                seek_to(filler_hits_[static_cast<std::size_t>(grp.first)].start_sec, true);
            }
            ImGui::PopFont();
            ImGui::TableNextColumn();
            theme::text_mono("%d", grp.count);
            ImGui::TableNextColumn();
            if (grp.cut > 0) {
                theme::text_mono_colored(theme::kCyan, "%d cut", grp.cut);
            } else {
                theme::text_dim("review");
            }
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
    theme::end_card();
    ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x);
    ImGui::PushFont(theme::fonts().ui, theme::kSmallSize);
    if (filler_hits_.empty()) {
        theme::text_dim("Nothing flagged. Discourse \"like\" is off by default: it is often a real word.");
    } else {
        int markers = 0;
        for (int m : hit_marker) markers += m >= 0 ? 1 : 0;
        theme::text_dim(markers == 0 ? "Highlighted only. \"Add fillers to review\" turns them into F / R markers "
                                       "you can accept (cut) or reject (keep)."
                                     : "%d of %d are review markers. Cut = accept (A), keep = reject (R).",
                        markers, static_cast<int>(filler_hits_.size()));
    }
    ImGui::PopFont();
    ImGui::PopTextWrapPos();

    // Selected hit card.
    ImGui::Dummy(ImVec2(0, px(4)));
    if (selected_hit_ >= 0 && selected_hit_ < static_cast<int>(filler_hits_.size())) {
        const auto& h = filler_hits_[static_cast<std::size_t>(selected_hit_)];
        const int m = hit_marker[static_cast<std::size_t>(selected_hit_)];
        ImGui::PushStyleColor(ImGuiCol_Border, theme::vec(theme::kCyan));
        ImGui::PushStyleColor(ImGuiCol_ChildBg, theme::vec(theme::kPanel));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(px(12), px(10)));
        ImGui::BeginChild("##hit_card", ImVec2(0, px(124)), ImGuiChildFlags_Borders | ImGuiChildFlags_AlwaysUseWindowPadding);
        ImGui::PopStyleVar();
        ImGui::PopStyleColor(2);
        theme::text_bold("\xE2\x80\x9C%s\xE2\x80\x9D", h.text.c_str());
        {
            char conf[32];
            std::snprintf(conf, sizeof(conf), "%s %.2f", h.kind.c_str(), h.score);
            ImGui::PushFont(theme::fonts().mono, theme::kMonoSize);
            ImGui::SameLine(ImGui::GetContentRegionMax().x - ImGui::CalcTextSize(conf).x);
            ImGui::PushStyleColor(ImGuiCol_Text, theme::vec(theme::kText2));
            ImGui::TextUnformatted(conf);
            ImGui::PopStyleColor();
            ImGui::PopFont();
        }
        theme::text_mono_colored(theme::kText2, "%s \xE2\x86\x92 %s \xC2\xB7 %s", theme::timecode(h.start_sec).c_str(),
                                 theme::timecode(h.end_sec).c_str(), theme::duration_label(h.end_sec - h.start_sec).c_str());
        const float bw = std::floor((ImGui::GetContentRegionAvail().x - ImGui::GetStyle().ItemSpacing.x) * 0.5f);
        ImGui::BeginDisabled(m < 0);
        if (theme::button("Cut", {theme::ButtonKind::Accept, "A", IconId::Count, bw})) {
            request_decision(m, ReviewDecision::Accepted);
        }
        theme::tooltip("Accept the marker: removed when CUT includes fillers / repeats.", "A");
        ImGui::SameLine();
        if (theme::button("Keep", {theme::ButtonKind::Reject, "R", IconId::Count, bw})) {
            request_decision(m, ReviewDecision::Rejected);
        }
        theme::tooltip("Reject the marker: the word stays.", "R");
        ImGui::EndDisabled();
        ImGui::PushFont(theme::fonts().ui, theme::kSmallSize);
        if (m < 0) {
            theme::text_dim("Add fillers to review first.");
        } else {
            const auto d = m < static_cast<int>(snap.review.size()) ? snap.review[static_cast<std::size_t>(m)]
                                                                     : ReviewDecision::Pending;
            theme::text_dim("Next filler Tab \xC2\xB7 now: %s", d == ReviewDecision::Accepted   ? "cut"
                                                                 : d == ReviewDecision::Rejected ? "keep"
                                                                                                 : "pending");
        }
        ImGui::PopFont();
        ImGui::EndChild();
    } else {
        theme::text_dim("Click a word or press Tab to step through fillers.");
    }

    // Captions card pinned to the bottom.
    const float cap_h = px(182);
    const float remaining = ImGui::GetContentRegionAvail().y;
    if (remaining > cap_h) {
        ImGui::SetCursorPosY(ImGui::GetCursorPosY() + remaining - cap_h);
    }
    render_caption_card();
}

void App::render_caption_card() {
    theme::begin_card("##captions", ImVec2(0, px(176)), true);
    theme::section_title("Captions", IconId::Captions);
    ImGui::RadioButton("SRT", &caption_format_, 0);
    ImGui::SameLine(0, px(16));
    ImGui::RadioButton("VTT", &caption_format_, 1);
    const float label_w = px(150);
    const float field_w = px(70);
    const auto int_field = [&](const char* label, int* v, int lo, int hi) {
        ImGui::PushID(label);
        theme::field_label(label, label_w);
        ImGui::SetCursorPosX(ImGui::GetContentRegionMax().x - field_w);
        ImGui::SetNextItemWidth(field_w);
        ImGui::PushFont(theme::fonts().mono, theme::kMonoSize);
        if (ImGui::InputInt("##v", v, 0, 0)) *v = std::clamp(*v, lo, hi);
        ImGui::PopFont();
        ImGui::PopID();
    };
    int_field("Max chars / line", &caption_cfg_.max_chars_per_line, 16, 80);
    int_field("Lines / caption", &caption_cfg_.max_lines, 1, 3);
    if (theme::button("Export captions...", {theme::ButtonKind::Primary, nullptr, IconId::Count, -1.0f})) {
        export_captions();
    }
    theme::tooltip("Cues follow the transcript's word timings (source timeline).");
    theme::end_card();
}

void App::render_word_lane(const UiSnapshot& snap) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    const float w = ImGui::GetContentRegionAvail().x;
    const float gutter = std::floor(px(64));
    const float x0 = origin.x + gutter, x1 = origin.x + w;
    const float plot_w = x1 - x0;
    const double dur = std::max(snap.duration, 0.5);
    view_end_sec_ = std::min(view_end_sec_, dur);
    view_start_sec_ = std::clamp(view_start_sec_, 0.0, std::max(0.0, view_end_sec_ - 0.01));
    if (follow_playhead_) {
        const double span = view_end_sec_ - view_start_sec_;
        view_start_sec_ = std::clamp(playhead_sec_.load() - span * 0.5, 0.0, std::max(0.0, dur - span));
        view_end_sec_ = view_start_sec_ + span;
    }
    const double t0 = view_start_sec_, t1 = view_end_sec_;
    const auto to_x = [&](double t) { return static_cast<float>(x0 + (t - t0) / (t1 - t0) * plot_w); };

    // Ruler.
    const float ruler_h = std::floor(px(22));
    float y = origin.y;
    {
        double step = (t1 - t0) / std::max(1.0, static_cast<double>(plot_w / px(110)));
        const double mag = std::pow(10.0, std::floor(std::log10(step)));
        const double n = step / mag;
        step = (n < 1.5 ? 1.0 : n < 3.5 ? 2.0 : n < 7.5 ? 5.0 : 10.0) * mag;
        ImGui::PushFont(theme::fonts().mono, theme::kMonoSmall);
        for (double t = std::ceil(t0 / step) * step; t <= t1 + 1e-9; t += step) {
            const float tx = std::floor(to_x(t)) + 0.5f;
            const std::string label = theme::timecode(t, false).substr(0, step < 1.0 ? 9 : 5);
            const float lw = ImGui::CalcTextSize(label.c_str()).x;
            dl->AddText(ImVec2(std::clamp(tx - lw * 0.5f, x0 + px(2), x1 - lw - px(4)), y + px(4)),
                        theme::col(theme::kText2), label.c_str());
        }
        ImGui::PopFont();
        y += ruler_h;
        dl->AddLine(ImVec2(origin.x, y), ImVec2(x1, y), theme::col(theme::kLine));
    }
    // Wave lane.
    const float wave_h = std::floor(px(84));
    {
        ImGui::PushFont(theme::fonts().ui_bold, theme::kSmallSize);
        dl->AddText(ImVec2(origin.x + px(8), y + px(6)), theme::col(theme::kText), "Wave");
        ImGui::PopFont();
        if (snap.peaks) {
            dl->PushClipRect(ImVec2(x0, y), ImVec2(x1, y + wave_h), true);
            snap.peaks->draw(dl, t0, t1, x0, x1, y + px(6), y + wave_h - px(6), theme::col(theme::kWave, 0.9f));
            dl->PopClipRect();
        }
        y += wave_h;
        dl->AddLine(ImVec2(origin.x, y), ImVec2(x1, y), theme::col(theme::kLine));
    }
    // Words lane.
    const float words_h = std::floor(px(64));
    std::vector<int> hit_marker(filler_hits_.size(), -1);
    for (int i = 0; i < static_cast<int>(filler_hits_.size()); ++i) hit_marker[static_cast<std::size_t>(i)] = marker_for_hit(snap, i);
    {
        ImGui::PushFont(theme::fonts().ui_bold, theme::kSmallSize);
        dl->AddText(ImVec2(origin.x + px(8), y + px(6)), theme::col(theme::kText), "Words");
        ImGui::PopFont();
        const float by0 = y + px(16), by1 = y + words_h - px(14);
        dl->PushClipRect(ImVec2(x0, y), ImVec2(x1, y + words_h), true);
        const std::string needle = lower(transcript_find_);
        for (int i = 0; i < static_cast<int>(words_.size()); ++i) {
            const auto& wd = words_[static_cast<std::size_t>(i)];
            if (wd.end_sec < t0 || wd.start_sec > t1) continue;
            const float wx0 = to_x(wd.start_sec) + 1.0f, wx1 = std::max(wx0 + px(3), to_x(wd.end_sec) - 1.0f);
            ReviewDecision d = ReviewDecision::Pending;
            int m = -1;
            if (wd.hit >= 0) {
                m = hit_marker[static_cast<std::size_t>(wd.hit)];
                if (m >= 0 && m < static_cast<int>(snap.review.size())) d = snap.review[static_cast<std::size_t>(m)];
            }
            const bool filler = wd.hit >= 0;
            const bool repeat = filler && is_repeat(filler_hits_[static_cast<std::size_t>(wd.hit)]);
            const bool cut = d == ReviewDecision::Accepted;
            const bool sel = filler && wd.hit == selected_hit_;
            const bool found = !needle.empty() && lower(wd.text).find(needle) != std::string::npos;
            std::uint32_t bg = theme::kField, fg = theme::kText, edge = theme::kLine;
            float bg_a = 1.0f;
            if (filler && !cut && d != ReviewDecision::Rejected) {
                bg = repeat ? theme::kRepeat : theme::kFiller;
                fg = theme::kGround;
                edge = bg;
            }
            if (cut) {
                bg_a = 0.0f;
                fg = theme::kText3;
            }
            if (found) edge = theme::kAmber;
            if (bg_a > 0.0f) dl->AddRectFilled(ImVec2(wx0, by0), ImVec2(wx1, by1), theme::col(bg, bg_a), px(2));
            if (cut) {
                // Cut words: dashed outline ("removed signal").
                dashed_hline(dl, wx0, wx1, by0 + 0.5f, theme::col(theme::kText3), px(3), 1.0f);
                dashed_hline(dl, wx0, wx1, by1 - 0.5f, theme::col(theme::kText3), px(3), 1.0f);
            } else {
                dl->AddRect(ImVec2(wx0, by0), ImVec2(wx1, by1), theme::col(edge), px(2));
            }
            if (sel) dl->AddRect(ImVec2(wx0 - 1, by0 - 1), ImVec2(wx1 + 1, by1 + 1), theme::col(theme::kCyan), px(2), 0, px(2));
            ImGui::PushFont(filler ? theme::fonts().ui_bold : theme::fonts().ui, 12.5f);
            const ImVec2 ts = ImGui::CalcTextSize(wd.text.c_str());
            if (ts.x < wx1 - wx0 - px(2)) {
                const ImVec2 tp((wx0 + wx1 - ts.x) * 0.5f, (by0 + by1 - ts.y) * 0.5f);
                dl->AddText(tp, theme::col(fg), wd.text.c_str());
                if (cut) dl->AddLine(ImVec2(tp.x, tp.y + ts.y * 0.55f), ImVec2(tp.x + ts.x, tp.y + ts.y * 0.55f), theme::col(theme::kText3));
            }
            ImGui::PopFont();
            ImGui::SetCursorScreenPos(ImVec2(wx0, by0));
            ImGui::PushID(i);
            if (ImGui::InvisibleButton("##w", ImVec2(wx1 - wx0, by1 - by0))) {
                seek_to(wd.start_sec, false);
                if (filler) selected_hit_ = wd.hit;
            }
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip("%s  %s", wd.text.c_str(), theme::timecode(wd.start_sec).c_str());
            }
            ImGui::PopID();
        }
        dl->PopClipRect();
        y += words_h;
        dl->AddLine(ImVec2(origin.x, y), ImVec2(x1, y), theme::col(theme::kLine));
    }
    // Playhead.
    const float ppx = to_x(playhead_sec_.load());
    if (ppx >= x0 && ppx <= x1) {
        dl->AddLine(ImVec2(std::floor(ppx) + 0.5f, origin.y + ruler_h), ImVec2(std::floor(ppx) + 0.5f, y), theme::col(theme::kText), px(1.5f));
    }
    // Wheel zoom / drag pan over the lanes.
    ImGui::SetCursorScreenPos(ImVec2(x0, origin.y));
    ImGui::SetNextItemAllowOverlap();
    ImGui::InvisibleButton("##lane_nav", ImVec2(plot_w, ruler_h));
    if (ImGui::IsItemActive()) {
        const double t = t0 + (ImGui::GetIO().MousePos.x - x0) / plot_w * (t1 - t0);
        if (!playing_) playhead_sec_ = std::clamp(t, 0.0, dur);
    }
    const ImRect lanes(ImVec2(x0, origin.y), ImVec2(x1, y));
    if (ImGui::IsMouseHoveringRect(lanes.Min, lanes.Max) && ImGui::IsWindowHovered()) {
        const float wheel = ImGui::GetIO().MouseWheel;
        if (wheel != 0.0f) {
            const double mt = t0 + (ImGui::GetIO().MousePos.x - x0) / plot_w * (t1 - t0);
            const double span = std::clamp((t1 - t0) * (wheel > 0 ? 0.8 : 1.25), 0.5, dur);
            const double frac = (mt - t0) / (t1 - t0);
            view_start_sec_ = std::clamp(mt - frac * span, 0.0, std::max(0.0, dur - span));
            view_end_sec_ = view_start_sec_ + span;
        }
    }
    ImGui::SetCursorScreenPos(ImVec2(origin.x, y));
    ImGui::Dummy(ImVec2(w, 0));
}

void App::render_transcript_text(const UiSnapshot& snap) {
    std::vector<int> hit_marker(filler_hits_.size(), -1);
    for (int i = 0; i < static_cast<int>(filler_hits_.size()); ++i) hit_marker[static_cast<std::size_t>(i)] = marker_for_hit(snap, i);

    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(px(18), px(14)));
    ImGui::BeginChild("##tr_text", ImVec2(0, 0), ImGuiChildFlags_AlwaysUseWindowPadding);
    ImGui::PopStyleVar();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float time_col = px(108);
    const float left = ImGui::GetCursorScreenPos().x;
    const float right = left + std::min(ImGui::GetContentRegionAvail().x, px(900));
    const float line_h = std::floor(px(26));
    const double play = playhead_sec_.load();
    const std::string needle = lower(transcript_find_);
    const float space_w = ImGui::CalcTextSize(" ").x;

    std::size_t wi = 0;
    for (int s = 0; s < static_cast<int>(transcript_->segments.size()); ++s) {
        const auto& seg = transcript_->segments[static_cast<std::size_t>(s)];
        const ImVec2 row0 = ImGui::GetCursorScreenPos();
        const bool current = play >= seg.start_sec && play < seg.end_sec;
        // Measure rows first so the current-segment highlight sits behind.
        float x = left + time_col, rows = 1;
        for (std::size_t k = wi; k < words_.size() && words_[k].segment == s; ++k) {
            const float ww = ImGui::CalcTextSize(words_[k].text.c_str()).x;
            if (x + ww > right && x > left + time_col) {
                x = left + time_col;
                ++rows;
            }
            x += ww + space_w;
        }
        const float seg_h = rows * line_h;
        if (ImGui::IsRectVisible(row0, ImVec2(right, row0.y + seg_h))) {
            if (current) {
                dl->AddRectFilled(ImVec2(row0.x - px(8), row0.y), ImVec2(right + px(8), row0.y + seg_h),
                                  theme::col(theme::kPanel), px(3));
            }
            ImGui::PushFont(theme::fonts().mono, theme::kMonoSmall);
            dl->AddText(ImVec2(left, row0.y + std::floor((line_h - ImGui::GetFontSize()) * 0.5f)), theme::col(theme::kText2),
                        theme::timecode(seg.start_sec).c_str());
            ImGui::PopFont();
            x = left + time_col;
            float yy = row0.y;
            for (; wi < words_.size() && words_[wi].segment == s; ++wi) {
                const auto& wd = words_[wi];
                const ImVec2 ts = ImGui::CalcTextSize(wd.text.c_str());
                if (x + ts.x > right && x > left + time_col) {
                    x = left + time_col;
                    yy += line_h;
                }
                const ImVec2 tp(x, yy + std::floor((line_h - ts.y) * 0.5f));
                ReviewDecision d = ReviewDecision::Pending;
                if (wd.hit >= 0) {
                    const int m = hit_marker[static_cast<std::size_t>(wd.hit)];
                    if (m >= 0 && m < static_cast<int>(snap.review.size())) d = snap.review[static_cast<std::size_t>(m)];
                }
                const bool filler = wd.hit >= 0;
                const bool repeat = filler && is_repeat(filler_hits_[static_cast<std::size_t>(wd.hit)]);
                const bool sel = filler && wd.hit == selected_hit_;
                const bool found = !needle.empty() && lower(wd.text).find(needle) != std::string::npos;
                const bool at_play = play >= wd.start_sec && play < wd.end_sec;
                if (found) {
                    dl->AddRectFilled(ImVec2(tp.x - px(2), tp.y - px(1)), ImVec2(tp.x + ts.x + px(2), tp.y + ts.y + px(1)),
                                      theme::col(theme::kAmber, 0.25f), px(2));
                }
                if (sel) {
                    dl->AddRectFilled(ImVec2(tp.x - px(3), tp.y - px(2)), ImVec2(tp.x + ts.x + px(3), tp.y + ts.y + px(2)),
                                      theme::col(repeat ? theme::kRepeat : theme::kFiller), px(2));
                    dl->AddRect(ImVec2(tp.x - px(3), tp.y - px(2)), ImVec2(tp.x + ts.x + px(3), tp.y + ts.y + px(2)),
                                theme::col(theme::kCyan), px(2), 0, px(1.5f));
                }
                std::uint32_t fg = theme::kText;
                if (sel) fg = theme::kGround;
                else if (d == ReviewDecision::Accepted) fg = theme::kText3;
                else if (at_play) fg = theme::kCyan;
                dl->AddText(tp, theme::col(fg), wd.text.c_str());
                if (filler && !sel) {
                    const std::uint32_t uc = repeat ? theme::kRepeat : theme::kFiller;
                    const float uy = tp.y + ts.y + px(2);
                    if (d == ReviewDecision::Accepted) {
                        const float sy = tp.y + ts.y * 0.55f;
                        dl->AddLine(ImVec2(tp.x, sy), ImVec2(tp.x + ts.x, sy), theme::col(theme::kText3), px(1.25f));
                    } else if (d != ReviewDecision::Rejected) {
                        if (repeat) dashed_hline(dl, tp.x, tp.x + ts.x, uy, theme::col(uc), px(3), px(1.5f));
                        else dl->AddLine(ImVec2(tp.x, uy), ImVec2(tp.x + ts.x, uy), theme::col(uc), px(1.5f));
                    }
                }
                ImGui::SetCursorScreenPos(ImVec2(tp.x, yy));
                ImGui::PushID(static_cast<int>(wi));
                if (ImGui::InvisibleButton("##tw", ImVec2(std::max(1.0f, ts.x), line_h))) {
                    seek_to(wd.start_sec, true);
                    if (filler) selected_hit_ = wd.hit;
                }
                if (ImGui::IsItemHovered()) {
                    ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
                    ImGui::SetTooltip("%s", theme::timecode(wd.start_sec).c_str());
                }
                ImGui::PopID();
                x += ts.x + space_w;
            }
        } else {
            while (wi < words_.size() && words_[wi].segment == s) ++wi;
        }
        ImGui::SetCursorScreenPos(ImVec2(row0.x, row0.y + seg_h + px(6)));
        ImGui::Dummy(ImVec2(0, 0));
    }

    // Legend.
    ImGui::Dummy(ImVec2(0, px(8)));
    {
        const ImVec2 p = ImGui::GetCursorScreenPos();
        dl->AddLine(ImVec2(p.x, p.y), ImVec2(right, p.y), theme::col(theme::kLine));
        ImGui::Dummy(ImVec2(0, px(8)));
        ImGui::PushFont(theme::fonts().ui, theme::kSmallSize);
        const auto item = [&](const char* word, const char* note, int style) {
            const ImVec2 ip = ImGui::GetCursorScreenPos();
            const ImVec2 ts = ImGui::CalcTextSize(word);
            ImGui::TextUnformatted(word);
            const float uy = ip.y + ts.y + px(1);
            if (style == 0) dl->AddLine(ImVec2(ip.x, uy), ImVec2(ip.x + ts.x, uy), theme::col(theme::kFiller), px(1.5f));
            if (style == 1) dashed_hline(dl, ip.x, ip.x + ts.x, uy, theme::col(theme::kRepeat), px(3), px(1.5f));
            if (style == 2) dl->AddLine(ImVec2(ip.x, ip.y + ts.y * 0.55f), ImVec2(ip.x + ts.x, ip.y + ts.y * 0.55f), theme::col(theme::kText3));
            ImGui::SameLine(0, px(4));
            theme::text_dim("%s", note);
            ImGui::SameLine(0, px(18));
        };
        item("filler", "pending", 0);
        item("repeat", "pending", 1);
        item("struck", "cut accepted", 2);
        theme::text_dim("Click a word to seek \xC2\xB7 Tab / Shift+Tab steps through fillers");
        ImGui::PopFont();
    }
    ImGui::EndChild();
}
