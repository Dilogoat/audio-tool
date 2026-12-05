#include "App.hpp"

#include "audio_core/Formats.hpp"
#include "audio_core/PodcastExport.hpp"

#include <GLFW/glfw3.h>
#include <imgui.h>
#include <imgui_impl_glfw.h>
#include <imgui_impl_opengl3.h>
#include <implot.h>
#include <portaudio.h>

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <iostream>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <commdlg.h>
#include <objbase.h>
#endif

namespace {

#ifdef _WIN32
// The common file dialog must run in a single-threaded COM apartment (STA).
// PortAudio's Pa_Initialize() puts the main thread into an MTA, which makes the
// Explorer dialog fail to enumerate files (only folders appear). Running the
// dialog on a dedicated STA thread avoids that conflict.
std::string run_file_dialog(bool save, const char* filter, const char* title,
                            const char* default_name, const char* default_ext) {
    std::string result;
    std::thread worker([&]() {
        const HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);

        char filename[MAX_PATH] = "";
        if (save && default_name) {
            std::strncpy(filename, default_name, sizeof(filename) - 1);
        }

        OPENFILENAMEA ofn{};
        ofn.lStructSize = sizeof(ofn);
        ofn.lpstrFilter = filter;
        ofn.nFilterIndex = 1;
        ofn.lpstrFile = filename;
        ofn.nMaxFile = MAX_PATH;
        ofn.lpstrTitle = title;
        ofn.Flags = OFN_EXPLORER | OFN_NOCHANGEDIR |
                    (save ? OFN_OVERWRITEPROMPT : (OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST));
        if (save) {
            ofn.lpstrDefExt = default_ext;
        }

        const BOOL ok = save ? GetSaveFileNameA(&ofn) : GetOpenFileNameA(&ofn);
        if (ok) {
            result = filename;
        }

        if (SUCCEEDED(hr)) {
            CoUninitialize();
        }
    });
    worker.join();
    return result;
}
#endif

std::string open_file_dialog() {
#ifdef _WIN32
    static const std::string open_filter = audio_core::SupportedFormats::win32_open_filter();
    return run_file_dialog(false, open_filter.c_str(), "Open Audio File", nullptr, nullptr);
#else
    return {};
#endif
}

std::string save_file_dialog(const char* title = "Export Cleaned Audio",
                             const std::string& default_name = "cleaned.wav") {
#ifdef _WIN32
    return run_file_dialog(true, "WAV Files (*.wav)\0*.wav\0All Files (*.*)\0*.*\0\0",
                           title, default_name.c_str(), "wav");
#else
    (void)title;
    (void)default_name;
    return {};
#endif
}

std::string save_mp3_dialog(const std::string& default_name) {
#ifdef _WIN32
    return run_file_dialog(true, "MP3 Files (*.mp3)\0*.mp3\0All Files (*.*)\0*.*\0\0",
                           "Export MP3", default_name.c_str(), "mp3");
#else
    (void)default_name;
    return {};
#endif
}

std::string open_cover_dialog() {
#ifdef _WIN32
    return run_file_dialog(false,
                           "Images (*.jpg;*.jpeg;*.png)\0*.jpg;*.jpeg;*.png\0All Files (*.*)\0*.*\0\0",
                           "Cover Image", nullptr, nullptr);
#else
    return {};
#endif
}

std::string open_chapters_dialog() {
#ifdef _WIN32
    return run_file_dialog(false,
                           "Chapters (*.json;*.txt)\0*.json;*.txt\0All Files (*.*)\0*.*\0\0",
                           "Chapters File", nullptr, nullptr);
#else
    return {};
#endif
}

std::string open_session_dialog() {
#ifdef _WIN32
    return run_file_dialog(false,
                           "Audio Tool Session (*.audiotool.json)\0*.audiotool.json\0"
                           "JSON Files (*.json)\0*.json\0All Files (*.*)\0*.*\0\0",
                           "Open Session", nullptr, nullptr);
#else
    return {};
#endif
}

ImVec4 marker_color(audio_core::MarkerType type) {
    switch (type) {
        case audio_core::MarkerType::Pause:
            return ImVec4(0.38f, 0.65f, 1.0f, 0.28f);
        case audio_core::MarkerType::Click:
            return ImVec4(1.0f, 0.32f, 0.36f, 0.40f);
        case audio_core::MarkerType::Breath:
            return ImVec4(1.0f, 0.78f, 0.22f, 0.34f);
        default:
            return ImVec4(0.5f, 0.5f, 0.5f, 0.20f);
    }
}

ImVec4 marker_swatch(audio_core::MarkerType type) {
    ImVec4 c = marker_color(type);
    c.w = 1.0f;
    return c;
}

const ImVec4 kWarnColor(1.0f, 0.62f, 0.25f, 1.0f);
const ImVec4 kGoodColor(0.4f, 1.0f, 0.55f, 1.0f);
const ImVec4 kClipSpanColor(1.0f, 0.1f, 0.1f, 0.45f);

// Podcast delivery wants true peaks at or below -1 dBTP.
constexpr double kTruePeakWarnDbtp = -1.0;

// Config fields are doubles; SliderFloat on a reinterpret_cast double* would
// write a float into half of a double.
bool slider_double(const char* id, double* value, double lo, double hi, const char* format) {
    return ImGui::SliderScalar(id, ImGuiDataType_Double, value, &lo, &hi, format);
}

template <std::size_t N>
void copy_to_buffer(char (&dst)[N], const std::string& src) {
    std::snprintf(dst, N, "%s", src.c_str());
}

void help_tooltip(const char* text) {
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("%s", text);
    }
}

// The same stage set as the CLI's --polish-all.
void apply_recommended_polish(audio_core::PolishConfig& p) {
    p.declip = p.dehum = p.highpass = p.repair_clicks = p.denoise = p.deess = p.level = p.normalize = true;
}

struct LufsPreset {
    const char* label;
    double lufs;
};
constexpr LufsPreset kLufsPresets[] = {
    {"-16 LUFS (podcast / Apple)", -16.0},
    {"-19 LUFS (mono podcast)", -19.0},
    {"-23 LUFS (EBU R128)", -23.0},
};
constexpr int kLufsPresetCount = static_cast<int>(sizeof(kLufsPresets) / sizeof(kLufsPresets[0]));

int lufs_preset_index(double lufs) {
    for (int i = 0; i < kLufsPresetCount; ++i) {
        if (std::abs(kLufsPresets[i].lufs - lufs) < 1e-6) {
            return i;
        }
    }
    return -1;
}

constexpr int kMp3Bitrates[] = {64, 96, 128, 192};

// Loudness values at the measurement floor mean "nothing to measure".
std::string format_lufs(double v) {
    if (v <= audio_core::kLoudnessFloorLufs) {
        return "--";
    }
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%.1f", v);
    return buf;
}

std::string format_peak(double v) {
    if (v <= audio_core::kPeakFloorDb) {
        return "--";
    }
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%.1f", v);
    return buf;
}

void peak_cell(double dbtp) {
    const auto text = format_peak(dbtp);
    if (dbtp > kTruePeakWarnDbtp) {
        ImGui::TextColored(kWarnColor, "%s", text.c_str());
        help_tooltip("True peak above -1 dBTP: may distort after MP3/AAC encoding.");
    } else {
        ImGui::TextUnformatted(text.c_str());
    }
}

bool stage_ran(const audio_core::PolishReport& report, const char* stage) {
    return std::find(report.stages_run.begin(), report.stages_run.end(), stage) != report.stages_run.end();
}

void apply_theme() {
    ImGuiStyle& style = ImGui::GetStyle();
    style.WindowRounding = 0.0f;
    style.FrameRounding = 4.0f;
    style.GrabRounding = 4.0f;
    style.ChildRounding = 6.0f;
    style.PopupRounding = 4.0f;
    style.ScrollbarRounding = 6.0f;
    style.TabRounding = 4.0f;
    style.WindowPadding = ImVec2(12, 12);
    style.FramePadding = ImVec2(9, 5);
    style.ItemSpacing = ImVec2(9, 8);
    style.WindowBorderSize = 0.0f;
    style.FrameBorderSize = 0.0f;
    style.ScrollbarSize = 12.0f;

    ImVec4* c = style.Colors;
    const ImVec4 bg = ImVec4(0.09f, 0.10f, 0.12f, 1.00f);
    const ImVec4 panel = ImVec4(0.13f, 0.14f, 0.17f, 1.00f);
    const ImVec4 panel_hi = ImVec4(0.17f, 0.19f, 0.23f, 1.00f);
    const ImVec4 accent = ImVec4(0.26f, 0.59f, 0.98f, 1.00f);
    const ImVec4 accent_hi = ImVec4(0.36f, 0.67f, 1.00f, 1.00f);

    c[ImGuiCol_WindowBg] = bg;
    c[ImGuiCol_ChildBg] = panel;
    c[ImGuiCol_PopupBg] = panel;
    c[ImGuiCol_FrameBg] = panel_hi;
    c[ImGuiCol_FrameBgHovered] = ImVec4(0.22f, 0.25f, 0.30f, 1.00f);
    c[ImGuiCol_FrameBgActive] = ImVec4(0.26f, 0.30f, 0.36f, 1.00f);
    c[ImGuiCol_TitleBg] = bg;
    c[ImGuiCol_TitleBgActive] = bg;
    c[ImGuiCol_Button] = panel_hi;
    c[ImGuiCol_ButtonHovered] = accent;
    c[ImGuiCol_ButtonActive] = accent_hi;
    c[ImGuiCol_Header] = panel_hi;
    c[ImGuiCol_HeaderHovered] = ImVec4(0.22f, 0.25f, 0.30f, 1.00f);
    c[ImGuiCol_HeaderActive] = accent;
    c[ImGuiCol_SliderGrab] = accent;
    c[ImGuiCol_SliderGrabActive] = accent_hi;
    c[ImGuiCol_CheckMark] = accent_hi;
    c[ImGuiCol_Separator] = ImVec4(0.24f, 0.26f, 0.30f, 1.00f);
    c[ImGuiCol_Text] = ImVec4(0.90f, 0.92f, 0.95f, 1.00f);
    c[ImGuiCol_TextDisabled] = ImVec4(0.50f, 0.52f, 0.56f, 1.00f);
    c[ImGuiCol_ScrollbarBg] = bg;
    c[ImGuiCol_ScrollbarGrab] = panel_hi;
    c[ImGuiCol_ScrollbarGrabHovered] = ImVec4(0.30f, 0.33f, 0.38f, 1.00f);
}

}  // namespace

App::App() = default;

// Builds a fixed-size, display-only spectrogram (at most kCols x kRows cells)
// by streaming STFT frames, so neither memory nor per-frame draw cost grows
// with recording length.
std::shared_ptr<const App::SpectrogramImage> App::build_spectrogram_image(const audio_core::AudioData& audio) {
    constexpr int kFft = 2048;
    constexpr int kHop = 512;
    constexpr int kRows = 128;
    constexpr std::size_t kMaxCols = 2048;

    auto img = std::make_shared<SpectrogramImage>();
    if (audio.samples.empty() || audio.sample_rate <= 0) {
        return img;
    }
    const std::size_t frames = (audio.samples.size() + kHop - 1) / kHop;
    const std::size_t per_col = (std::max<std::size_t>)(1, (frames + kMaxCols - 1) / kMaxCols);
    const int cols = static_cast<int>((frames + per_col - 1) / per_col);
    const int bins = kFft / 2 + 1;
    const int bins_per_row = (bins + kRows - 1) / kRows;

    img->rows = kRows;
    img->cols = cols;
    img->col_sec = static_cast<double>(per_col * kHop) / audio.sample_rate;
    img->max_hz = audio.sample_rate / 2.0;
    img->values.assign(static_cast<std::size_t>(cols) * kRows, 0.0f);

    std::vector<double> acc(kRows, 0.0);
    std::size_t frame_index = 0;
    auto flush_col = [&](std::size_t col, std::size_t count) {
        for (int r = 0; r < kRows; ++r) {
            const double mean = acc[static_cast<std::size_t>(r)] / (static_cast<double>(count) * bins_per_row);
            // Row 0 is drawn at the top, so store the highest band first.
            img->values[col * kRows + static_cast<std::size_t>(kRows - 1 - r)] =
                static_cast<float>(std::log10(1e-9 + mean));
            acc[static_cast<std::size_t>(r)] = 0.0;
        }
    };

    audio_core::Stft stft(audio.sample_rate, kFft, kHop);
    stft.for_each_frame(audio.samples, [&](std::size_t, const std::vector<std::complex<double>>& frame) {
        for (int b = 0; b < bins; ++b) {
            acc[static_cast<std::size_t>(b / bins_per_row)] += std::abs(frame[static_cast<std::size_t>(b)]);
        }
        ++frame_index;
        if (frame_index % per_col == 0) {
            flush_col(frame_index / per_col - 1, per_col);
        }
    });
    if (frame_index % per_col != 0) {
        flush_col(frame_index / per_col, frame_index % per_col);
    }

    // Colour scale from robust percentiles so a single loud transient does not
    // wash out the whole image.
    std::vector<float> sorted = img->values;
    std::sort(sorted.begin(), sorted.end());
    img->min_v = sorted[sorted.size() / 50];
    img->max_v = (std::max)(img->min_v + 1e-3f, sorted[sorted.size() - 1 - sorted.size() / 200]);
    return img;
}

App::~App() { shutdown(); }

bool App::init() {
    if (!glfwInit()) {
        std::cerr << "Failed to initialize GLFW\n";
        return false;
    }

    glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 3);
    glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 3);
    glfwWindowHint(GLFW_OPENGL_PROFILE, GLFW_OPENGL_CORE_PROFILE);

    window_ = glfwCreateWindow(1400, 900, "Audio Cleanup & Analysis Tool", nullptr, nullptr);
    if (!window_) {
        glfwTerminate();
        return false;
    }

    glfwMakeContextCurrent(window_);
    glfwSwapInterval(1);

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImPlot::CreateContext();
    ImGui::StyleColorsDark();
    apply_theme();
    ImGui_ImplGlfw_InitForOpenGL(window_, true);
    ImGui_ImplOpenGL3_Init("#version 330");

    if (Pa_Initialize() != paNoError) {
        std::cerr << "PortAudio init failed\n";
    }

    return true;
}

void App::shutdown() {
    stop_playback();
    if (analysis_thread_.joinable()) {
        analysis_thread_.join();
    }
    if (polish_thread_.joinable()) {
        polish_thread_.join();
    }
    if (!window_) {
        return;  // already shut down (shutdown() runs again from the destructor)
    }

    ImPlot::DestroyContext();
    ImGui_ImplOpenGL3_Shutdown();
    ImGui_ImplGlfw_Shutdown();
    ImGui::DestroyContext();

    if (window_) {
        glfwDestroyWindow(window_);
        window_ = nullptr;
    }
    glfwTerminate();
    Pa_Terminate();
}

void App::run_analysis() {
    if (!has_audio_ || analyzing_) {
        return;
    }

    if (analysis_thread_.joinable()) {
        analysis_thread_.join();
    }

    // Everything the worker needs is captured here on the UI thread: the
    // sliders write the *_cfg_ members without a lock, so the worker must not
    // read them, and the prior session carries the user's review decisions.
    const audio_core::PipelineConfig cfg = current_config();
    std::shared_ptr<const audio_core::AudioData> audio;
    audio_core::Session prior;
    std::uint64_t generation = 0;
    {
        std::lock_guard<std::mutex> lock(data_mutex_);
        audio = audio_;
        prior = build_session_snapshot();
        generation = audio_generation_;
        status_error_.clear();
    }

    analyzing_ = true;
    analysis_thread_ = std::thread([this, cfg, audio, prior = std::move(prior), generation]() {
        try {
            // Shared detection path (identical to the CLI).
            audio_core::Pipeline pipeline(cfg);
            auto result = pipeline.analyze(*audio, false);

            // Re-analysis keeps accept/reject decisions on markers that still
            // match (same type, overlapping in time) instead of resetting them.
            auto session = audio_core::make_session(prior.source_path, result, audio->sample_rate, cfg);
            int unmatched = 0;
            audio_core::merge_decisions(session, prior, &unmatched);

            // RMS envelope and spectrogram are computed here for display only.
            const int rms_window = (std::max)(1, audio->sample_rate / 20);
            audio_core::RmsAnalyzer rms(audio->sample_rate, rms_window, (std::max)(1, rms_window / 2));
            auto rms_data = rms.analyze(audio->samples);
            auto spec = build_spectrogram_image(*audio);
            auto stats = std::make_shared<const SourceStats>(SourceStats{result.loudness, result.clipping});

            std::lock_guard<std::mutex> lock(data_mutex_);
            if (generation != audio_generation_) {
                // A different file was loaded while we worked; drop the results.
            } else {
                markers_ = std::move(result.markers);
                review_decisions_.clear();
                review_decisions_.reserve(session.markers.size());
                for (const auto& sm : session.markers) {
                    review_decisions_.push_back(sm.decision);
                }
                rms_frames_ = std::move(rms_data);
                score_frames_ = std::move(result.scores);
                spectrogram_ = std::move(spec);
                source_stats_ = std::move(stats);
                edited_cache_dirty_ = true;
                ++markers_revision_;
                edited_audio_.reset();
                selected_marker_ = -1;
                if (unmatched > 0) {
                    status_error_ = std::to_string(unmatched) +
                                    " reviewed marker(s) no longer match a detection and were dropped";
                }
            }
        } catch (const std::exception& ex) {
            // An exception escaping a std::thread calls std::terminate and
            // closes the app; report it instead.
            std::lock_guard<std::mutex> lock(data_mutex_);
            status_error_ = std::string("Analysis failed: ") + ex.what();
        } catch (...) {
            std::lock_guard<std::mutex> lock(data_mutex_);
            status_error_ = "Analysis failed";
        }
        analyzing_ = false;
    });
}

void App::start_playback_segment(double start_sec, double end_sec) {
    if (!has_audio_) {
        return;
    }
    stop_playback();

    // Capture inputs on the UI thread (config members are UI-owned), then do
    // all rendering work on the playback thread without holding data_mutex_,
    // so previews never freeze the UI.
    std::shared_ptr<const audio_core::AudioData> audio;
    std::shared_ptr<const std::vector<float>> edited_cache;
    std::shared_ptr<const std::vector<float>> polished;
    std::vector<audio_core::Marker> markers;
    bool edited_dirty = true;
    std::uint64_t generation = 0;
    const PlaybackSource source_kind = playback_source_;
    const audio_core::CleanConfig clean_cfg = clean_cfg_;
    const audio_core::EditConfig edit_cfg = edit_cfg_;
    {
        std::lock_guard<std::mutex> lock(data_mutex_);
        if (source_kind == PlaybackSource::Polished && !polished_audio_) {
            status_error_ = "No polished render yet: click Render Polished first";
            return;
        }
        audio = audio_;
        edited_cache = edited_audio_;
        polished = polished_audio_;
        edited_dirty = edited_cache_dirty_ || !edited_audio_;
        markers = audio_core::exportable_markers(build_session_snapshot());
        generation = audio_generation_;
    }

    playhead_sec_ = start_sec;
    playing_ = true;

    playback_thread_ = std::thread([this, start_sec, end_sec, audio, edited_cache, polished, markers, edited_dirty,
                                    generation, source_kind, clean_cfg, edit_cfg]() {
        const int sample_rate = audio->sample_rate;
        const std::vector<float>* source = &audio->samples;
        std::shared_ptr<const std::vector<float>> edited = edited_cache;
        if (source_kind == PlaybackSource::Polished) {
            // Same sample rate as the source; shorter only if cuts were applied.
            source = polished.get();
        } else if (source_kind == PlaybackSource::Edited) {
            if (edited_dirty) {
                auto rendered = audio_core::apply_cuts(audio->samples, sample_rate, markers, edit_cfg);
                edited = std::make_shared<const std::vector<float>>(std::move(rendered.samples));
                std::lock_guard<std::mutex> lock(data_mutex_);
                if (generation == audio_generation_) {
                    edited_audio_ = edited;
                    edited_cache_dirty_ = false;
                }
            }
            if (edited && !edited->empty()) {
                source = edited.get();
            }
        }

        const double duration = source->empty() ? 0.0 : static_cast<double>(source->size()) / sample_rate;
        const double clip_start = (std::max)(0.0, start_sec);
        const double clip_end = (std::min)(duration, end_sec);
        if (clip_end <= clip_start || source->empty()) {
            playing_ = false;
            return;
        }

        const std::size_t start_sample = static_cast<std::size_t>(clip_start * sample_rate);
        const std::size_t end_sample =
            (std::min)(static_cast<std::size_t>(clip_end * sample_rate), source->size());
        std::vector<float> segment(source->begin() + static_cast<std::ptrdiff_t>(start_sample),
                                   source->begin() + static_cast<std::ptrdiff_t>(end_sample));

        if (source_kind == PlaybackSource::Cleaned) {
            // The cleaner is a local time-domain gain, so cleaning just the
            // previewed span gives the same audio as cleaning the whole file.
            std::vector<audio_core::Marker> local = markers;
            for (auto& m : local) {
                m.start_sec -= clip_start;
                m.end_sec -= clip_start;
            }
            segment = audio_core::SpectralCleaner{}.clean(segment, sample_rate, local, clean_cfg);
        }

        PaStream* stream = nullptr;
        if (Pa_OpenDefaultStream(&stream, 0, 1, paFloat32, sample_rate, paFramesPerBufferUnspecified, nullptr,
                                 nullptr) != paNoError ||
            !stream) {
            std::lock_guard<std::mutex> lock(data_mutex_);
            status_error_ = "Audio output could not be opened at " + std::to_string(sample_rate) + " Hz";
            playing_ = false;
            return;
        }
        Pa_StartStream(stream);

        std::size_t offset = 0;
        const std::size_t chunk = 1024;
        while (playing_ && offset < segment.size()) {
            const auto count = (std::min)(chunk, segment.size() - offset);
            Pa_WriteStream(stream, segment.data() + offset, static_cast<unsigned long>(count));
            offset += count;
            playhead_sec_ = clip_start + static_cast<double>(offset) / sample_rate;
        }

        Pa_StopStream(stream);
        Pa_CloseStream(stream);
        playing_ = false;
    });
}

void App::start_playback() {
    if (!has_audio_ || playing_) {
        return;
    }
    const double end = static_cast<double>(audio_->samples.size()) / audio_->sample_rate;
    start_playback_segment(playhead_sec_.load(), end);
}
void App::preview_marker_at(int index) {
    std::vector<audio_core::Marker> local_markers;
    double duration = 0.0;
    {
        std::lock_guard<std::mutex> lock(data_mutex_);
        if (index < 0 || index >= static_cast<int>(markers_.all().size())) {
            return;
        }
        local_markers = markers_.all();
        duration = audio_->samples.empty()
                       ? 0.0
                       : static_cast<double>(audio_->samples.size()) / audio_->sample_rate;
    }
    const auto& m = local_markers[static_cast<std::size_t>(index)];
    const double pre = 2.0;
    const double post = 2.0;
    const double start = (std::max)(0.0, m.start_sec - pre);
    const double end = (std::min)(duration, m.end_sec + post);
    start_playback_segment(start, end);
}

audio_core::PipelineConfig App::current_config() const {
    audio_core::PipelineConfig cfg;
    cfg.pause = pause_cfg_;
    cfg.transient = transient_cfg_;
    cfg.breath = breath_cfg_;
    cfg.score = score_cfg_;
    cfg.clean = clean_cfg_;
    cfg.polish = polish_cfg_;
    cfg.detect_pauses = detect_pauses_;
    cfg.detect_clicks = detect_clicks_;
    cfg.detect_breaths = detect_breaths_;
    return cfg;
}

audio_core::Session App::build_session_snapshot() const {
    audio_core::Session session;
    session.source_path = file_path_;
    session.duration_sec = audio_->samples.empty()
                               ? 0.0
                               : static_cast<double>(audio_->samples.size()) / audio_->sample_rate;
    session.sample_rate = audio_->sample_rate;
    session.config = current_config();
    const auto& all = markers_.all();
    session.markers.reserve(all.size());
    for (std::size_t i = 0; i < all.size(); ++i) {
        const auto decision = i < review_decisions_.size()
                                  ? review_decisions_[i]
                                  : audio_core::ReviewDecision::Pending;
        session.markers.push_back({all[i], decision, {}});
    }
    return session;
}

void App::stop_playback() {
    playing_ = false;
    if (playback_thread_.joinable()) {
        playback_thread_.join();
    }
}

struct App::UiSnapshot {
    // Shared pointers, not copies: this snapshot is rebuilt every frame.
    std::shared_ptr<const audio_core::AudioData> audio;
    audio_core::Markers markers;
    std::vector<audio_core::RmsFrame> rms;
    std::vector<audio_core::ScoreFrame> scores;
    std::vector<audio_core::ReviewDecision> review;
    std::shared_ptr<const SpectrogramImage> spec;
    std::shared_ptr<const SourceStats> source_stats;
    std::shared_ptr<const audio_core::PolishReport> polish_report;
    double duration = 0.0;
    double polished_sec = 0.0;  // 0 when there is no polished render
    bool polish_stale = false;  // settings or markers changed since the render
};

void App::reset_polish_state() {
    source_stats_.reset();
    polished_audio_.reset();
    polish_report_.reset();
    polished_signature_ = nlohmann::json();
}

nlohmann::json App::polish_signature() const {
    nlohmann::json sig{
        {"polish", polish_cfg_.to_json()},
        {"clean", {clean_cfg_.attenuation, clean_cfg_.ramp_ms}},
        {"generation", audio_generation_},
        {"markers", markers_revision_},
        {"cuts", polish_apply_cuts_},
    };
    if (polish_apply_cuts_) {
        sig["edit"] = {edit_cfg_.cut_pauses, edit_cfg_.cut_clicks, edit_cfg_.cut_breaths, edit_cfg_.crossfade_ms,
                       edit_cfg_.pause_keep_sec};
    }
    return sig;
}

void App::run_polish() {
    if (!has_audio_ || analyzing_ || polishing_) {
        return;
    }
    if (polish_thread_.joinable()) {
        polish_thread_.join();
    }

    // Capture on the UI thread (the panel writes these without a lock).
    // Markers are review-filtered exactly as the CLI does: rejected ones never
    // reach the render.
    const audio_core::PolishConfig cfg = polish_cfg_;
    const audio_core::CleanConfig clean = clean_cfg_;
    const audio_core::EditConfig edit = edit_cfg_;
    const bool apply_cuts = polish_apply_cuts_;
    std::shared_ptr<const audio_core::AudioData> audio;
    std::vector<audio_core::Marker> markers;
    std::uint64_t generation = 0;
    nlohmann::json signature;
    {
        std::lock_guard<std::mutex> lock(data_mutex_);
        audio = audio_;
        markers = audio_core::exportable_markers(build_session_snapshot());
        generation = audio_generation_;
        signature = polish_signature();
        status_error_.clear();
    }

    polish_task_ = "Rendering polish";
    polishing_ = true;
    polish_thread_ = std::thread([this, cfg, clean, edit, apply_cuts, audio, markers = std::move(markers), generation,
                                  signature = std::move(signature)]() {
        try {
            auto result = audio_core::polish(audio->samples, audio->sample_rate, markers, cfg, clean,
                                             apply_cuts ? &edit : nullptr);
            auto samples = std::make_shared<const std::vector<float>>(std::move(result.samples));
            auto report = std::make_shared<const audio_core::PolishReport>(std::move(result.report));
            std::lock_guard<std::mutex> lock(data_mutex_);
            if (generation == audio_generation_) {
                polished_audio_ = std::move(samples);
                polish_report_ = std::move(report);
                polished_signature_ = signature;
            }
        } catch (const std::exception& ex) {
            std::lock_guard<std::mutex> lock(data_mutex_);
            status_error_ = std::string("Polish failed: ") + ex.what();
        } catch (...) {
            std::lock_guard<std::mutex> lock(data_mutex_);
            status_error_ = "Polish failed";
        }
        polishing_ = false;
    });
}

void App::export_polished_wav() {
    std::shared_ptr<const std::vector<float>> polished;
    int sample_rate = 0;
    std::string stem;
    {
        std::lock_guard<std::mutex> lock(data_mutex_);
        polished = polished_audio_;
        sample_rate = audio_->sample_rate;
        stem = std::filesystem::path(file_path_).stem().string();
    }
    if (!polished) {
        return;
    }
    const auto path = save_file_dialog("Export Polished Audio", stem + ".polished.wav");
    if (path.empty()) {
        return;
    }
    try {
        audio_core::AudioFile::save_mono(path, *polished, sample_rate);
    } catch (const std::exception& ex) {
        std::lock_guard<std::mutex> lock(data_mutex_);
        status_error_ = std::string("Export failed: ") + ex.what();
    }
}

void App::export_polished_mp3() {
    if (polishing_) {
        return;
    }
    std::shared_ptr<const std::vector<float>> polished;
    int sample_rate = 0;
    std::string stem;
    {
        std::lock_guard<std::mutex> lock(data_mutex_);
        polished = polished_audio_;
        sample_rate = audio_->sample_rate;
        stem = std::filesystem::path(file_path_).stem().string();
    }
    if (!polished) {
        return;
    }
    const auto path = save_mp3_dialog(stem + ".polished.mp3");
    if (path.empty()) {
        return;
    }

    audio_core::PodcastMetadata meta;
    meta.title = mp3_.title[0] ? mp3_.title : stem;
    meta.artist = mp3_.artist;
    meta.album = mp3_.album;
    meta.year = mp3_.year;
    meta.cover_image_path = mp3_.cover_path;
    const std::string chapters_path = mp3_.chapters_path;
    audio_core::Mp3Config mp3cfg;
    mp3cfg.bitrate_kbps = kMp3Bitrates[std::clamp(mp3_.bitrate_index, 0, 3)];

    if (polish_thread_.joinable()) {
        polish_thread_.join();
    }
    polish_task_ = "Encoding MP3";
    polishing_ = true;
    polish_thread_ = std::thread([this, path, polished, sample_rate, meta = std::move(meta), chapters_path,
                                  mp3cfg]() mutable {
        try {
            if (!chapters_path.empty()) {
                meta.chapters = audio_core::load_chapters(chapters_path);
            }
            audio_core::export_mp3(path, *polished, sample_rate, meta, mp3cfg);
        } catch (const std::exception& ex) {
            std::lock_guard<std::mutex> lock(data_mutex_);
            status_error_ = std::string("MP3 export failed: ") + ex.what();
        } catch (...) {
            std::lock_guard<std::mutex> lock(data_mutex_);
            status_error_ = "MP3 export failed";
        }
        polishing_ = false;
    });
}

void App::open_audio() {
    const auto path = open_file_dialog();
    if (path.empty()) {
        return;
    }
    stop_playback();
    try {
        // Decode outside the lock; only the swap needs it.
        auto loaded = std::make_shared<const audio_core::AudioData>(audio_core::AudioFile::load(path));
        std::lock_guard<std::mutex> lock(data_mutex_);
        file_path_ = path;
        audio_ = std::move(loaded);
        ++audio_generation_;
        has_audio_ = true;
        markers_ = {};
        review_decisions_.clear();
        rms_frames_.clear();
        score_frames_.clear();
        spectrogram_.reset();
        edited_audio_.reset();
        edited_cache_dirty_ = true;
        ++markers_revision_;
        reset_polish_state();
        selected_marker_ = -1;
        status_error_.clear();
        view_start_sec_ = 0.0;
        view_end_sec_ = (std::min)(30.0, static_cast<double>(audio_->samples.size()) / audio_->sample_rate);
        playhead_sec_ = 0.0;
    } catch (const std::exception& ex) {
        std::lock_guard<std::mutex> lock(data_mutex_);
        status_error_ = std::string("Could not open file: ") + ex.what();
    }
}

void App::load_session() {
    const auto path = open_session_dialog();
    if (path.empty()) {
        return;
    }
    stop_playback();
    try {
        const auto session = audio_core::load_session_json(path);
        // Load the referenced source audio before mutating any state, so a
        // moved/missing source leaves the current session untouched.
        auto loaded = std::make_shared<const audio_core::AudioData>(
            audio_core::AudioFile::load(session.source_path));

        std::lock_guard<std::mutex> lock(data_mutex_);
        file_path_ = session.source_path;
        audio_ = std::move(loaded);
        ++audio_generation_;
        has_audio_ = true;
        status_error_.clear();

        pause_cfg_ = session.config.pause;
        transient_cfg_ = session.config.transient;
        breath_cfg_ = session.config.breath;
        score_cfg_ = session.config.score;
        clean_cfg_ = session.config.clean;
        polish_cfg_ = session.config.polish;
        lufs_custom_ = lufs_preset_index(polish_cfg_.loudness.target_lufs) < 0;
        detect_pauses_ = session.config.detect_pauses;
        detect_clicks_ = session.config.detect_clicks;
        detect_breaths_ = session.config.detect_breaths;

        std::vector<audio_core::Marker> restored;
        restored.reserve(session.markers.size());
        review_decisions_.clear();
        review_decisions_.reserve(session.markers.size());
        for (const auto& sm : session.markers) {
            restored.push_back(sm.marker);
            review_decisions_.push_back(sm.decision);
        }
        markers_ = {};
        markers_.merge(restored);

        // Analysis-derived visuals (RMS, score, spectrogram, cleaned audio) are
        // not persisted in the session; clear them until the user re-runs Analyze.
        rms_frames_.clear();
        score_frames_.clear();
        spectrogram_.reset();
        edited_audio_.reset();
        edited_cache_dirty_ = true;
        ++markers_revision_;
        reset_polish_state();
        selected_marker_ = -1;
        decision_request_index_ = -1;
        view_start_sec_ = 0.0;
        view_end_sec_ = (std::min)(30.0, static_cast<double>(audio_->samples.size()) / audio_->sample_rate);
        playhead_sec_ = 0.0;
    } catch (const std::exception& ex) {
        std::lock_guard<std::mutex> lock(data_mutex_);
        status_error_ = std::string("Could not load session: ") + ex.what();
    }
}

void App::render_toolbar() {
    // Opening a file, loading a session or re-analyzing while a polish render
    // or MP3 encode runs is blocked, like during analysis.
    const bool busy = analyzing_ || polishing_;

    ImGui::BeginDisabled(busy);
    if (ImGui::Button("Open", ImVec2(78, 0))) {
        open_audio();
    }
    ImGui::EndDisabled();

    ImGui::SameLine();
    ImGui::BeginDisabled(busy);
    if (ImGui::Button("Load Session", ImVec2(120, 0))) {
        load_session();
    }
    ImGui::EndDisabled();

    ImGui::SameLine();
    ImGui::BeginDisabled(!has_audio_ || busy);
    if (ImGui::Button("Analyze", ImVec2(86, 0))) {
        run_analysis();
    }
    ImGui::EndDisabled();

    ImGui::SameLine();
    ImGui::BeginDisabled(!has_audio_);
    if (playing_) {
        if (ImGui::Button("Stop", ImVec2(78, 0))) {
            stop_playback();
        }
    } else {
        if (ImGui::Button("Play", ImVec2(78, 0))) {
            start_playback();
        }
    }
    ImGui::EndDisabled();

    ImGui::SameLine();
    ImGui::TextDisabled("|");
    ImGui::SameLine();

    ImGui::BeginDisabled(!has_audio_);
    if (ImGui::Button("Export Markers", ImVec2(120, 0))) {
        try {
            std::lock_guard<std::mutex> lock(data_mutex_);
            const auto stem = std::filesystem::path(file_path_).stem().string();
            const auto dir = std::filesystem::path(file_path_).parent_path().string();
            const double duration = audio_->samples.empty()
                                        ? 0.0
                                        : static_cast<double>(audio_->samples.size()) / audio_->sample_rate;
            const auto session = build_session_snapshot();
            const auto export_markers = audio_core::exportable_markers(session);
            audio_core::export_all_marker_formats(dir, stem, export_markers, duration, audio_->sample_rate);
            audio_core::Markers json_markers;
            json_markers.merge(export_markers);
            json_markers.save_json((std::filesystem::path(dir) / (stem + ".markers.json")).string());
        } catch (const std::exception& ex) {
            std::lock_guard<std::mutex> err_lock(data_mutex_);
            status_error_ = ex.what();
        }
    }
    ImGui::SameLine();
    if (ImGui::Button("Save Session", ImVec2(120, 0))) {
        try {
            std::lock_guard<std::mutex> lock(data_mutex_);
            const auto out = std::filesystem::path(file_path_).replace_extension(".audiotool.json");
            audio_core::save_session_json(out.string(), build_session_snapshot());
        } catch (const std::exception& ex) {
            std::lock_guard<std::mutex> err_lock(data_mutex_);
            status_error_ = ex.what();
        }
    }
    ImGui::SameLine();
    if (ImGui::Button("Export Cleaned WAV", ImVec2(150, 0))) {
        const auto path = save_file_dialog();
        if (!path.empty()) {
            try {
                std::lock_guard<std::mutex> lock(data_mutex_);
                // Re-run cleaning over only the non-rejected markers so rejecting
                // a marker actually excludes its region from the exported audio.
                const auto session = build_session_snapshot();
                const auto markers = audio_core::exportable_markers(session);
                const auto cleaned = audio_core::SpectralCleaner{}.clean(
                    audio_->samples, audio_->sample_rate, markers, clean_cfg_);
                audio_core::AudioFile::save_mono(path, cleaned, audio_->sample_rate);
            } catch (const std::exception& ex) {
                std::lock_guard<std::mutex> err_lock(data_mutex_);
            status_error_ = ex.what();
            }
        }
    }
    ImGui::SameLine();
    if (ImGui::Button("Export Edited WAV", ImVec2(140, 0))) {
        const auto path = save_file_dialog();
        if (!path.empty()) {
            try {
                std::lock_guard<std::mutex> lock(data_mutex_);
                // Only cut non-rejected markers; a rejected marker must never be
                // physically removed from the exported edit.
                const auto session = build_session_snapshot();
                const auto markers = audio_core::exportable_markers(session);
                const auto edited = audio_core::apply_cuts(audio_->samples, audio_->sample_rate,
                                                           markers, edit_cfg_);
                audio_core::AudioFile::save_mono(path, edited.samples, audio_->sample_rate);
            } catch (const std::exception& ex) {
                std::lock_guard<std::mutex> err_lock(data_mutex_);
            status_error_ = ex.what();
            }
        }
    }
    ImGui::EndDisabled();

    if (busy) {
        ImGui::SameLine();
        static const char kSpinner[] = "|/-\\";
        const char spin = kSpinner[static_cast<int>(ImGui::GetTime() * 10.0) & 3];
        ImGui::TextColored(ImVec4(1.0f, 0.82f, 0.2f, 1.0f), "%s... %c",
                           analyzing_ ? "Analyzing" : polish_task_, spin);
    }
    std::string error;
    {
        std::lock_guard<std::mutex> lock(data_mutex_);
        error = status_error_;
    }
    if (!error.empty()) {
        ImGui::SameLine();
        ImGui::TextColored(ImVec4(1.0f, 0.45f, 0.45f, 1.0f), "%s", error.c_str());
        ImGui::SameLine();
        if (ImGui::SmallButton("x##dismiss_error")) {
            std::lock_guard<std::mutex> lock(data_mutex_);
            status_error_.clear();
        }
    }
}

void App::render_sidebar(const UiSnapshot& snap) {
    ImGui::TextDisabled("FILE");
    if (has_audio_) {
        const auto name = std::filesystem::path(file_path_).filename().string();
        ImGui::TextWrapped("%s", name.c_str());
        ImGui::Text("%.2f s  -  %d Hz", snap.duration, snap.audio->sample_rate);
        ImGui::Text("Playhead: %.2f s", playhead_sec_.load());
    } else {
        ImGui::TextDisabled("No file loaded");
    }

    ImGui::Dummy(ImVec2(0, 6));
    ImGui::Separator();
    ImGui::Dummy(ImVec2(0, 6));

    ImGui::TextDisabled("PLAYBACK");
    const char* source_labels[] = {"Original", "Cleaned", "Edited", "Polished"};
    int source_idx = static_cast<int>(playback_source_);
    if (ImGui::Combo("Source", &source_idx, source_labels, 4)) {
        playback_source_ = static_cast<PlaybackSource>(source_idx);
        stop_playback();
    }
    ImGui::BeginDisabled(!has_audio_ || selected_marker_ < 0);
    if (ImGui::Button("Preview marker", ImVec2(-1, 0))) {
        preview_marker_request_ = selected_marker_;
    }
    ImGui::EndDisabled();
    ImGui::TextDisabled("Double-click a marker to preview +/- 2s.");
    const bool can_review = selected_marker_ >= 0 &&
                            selected_marker_ < static_cast<int>(snap.review.size());
    ImGui::BeginDisabled(!has_audio_ || !can_review);
    if (ImGui::Button("Accept", ImVec2(88, 0)) && can_review) {
        decision_request_index_ = selected_marker_;
        decision_request_value_ = audio_core::ReviewDecision::Accepted;
    }
    ImGui::SameLine();
    if (ImGui::Button("Reject", ImVec2(88, 0)) && can_review) {
        decision_request_index_ = selected_marker_;
        decision_request_value_ = audio_core::ReviewDecision::Rejected;
    }
    ImGui::SameLine();
    if (ImGui::Button("Reset", ImVec2(72, 0)) && can_review) {
        decision_request_index_ = selected_marker_;
        decision_request_value_ = audio_core::ReviewDecision::Pending;
    }
    ImGui::EndDisabled();

    ImGui::Dummy(ImVec2(0, 6));
    ImGui::Separator();
    ImGui::Dummy(ImVec2(0, 6));

    ImGui::TextDisabled("DETECTOR SETTINGS");
    ImGui::PushItemWidth(-1);
    ImGui::Text("Pause RMS threshold");
    slider_double("##prms", &pause_cfg_.rms_threshold, 0.001, 0.1, "%.4f");
    ImGui::Text("Pause min duration (s)");
    slider_double("##pdur", &pause_cfg_.min_duration_sec, 0.1, 3.0, "%.2f");
    ImGui::Text("Click spike ratio");
    slider_double("##cspk", &transient_cfg_.spike_ratio, 2.0, 12.0, "%.1f");
    ImGui::Text("Breath HF ratio");
    slider_double("##bhf", &breath_cfg_.hf_ratio_threshold, 0.3, 0.9, "%.2f");
    ImGui::Text("Clean attenuation");
    slider_double("##clean", &clean_cfg_.attenuation, 0.0, 1.0, "%.2f");
    ImGui::PopItemWidth();

    ImGui::Dummy(ImVec2(0, 6));
    ImGui::TextDisabled("CUT (Export Edited WAV)");
    ImGui::Checkbox("Cut pauses", &edit_cfg_.cut_pauses);
    ImGui::Checkbox("Cut clicks", &edit_cfg_.cut_clicks);
    ImGui::Checkbox("Cut breaths", &edit_cfg_.cut_breaths);
    ImGui::PushItemWidth(-1);
    ImGui::Text("Crossfade (ms)");
    slider_double("##xfade", &edit_cfg_.crossfade_ms, 0.0, 30.0, "%.1f");
    ImGui::PopItemWidth();

    ImGui::Dummy(ImVec2(0, 6));
    ImGui::Checkbox("Follow playhead", &follow_playhead_);
    ImGui::SameLine();
    if (ImGui::SmallButton("Reset view") && has_audio_) {
        view_start_sec_ = 0.0;
        view_end_sec_ = (std::min)(30.0, snap.duration);
    }

    ImGui::Dummy(ImVec2(0, 6));
    render_loudness_readout(snap);
    render_polish_panel(snap);

    ImGui::Dummy(ImVec2(0, 6));
    ImGui::Separator();
    ImGui::Dummy(ImVec2(0, 6));

    const auto legend = [](audio_core::MarkerType type, const char* label) {
        ImGui::ColorButton(label, marker_swatch(type),
                           ImGuiColorEditFlags_NoTooltip | ImGuiColorEditFlags_NoPicker, ImVec2(14, 14));
        ImGui::SameLine();
        ImGui::TextUnformatted(label);
    };

    ImGui::TextDisabled("MARKERS  (%d)", static_cast<int>(snap.markers.all().size()));
    int accepted = 0;
    int rejected = 0;
    for (const auto decision : snap.review) {
        if (decision == audio_core::ReviewDecision::Accepted) ++accepted;
        if (decision == audio_core::ReviewDecision::Rejected) ++rejected;
    }
    ImGui::TextDisabled("Review: %d accepted, %d rejected", accepted, rejected);
    legend(audio_core::MarkerType::Pause, "Pause");
    ImGui::SameLine(0, 16);
    legend(audio_core::MarkerType::Click, "Click");
    legend(audio_core::MarkerType::Breath, "Breath");

    ImGui::Dummy(ImVec2(0, 4));
    // Keep the list usable when the panels above are expanded; the sidebar
    // scrolls instead of squashing it.
    ImGui::BeginChild("marker_list", ImVec2(0, (std::max)(ImGui::GetContentRegionAvail().y, 220.0f)), true);
    if (snap.markers.all().empty()) {
        ImGui::TextDisabled("Run Analyze to detect events.");
    }
    for (int i = 0; i < static_cast<int>(snap.markers.all().size()); ++i) {
        const auto& m = snap.markers.all()[static_cast<std::size_t>(i)];
        ImGui::ColorButton("##c", marker_swatch(m.type),
                           ImGuiColorEditFlags_NoTooltip | ImGuiColorEditFlags_NoPicker, ImVec2(12, 12));
        ImGui::SameLine();
        if (ImGui::Selectable(
                (audio_core::marker_type_to_string(m.type) + "##" + std::to_string(i)).c_str(),
                selected_marker_ == i)) {
            selected_marker_ = i;
            const double len = (std::max)(0.5, (m.end_sec - m.start_sec) * 4.0);
            const double center = (m.start_sec + m.end_sec) * 0.5;
            view_start_sec_ = (std::max)(0.0, center - len * 0.5);
            view_end_sec_ = (std::min)(snap.duration, center + len * 0.5);
            playhead_sec_ = m.start_sec;
            follow_playhead_ = false;
        }
        if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
            preview_marker_request_ = i;
        }
        ImGui::SameLine();
        ImGui::TextDisabled("%.2f-%.2fs", m.start_sec, m.end_sec);
        if (i < static_cast<int>(snap.review.size())) {
            ImGui::SameLine();
            const auto decision = snap.review[static_cast<std::size_t>(i)];
            if (decision == audio_core::ReviewDecision::Accepted) {
                ImGui::TextColored(ImVec4(0.4f, 1.0f, 0.55f, 1.0f), "accepted");
            } else if (decision == audio_core::ReviewDecision::Rejected) {
                ImGui::TextColored(ImVec4(1.0f, 0.35f, 0.35f, 1.0f), "rejected");
            }
        }
        ImGui::SameLine(ImGui::GetContentRegionAvail().x - 22);
        if (ImGui::SmallButton(("x##rm" + std::to_string(i)).c_str())) {
            marker_remove_request_ = i;
        }
    }
    ImGui::EndChild();
}

void App::render_loudness_readout(const UiSnapshot& snap) {
    if (!ImGui::CollapsingHeader("LOUDNESS", ImGuiTreeNodeFlags_DefaultOpen)) {
        return;
    }
    const audio_core::PolishReport* report = snap.polish_report.get();
    if (!snap.source_stats && !report) {
        ImGui::TextDisabled("Run Analyze to measure loudness.");
        return;
    }
    // The report's "before" is the same source measurement, so it stands in
    // when a render exists but Analyze has not been run since loading.
    const audio_core::LoudnessStats& src =
        snap.source_stats ? snap.source_stats->loudness : report->loudness_before;

    const int cols = report ? 3 : 2;
    if (ImGui::BeginTable("##loudness", cols, ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_RowBg)) {
        ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthStretch, 1.4f);
        ImGui::TableSetupColumn("Source", ImGuiTableColumnFlags_WidthStretch, 1.0f);
        if (report) {
            ImGui::TableSetupColumn("Polished", ImGuiTableColumnFlags_WidthStretch, 1.0f);
        }
        ImGui::TableHeadersRow();

        const auto row = [&](const char* label, const std::string& before, const std::string& after) {
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(label);
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(before.c_str());
            if (report) {
                ImGui::TableNextColumn();
                ImGui::TextUnformatted(after.c_str());
            }
        };
        const auto lu = [](double v) {
            char buf[32];
            std::snprintf(buf, sizeof(buf), "%.1f", v);
            return std::string(buf);
        };
        row("Integrated LUFS", format_lufs(src.integrated_lufs),
            report ? format_lufs(report->loudness_after.integrated_lufs) : "");
        row("LRA (LU)", lu(src.loudness_range_lu), report ? lu(report->loudness_after.loudness_range_lu) : "");

        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        ImGui::TextUnformatted("True peak dBTP");
        ImGui::TableNextColumn();
        peak_cell(src.true_peak_dbtp);
        if (report) {
            ImGui::TableNextColumn();
            peak_cell(report->loudness_after.true_peak_dbtp);
        }
        ImGui::EndTable();
    }

    if (snap.source_stats) {
        const auto& clip = snap.source_stats->clipping;
        if (clip.regions.empty()) {
            ImGui::TextDisabled("No clipping detected");
        } else {
            ImGui::TextColored(kWarnColor, "Clipped: %.3f%% (%d regions)", clip.clipped_percent,
                               static_cast<int>(clip.regions.size()));
            help_tooltip("Clipped regions are drawn as red spans on the waveform. Enable Declip to repair them.");
        }
    }

    if (!report) {
        return;
    }
    ImGui::Dummy(ImVec2(0, 2));
    ImGui::TextDisabled("Last render");
    if (snap.polish_stale) {
        ImGui::SameLine();
        ImGui::TextColored(kWarnColor, "(stale)");
        help_tooltip("Settings or markers changed since this render. Click Render Polished again.");
    }
    if (report->stages_run.empty()) {
        ImGui::BulletText("No stages enabled (copy of the source)");
    }
    if (stage_ran(*report, "declip")) {
        ImGui::BulletText("Declip: %d region(s) repaired", report->clip_regions_repaired);
    }
    if (stage_ran(*report, "dehum")) {
        if (report->hum_detected) {
            ImGui::BulletText("Hum detected @ %.0f Hz, removed", report->hum_fundamental_hz);
        } else {
            ImGui::BulletText("No hum detected");
        }
    }
    if (stage_ran(*report, "highpass")) {
        ImGui::BulletText("Plosives suppressed: %d", report->plosives_suppressed);
    }
    if (stage_ran(*report, "repair_clicks")) {
        ImGui::BulletText("Clicks repaired: %d (%d skipped)", report->clicks_repaired, report->clicks_skipped);
    }
    if (stage_ran(*report, "denoise")) {
        ImGui::BulletText("Noise floor %.1f -> %.1f dBFS", report->noise_floor_before_dbfs,
                          report->noise_floor_after_dbfs);
    }
    if (stage_ran(*report, "deess")) {
        ImGui::BulletText("Sibilance events: %d", report->sibilance_events);
    }
    if (stage_ran(*report, "breaths:room_tone")) {
        ImGui::BulletText("Breaths filled with room tone: %d", report->breaths_filled);
    }
    if (stage_ran(*report, "breaths:attenuate")) {
        ImGui::BulletText("Breaths attenuated");
    }
    if (stage_ran(*report, "cuts")) {
        ImGui::BulletText("Cut %d region(s), %.2f s removed", report->regions_cut, report->removed_sec);
    }
    if (stage_ran(*report, "level")) {
        ImGui::BulletText("Leveler gain %+.1f .. %+.1f dB", report->leveler_min_gain_db,
                          report->leveler_max_gain_db);
    }
    if (stage_ran(*report, "normalize")) {
        ImGui::BulletText("Normalize gain %+.1f dB", report->normalize_gain_db);
    }
}

void App::render_polish_stages() {
    auto& p = polish_cfg_;
    if (ImGui::Button("Recommended", ImVec2(-1, 0))) {
        apply_recommended_polish(p);
    }
    help_tooltip("Enable the same stages as the CLI's --polish-all:\n"
                 "declip, dehum, high-pass, repair clicks, denoise, de-ess, leveler, normalize.");

    ImGui::TextDisabled("Stages (applied in this order)");
    ImGui::Checkbox("Declip", &p.declip);
    help_tooltip("Reconstruct clipped peaks.");
    ImGui::Checkbox("De-hum (50/60 Hz auto)", &p.dehum);
    ImGui::Checkbox("High-pass / plosives", &p.highpass);
    help_tooltip("Rumble high-pass plus plosive (p/b pop) suppression.");
    ImGui::Checkbox("Repair clicks", &p.repair_clicks);
    help_tooltip("Re-synthesise detected click markers (needs Analyze).");
    ImGui::Checkbox("Denoise", &p.denoise);

    ImGui::PushItemWidth(-1);
    if (p.denoise) {
        ImGui::Indent();
        ImGui::Text("Reduction (dB)");
        slider_double("##nr_db", &p.noise.reduction_db, 0.0, 30.0, "%.1f dB");
        ImGui::Unindent();
    }
    ImGui::Checkbox("De-ess", &p.deess);

    const char* breath_labels[] = {"Keep", "Attenuate", "Room tone"};
    int breath_idx = static_cast<int>(p.breath_mode);
    ImGui::Text("Breaths");
    if (ImGui::Combo("##breath_mode", &breath_idx, breath_labels, 3)) {
        p.breath_mode = static_cast<audio_core::BreathMode>(breath_idx);
    }
    help_tooltip("What to do with breath markers (needs Analyze).\n"
                 "Room tone replaces them with noise captured from the recording's pauses.");

    ImGui::Checkbox("Leveler", &p.level);
    help_tooltip("Slow automatic gain riding towards an even speech level.");
    ImGui::Checkbox("Normalize loudness", &p.normalize);
    if (p.normalize) {
        ImGui::Indent();
        ImGui::Text("Target");
        const int preset = lufs_custom_ ? -1 : lufs_preset_index(p.loudness.target_lufs);
        const char* preview = preset >= 0 ? kLufsPresets[preset].label : "Custom";
        if (ImGui::BeginCombo("##lufs_target", preview)) {
            for (int i = 0; i < kLufsPresetCount; ++i) {
                if (ImGui::Selectable(kLufsPresets[i].label, preset == i)) {
                    p.loudness.target_lufs = kLufsPresets[i].lufs;
                    lufs_custom_ = false;
                }
            }
            if (ImGui::Selectable("Custom", preset < 0)) {
                lufs_custom_ = true;
            }
            ImGui::EndCombo();
        }
        if (preset < 0) {
            if (ImGui::InputDouble("##lufs_custom", &p.loudness.target_lufs, 0.5, 1.0, "%.1f LUFS")) {
                p.loudness.target_lufs = std::clamp(p.loudness.target_lufs, -40.0, -5.0);
            }
        }
        ImGui::Text("True-peak ceiling");
        slider_double("##tp_ceiling", &p.loudness.true_peak_ceiling_dbtp, -6.0, 0.0, "%.1f dBTP");
        ImGui::Unindent();
    }

    ImGui::Checkbox("Apply cuts (CUT settings)", &polish_apply_cuts_);
    help_tooltip("Also remove the marker types ticked under CUT from the polished render.");
    ImGui::Text("Pause keep (s)");
    if (slider_double("##pause_keep", &edit_cfg_.pause_keep_sec, 0.0, 1.5, "%.2f s")) {
        std::lock_guard<std::mutex> lock(data_mutex_);
        edited_cache_dirty_ = true;
    }
    help_tooltip("When cutting pauses, shorten them to this length instead of removing them.\n"
                 "Used by the polished render and Export Edited WAV.");
    ImGui::PopItemWidth();
}

void App::render_polish_actions(const UiSnapshot& snap) {
    const bool busy = analyzing_ || polishing_;
    ImGui::BeginDisabled(!has_audio_ || busy);
    if (ImGui::Button("Render Polished", ImVec2(-1, 0))) {
        run_polish();
    }
    ImGui::EndDisabled();
    if (has_audio_ && snap.markers.all().empty() && !snap.source_stats) {
        ImGui::TextDisabled("Tip: Analyze first so clicks, breaths\nand pauses can be repaired.");
    }
    if (snap.polished_sec > 0.0) {
        ImGui::TextDisabled("Rendered %.2f s", snap.polished_sec);
        if (snap.polish_stale) {
            ImGui::SameLine();
            ImGui::TextColored(kWarnColor, "- stale");
        } else {
            ImGui::SameLine();
            ImGui::TextColored(kGoodColor, "- up to date");
        }
    }

    ImGui::BeginDisabled(snap.polished_sec <= 0.0 || busy);
    if (ImGui::Button("Export Polished WAV", ImVec2(-1, 0))) {
        export_polished_wav();
    }
    if (ImGui::Button("Export MP3...", ImVec2(-1, 0))) {
        if (mp3_.title[0] == '\0') {
            copy_to_buffer(mp3_.title, std::filesystem::path(file_path_).stem().string());
        }
        open_mp3_popup_ = true;
    }
    ImGui::EndDisabled();
}

void App::render_polish_panel(const UiSnapshot& snap) {
    if (!ImGui::CollapsingHeader("POLISH (repair + master)")) {
        return;
    }
    render_polish_stages();
    ImGui::Dummy(ImVec2(0, 4));
    render_polish_actions(snap);
}

void App::render_mp3_popup() {
    if (open_mp3_popup_) {
        ImGui::OpenPopup("Export MP3");
        open_mp3_popup_ = false;
    }
    ImGui::SetNextWindowSize(ImVec2(540, 0), ImGuiCond_Appearing);
    if (!ImGui::BeginPopupModal("Export MP3", nullptr, ImGuiWindowFlags_NoSavedSettings)) {
        return;
    }
    ImGui::TextDisabled("Encodes the last polished render (mono CBR, ID3v2.3 tags).");
    ImGui::Dummy(ImVec2(0, 2));

    const float label_w = 90.0f;
    const auto label = [&](const char* text) {
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted(text);
        ImGui::SameLine(label_w);
    };
    const float browse_w = 80.0f;
    ImGui::PushItemWidth(-1);
    label("Title");
    ImGui::InputText("##mp3_title", mp3_.title, sizeof(mp3_.title));
    label("Artist");
    ImGui::InputText("##mp3_artist", mp3_.artist, sizeof(mp3_.artist));
    label("Album");
    ImGui::InputText("##mp3_album", mp3_.album, sizeof(mp3_.album));
    label("Year");
    ImGui::InputText("##mp3_year", mp3_.year, sizeof(mp3_.year), ImGuiInputTextFlags_CharsDecimal);
    ImGui::PopItemWidth();

    label("Cover");
    ImGui::SetNextItemWidth(-browse_w - ImGui::GetStyle().ItemSpacing.x);
    ImGui::InputTextWithHint("##mp3_cover", "optional JPEG/PNG", mp3_.cover_path, sizeof(mp3_.cover_path));
    ImGui::SameLine();
    if (ImGui::Button("Browse##cover", ImVec2(browse_w, 0))) {
        const auto path = open_cover_dialog();
        if (!path.empty()) {
            copy_to_buffer(mp3_.cover_path, path);
        }
    }
    label("Chapters");
    ImGui::SetNextItemWidth(-browse_w - ImGui::GetStyle().ItemSpacing.x);
    ImGui::InputTextWithHint("##mp3_chapters", "optional .json / .txt", mp3_.chapters_path,
                             sizeof(mp3_.chapters_path));
    ImGui::SameLine();
    if (ImGui::Button("Browse##chapters", ImVec2(browse_w, 0))) {
        const auto path = open_chapters_dialog();
        if (!path.empty()) {
            copy_to_buffer(mp3_.chapters_path, path);
        }
    }

    label("Bitrate");
    const char* bitrate_labels[] = {"64 kbps", "96 kbps", "128 kbps", "192 kbps"};
    ImGui::SetNextItemWidth(140);
    ImGui::Combo("##mp3_bitrate", &mp3_.bitrate_index, bitrate_labels, 4);

    ImGui::Dummy(ImVec2(0, 4));
    if (ImGui::Button("Export...", ImVec2(120, 0))) {
        ImGui::CloseCurrentPopup();
        export_polished_mp3();
    }
    ImGui::SameLine();
    if (ImGui::Button("Cancel", ImVec2(120, 0))) {
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
}

void App::render_plots(const UiSnapshot& snap) {
    if (!has_audio_) {
        const ImVec2 avail = ImGui::GetContentRegionAvail();
        ImGui::SetCursorPos(ImVec2(ImGui::GetCursorPosX() + avail.x * 0.5f - 150,
                                   ImGui::GetCursorPosY() + avail.y * 0.5f - 20));
        ImGui::BeginGroup();
        ImGui::TextDisabled("Open an audio file to begin.");
        ImGui::TextDisabled("%s supported.", audio_core::SupportedFormats::display_list().c_str());
        ImGui::EndGroup();
        return;
    }

    if (follow_playhead_) {
        const double span = view_end_sec_ - view_start_sec_;
        const double play = playhead_sec_.load();
        view_start_sec_ = (std::max)(0.0, play - span * 0.5);
        view_end_sec_ = view_start_sec_ + span;
    }

    const double play_x = playhead_sec_.load();
    const auto draw_markers = [&](double y_lo, double y_hi) {
        for (const auto& m : snap.markers.all()) {
            if (m.end_sec < view_start_sec_ || m.start_sec > view_end_sec_) {
                continue;
            }
            const auto c = marker_color(m.type);
            const double xs_fill[2] = {m.start_sec, m.end_sec};
            const double ys_lo[2] = {y_lo, y_lo};
            const double ys_hi[2] = {y_hi, y_hi};
            ImPlot::PlotShaded("##marker", xs_fill, ys_lo, ys_hi, 2,
                               ImPlotSpec(ImPlotProp_FillColor, c, ImPlotProp_FillAlpha, c.w));
        }
    };
    const auto draw_playhead = [&](double y_lo, double y_hi) {
        const double px[2] = {play_x, play_x};
        const double py[2] = {y_lo, y_hi};
        ImPlot::PlotLine("##playhead", px, py, 2,
                         ImPlotSpec(ImPlotProp_LineColor, ImVec4(1.0f, 1.0f, 1.0f, 0.9f)));
    };
    const auto seek_if_clicked = [&]() {
        if (ImPlot::IsPlotHovered() && ImGui::IsMouseClicked(ImGuiMouseButton_Left) &&
            ImGui::GetIO().KeyShift) {
            const double x = ImPlot::GetPlotMousePos().x;
            playhead_sec_ = (std::max)(0.0, (std::min)(snap.duration, x));
        }
    };

    const float avail_h = ImGui::GetContentRegionAvail().y;
    const float gap = 6.0f;
    const float wave_h = avail_h * 0.34f;
    const float rms_h = avail_h * 0.18f;
    const float score_h = avail_h * 0.16f;
    const float spec_h = avail_h - wave_h - rms_h - score_h - gap * 3.0f;

    const ImPlotAxisFlags x_link = ImPlotAxisFlags_None;

    // Waveform
    if (ImPlot::BeginPlot("Waveform##wave", ImVec2(-1, wave_h),
                          ImPlotFlags_NoMouseText)) {
        ImPlot::SetupAxes(nullptr, "Amplitude", x_link, ImPlotAxisFlags_Lock);
        ImPlot::SetupAxisLinks(ImAxis_X1, &view_start_sec_, &view_end_sec_);
        ImPlot::SetupAxisLimits(ImAxis_Y1, -1.05, 1.05, ImGuiCond_Always);

        const int start_idx = (std::max)(0, static_cast<int>(view_start_sec_ * snap.audio->sample_rate));
        const int end_idx = (std::min)(static_cast<int>(snap.audio->samples.size()),
                                       static_cast<int>(view_end_sec_ * snap.audio->sample_rate));
        const int step = (std::max)(1, (end_idx - start_idx) / 4000);

        std::vector<double> xs;
        std::vector<double> ys;
        xs.reserve(4096);
        ys.reserve(4096);
        for (int i = start_idx; i < end_idx; i += step) {
            xs.push_back(static_cast<double>(i) / snap.audio->sample_rate);
            ys.push_back(snap.audio->samples[static_cast<std::size_t>(i)]);
        }

        draw_markers(-1.05, 1.05);
        if (snap.source_stats) {
            for (const auto& r : snap.source_stats->clipping.regions) {
                if (r.end_sec < view_start_sec_ || r.start_sec > view_end_sec_) {
                    continue;
                }
                // Clip runs are only a few ms; keep them visible when zoomed out.
                const double min_w = (view_end_sec_ - view_start_sec_) * 0.002;
                const double mid = (r.start_sec + r.end_sec) * 0.5;
                const double half = (std::max)((r.end_sec - r.start_sec) * 0.5, min_w * 0.5);
                const double xs_fill[2] = {mid - half, mid + half};
                const double ys_lo[2] = {-1.05, -1.05};
                const double ys_hi[2] = {1.05, 1.05};
                ImPlot::PlotShaded("##clip", xs_fill, ys_lo, ys_hi, 2,
                                   ImPlotSpec(ImPlotProp_FillColor, kClipSpanColor, ImPlotProp_FillAlpha,
                                              kClipSpanColor.w));
            }
        }
        if (!xs.empty()) {
            ImPlot::PlotLine("waveform", xs.data(), ys.data(), static_cast<int>(xs.size()),
                             ImPlotSpec(ImPlotProp_LineColor, ImVec4(0.45f, 0.78f, 1.0f, 1.0f)));
        }
        draw_playhead(-1.05, 1.05);
        seek_if_clicked();
        ImPlot::EndPlot();
    }

    ImGui::Dummy(ImVec2(0, gap - ImGui::GetStyle().ItemSpacing.y));

    // RMS envelope
    if (ImPlot::BeginPlot("RMS Envelope##rms", ImVec2(-1, rms_h), ImPlotFlags_NoMouseText)) {
        ImPlot::SetupAxes(nullptr, "RMS", x_link, ImPlotAxisFlags_AutoFit);
        ImPlot::SetupAxisLinks(ImAxis_X1, &view_start_sec_, &view_end_sec_);

        std::vector<double> tx;
        std::vector<double> ry;
        for (const auto& f : snap.rms) {
            tx.push_back(f.time_sec);
            ry.push_back(f.rms);
        }
        if (!tx.empty()) {
            ImPlot::PlotLine("rms", tx.data(), ry.data(), static_cast<int>(tx.size()),
                             ImPlotSpec(ImPlotProp_LineColor, ImVec4(0.6f, 0.9f, 0.6f, 1.0f)));
        }
        ImPlot::DragLineY(0, &pause_cfg_.rms_threshold, ImVec4(1.0f, 0.4f, 0.4f, 1.0f), 1.5f);
        draw_playhead(0.0, 1.0);
        ImPlot::EndPlot();
    }

    ImGui::Dummy(ImVec2(0, gap - ImGui::GetStyle().ItemSpacing.y));

    // Composite score
    if (ImPlot::BeginPlot("Composite Score##score", ImVec2(-1, score_h), ImPlotFlags_NoMouseText)) {
        ImPlot::SetupAxes(nullptr, "Score", x_link, ImPlotAxisFlags_Lock);
        ImPlot::SetupAxisLinks(ImAxis_X1, &view_start_sec_, &view_end_sec_);
        ImPlot::SetupAxisLimits(ImAxis_Y1, 0.0, 1.05, ImGuiCond_Always);

        std::vector<double> sx;
        std::vector<double> sy;
        for (const auto& s : snap.scores) {
            sx.push_back(s.time_sec);
            sy.push_back(s.score);
        }
        if (!sx.empty()) {
            ImPlot::PlotBars("score", sx.data(), sy.data(), static_cast<int>(sx.size()), 0.045,
                             ImPlotSpec(ImPlotProp_FillColor, ImVec4(1.0f, 0.55f, 0.3f, 0.9f)));
        }
        draw_playhead(0.0, 1.05);
        ImPlot::EndPlot();
    }

    ImGui::Dummy(ImVec2(0, gap - ImGui::GetStyle().ItemSpacing.y));

    // Spectrogram
    if (ImPlot::BeginPlot("Spectrogram##spec", ImVec2(-1, (std::max)(spec_h, 80.0f)),
                          ImPlotFlags_NoMouseText)) {
        ImPlot::SetupAxes("Time (s)", "Freq (Hz)", x_link, ImPlotAxisFlags_Lock);
        ImPlot::SetupAxisLinks(ImAxis_X1, &view_start_sec_, &view_end_sec_);

        const double max_hz = snap.spec && snap.spec->cols > 0 ? snap.spec->max_hz : 1.0;
        ImPlot::SetupAxisLimits(ImAxis_Y1, 0.0, max_hz, ImGuiCond_Always);
        if (snap.spec && snap.spec->cols > 0) {
            const auto& img = *snap.spec;
            // Column-major storage makes the visible time range one contiguous
            // slice, so only on-screen columns are submitted each frame.
            const int c0 = std::clamp(static_cast<int>(std::floor(view_start_sec_ / img.col_sec)), 0, img.cols - 1);
            const int c1 = std::clamp(static_cast<int>(std::ceil(view_end_sec_ / img.col_sec)), c0 + 1, img.cols);
            ImPlot::PushColormap(ImPlotColormap_Viridis);
            ImPlot::PlotHeatmap("spec", img.values.data() + static_cast<std::size_t>(c0) * img.rows, img.rows,
                                c1 - c0, img.min_v, img.max_v, nullptr,
                                ImPlotPoint(c0 * img.col_sec, 0.0), ImPlotPoint(c1 * img.col_sec, img.max_hz),
                                ImPlotSpec(ImPlotProp_Flags, ImPlotHeatmapFlags_ColMajor));
            ImPlot::PopColormap();
        }
        draw_playhead(0.0, max_hz);
        ImPlot::EndPlot();
    }
}

void App::render_ui() {
    UiSnapshot snap;
    int preview_request = -1;
    {
        std::lock_guard<std::mutex> lock(data_mutex_);
        if (marker_remove_request_ >= 0 &&
            marker_remove_request_ < static_cast<int>(markers_.all().size())) {
            auto updated = markers_.all();
            updated.erase(updated.begin() + marker_remove_request_);
            markers_ = {};
            markers_.merge(updated);
            if (marker_remove_request_ < static_cast<int>(review_decisions_.size())) {
                review_decisions_.erase(review_decisions_.begin() + marker_remove_request_);
            }
            if (selected_marker_ >= static_cast<int>(markers_.all().size())) {
                selected_marker_ = static_cast<int>(markers_.all().size()) - 1;
            }
            edited_cache_dirty_ = true;
            ++markers_revision_;
        }
        marker_remove_request_ = -1;
        preview_request = preview_marker_request_;
        preview_marker_request_ = -1;

        // Apply any pending review-decision change under the lock so it can never
        // race the analysis thread, which reassigns review_decisions_ wholesale.
        if (decision_request_index_ >= 0 &&
            decision_request_index_ < static_cast<int>(review_decisions_.size())) {
            review_decisions_[static_cast<std::size_t>(decision_request_index_)] =
                decision_request_value_;
            edited_cache_dirty_ = true;
            ++markers_revision_;
        }
        decision_request_index_ = -1;

        snap.audio = audio_;
        snap.markers = markers_;
        snap.rms = rms_frames_;
        snap.scores = score_frames_;
        snap.review = review_decisions_;
        snap.spec = spectrogram_;
        snap.source_stats = source_stats_;
        snap.polish_report = polish_report_;
        snap.duration = audio_->samples.empty()
                            ? 0.0
                            : static_cast<double>(audio_->samples.size()) / audio_->sample_rate;
        if (polished_audio_ && audio_->sample_rate > 0) {
            snap.polished_sec = static_cast<double>(polished_audio_->size()) / audio_->sample_rate;
            snap.polish_stale = polish_signature() != polished_signature_;
        }
    }
    if (preview_request >= 0) {
        preview_marker_at(preview_request);
    }

    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(vp->WorkPos);
    ImGui::SetNextWindowSize(vp->WorkSize);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                                   ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse |
                                   ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoNavFocus;
    ImGui::Begin("##app_root", nullptr, flags);

    render_toolbar();
    ImGui::Separator();
    ImGui::Dummy(ImVec2(0, 2));

    ImGui::BeginChild("##sidebar", ImVec2(300, 0), true);
    render_sidebar(snap);
    ImGui::EndChild();

    ImGui::SameLine();

    ImGui::BeginChild("##plots", ImVec2(0, 0), false);
    render_plots(snap);
    ImGui::EndChild();

    render_mp3_popup();

    ImGui::End();
    ImGui::PopStyleVar(2);
}

void App::process_frame() {
    glfwPollEvents();
    ImGui_ImplOpenGL3_NewFrame();
    ImGui_ImplGlfw_NewFrame();
    ImGui::NewFrame();
    render_ui();
    ImGui::Render();
    int w, h;
    glfwGetFramebufferSize(window_, &w, &h);
    glViewport(0, 0, w, h);
    glClearColor(0.1f, 0.1f, 0.12f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
    glfwSwapBuffers(window_);
}

void App::run() {
    while (window_ && !glfwWindowShouldClose(window_)) {
        process_frame();
    }
}
