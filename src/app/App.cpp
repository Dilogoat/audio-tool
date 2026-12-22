#include "AppCommon.hpp"

#include "Icons.hpp"
#include "Screenshot.hpp"

#include "audio_core/Formats.hpp"
#include "audio_core/Loudness.hpp"
#include "audio_core/Repair.hpp"

#include <GLFW/glfw3.h>
#include <imgui.h>
#include <imgui_impl_glfw.h>
#include <imgui_impl_opengl3.h>
#include <imgui_internal.h>
#include <implot.h>
#include <portaudio.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <complex>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <iostream>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <commdlg.h>
#include <objbase.h>
#include <shlobj.h>
#endif

namespace fs = std::filesystem;
using theme::px;

// ---------------------------------------------------------------------------
// Shared helpers (AppCommon.hpp)

namespace app {
namespace {

#ifdef _WIN32
// The common file dialog must run in a single-threaded COM apartment (STA).
// PortAudio's Pa_Initialize() puts the main thread into an MTA, which makes the
// Explorer dialog fail to enumerate files (only folders appear). Running the
// dialog on a dedicated STA thread avoids that conflict.
std::string run_file_dialog(bool save, const char* filter, const char* title, const char* default_name,
                            const char* default_ext) {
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

}  // namespace

std::string open_audio_dialog(const char* title) {
#ifdef _WIN32
    static const std::string open_filter = audio_core::SupportedFormats::win32_open_filter();
    return run_file_dialog(false, open_filter.c_str(), title, nullptr, nullptr);
#else
    (void)title;
    return {};
#endif
}

std::string save_wav_dialog(const char* title, const std::string& default_name) {
#ifdef _WIN32
    return run_file_dialog(true, "WAV Files (*.wav)\0*.wav\0All Files (*.*)\0*.*\0\0", title, default_name.c_str(),
                           "wav");
#else
    (void)title;
    (void)default_name;
    return {};
#endif
}

std::string save_mp3_dialog(const std::string& default_name) {
#ifdef _WIN32
    return run_file_dialog(true, "MP3 Files (*.mp3)\0*.mp3\0All Files (*.*)\0*.*\0\0", "Export MP3",
                           default_name.c_str(), "mp3");
#else
    (void)default_name;
    return {};
#endif
}

std::string save_caption_dialog(const std::string& default_name, bool vtt) {
#ifdef _WIN32
    return vtt ? run_file_dialog(true, "WebVTT (*.vtt)\0*.vtt\0All Files (*.*)\0*.*\0\0", "Export Captions",
                                 default_name.c_str(), "vtt")
               : run_file_dialog(true, "SubRip (*.srt)\0*.srt\0All Files (*.*)\0*.*\0\0", "Export Captions",
                                 default_name.c_str(), "srt");
#else
    (void)default_name;
    (void)vtt;
    return {};
#endif
}

std::string open_cover_dialog() {
#ifdef _WIN32
    return run_file_dialog(false, "Images (*.jpg;*.jpeg;*.png)\0*.jpg;*.jpeg;*.png\0All Files (*.*)\0*.*\0\0",
                           "Cover Image", nullptr, nullptr);
#else
    return {};
#endif
}

std::string open_chapters_dialog() {
#ifdef _WIN32
    return run_file_dialog(false, "Chapters (*.json;*.txt)\0*.json;*.txt\0All Files (*.*)\0*.*\0\0",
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

std::string open_transcript_dialog() {
#ifdef _WIN32
    return run_file_dialog(false,
                           "Transcript (*.transcript.json)\0*.transcript.json\0"
                           "JSON Files (*.json)\0*.json\0All Files (*.*)\0*.*\0\0",
                           "Load Transcript", nullptr, nullptr);
#else
    return {};
#endif
}

std::string pick_folder_dialog(const char* title) {
#ifdef _WIN32
    std::string result;
    std::thread worker([&]() {
        const HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
        BROWSEINFOA bi{};
        bi.lpszTitle = title;
        bi.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE;
        if (PIDLIST_ABSOLUTE pidl = SHBrowseForFolderA(&bi)) {
            char path[MAX_PATH] = "";
            if (SHGetPathFromIDListA(pidl, path)) {
                result = path;
            }
            CoTaskMemFree(pidl);
        }
        if (SUCCEEDED(hr)) {
            CoUninitialize();
        }
    });
    worker.join();
    return result;
#else
    (void)title;
    return {};
#endif
}

bool slider_double(const char* id, double* value, double lo, double hi, const char* format) {
    return ImGui::SliderScalar(id, ImGuiDataType_Double, value, &lo, &hi, format);
}

bool slider_field(const char* label, double* value, double lo, double hi, const char* format, float label_w) {
    ImGui::PushID(label);
    theme::field_label(label, label_w);
    const float field_w = px(84.0f);
    const float avail = ImGui::GetContentRegionAvail().x;
    ImGui::SetNextItemWidth(std::max(px(60.0f), avail - field_w - ImGui::GetStyle().ItemSpacing.x));
    bool changed = slider_double("##s", value, lo, hi, "");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(field_w);
    ImGui::PushFont(theme::fonts().mono, theme::kMonoSize);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(px(8), ImGui::GetStyle().FramePadding.y));
    if (ImGui::InputScalar("##v", ImGuiDataType_Double, value, nullptr, nullptr, format)) {
        *value = std::clamp(*value, lo, hi);
        changed = true;
    }
    ImGui::PopStyleVar();
    ImGui::PopFont();
    ImGui::PopID();
    return changed;
}

const LufsPreset kLufsPresets[3] = {
    {"-16 LUFS (podcast / Apple)", -16.0},
    {"-19 LUFS (mono podcast)", -19.0},
    {"-23 LUFS (EBU R128)", -23.0},
};

int lufs_preset_index(double lufs) {
    for (int i = 0; i < kLufsPresetCount; ++i) {
        if (std::abs(kLufsPresets[i].lufs - lufs) < 1e-6) {
            return i;
        }
    }
    return -1;
}

const int kMp3Bitrates[4] = {64, 96, 128, 192};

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
    std::snprintf(buf, sizeof(buf), "%+.2f", v);
    return buf;
}

bool stage_ran(const audio_core::PolishReport& report, const char* stage) {
    return std::find(report.stages_run.begin(), report.stages_run.end(), stage) != report.stages_run.end();
}

void apply_recommended_polish(audio_core::PolishConfig& p) {
    p.declip = p.dehum = p.highpass = p.repair_clicks = p.denoise = p.deess = p.level = p.normalize = true;
}

bool text_input_active() { return ImGui::GetIO().WantTextInput; }

std::string rate_label(int sample_rate) {
    char buf[32];
    if (sample_rate % 1000 == 0) {
        std::snprintf(buf, sizeof(buf), "%d kHz", sample_rate / 1000);
    } else {
        std::snprintf(buf, sizeof(buf), "%.1f kHz", sample_rate / 1000.0);
    }
    return buf;
}

}  // namespace app

// ---------------------------------------------------------------------------

App::App(LaunchOptions options) : options_(std::move(options)) {
    screenshot_mode_ = !options_.screenshot_path.empty();
}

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
    if (screenshot_mode_) {
        // Never shown: frames go to an off-screen framebuffer.
        glfwWindowHint(GLFW_VISIBLE, GLFW_FALSE);
        glfwWindowHint(GLFW_FOCUS_ON_SHOW, GLFW_FALSE);
    } else {
        glfwWindowHint(GLFW_SCALE_TO_MONITOR, GLFW_TRUE);
    }

    const int w = screenshot_mode_ ? options_.width : 1440;
    const int h = screenshot_mode_ ? options_.height : 900;
    window_ = glfwCreateWindow(w, h, "roomtone", nullptr, nullptr);
    if (!window_) {
        glfwTerminate();
        return false;
    }
    glfwSetWindowSizeLimits(window_, 960, 600, GLFW_DONT_CARE, GLFW_DONT_CARE);

    glfwMakeContextCurrent(window_);
    glfwSwapInterval(screenshot_mode_ ? 0 : 1);

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImPlot::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    if (screenshot_mode_) {
        io.IniFilename = nullptr;
    }
    // Ctrl+Tab cycles the workspaces instead of ImGui's window switcher.
    ImGui::GetCurrentContext()->ConfigNavWindowingKeyNext = 0;
    ImGui::GetCurrentContext()->ConfigNavWindowingKeyPrev = 0;
    theme::load_fonts();
    update_dpi();

    // Spectrogram ramp: ground -> indigo -> lilac -> white (sequential, never
    // coral or cyan). Composite heat: coral fading in over the panel.
    const ImVec4 spec_ramp[] = {theme::vec(theme::kGround), theme::vec(0x1B1D45), theme::vec(0x3A3A9A),
                                theme::vec(theme::kPause),  theme::vec(theme::kBreath), theme::vec(0xFFFFFF)};
    ImPlot::AddColormap("roomtone-spectrogram", spec_ramp, 6, false);

    ImGui_ImplGlfw_InitForOpenGL(window_, true);
    ImGui_ImplOpenGL3_Init("#version 330");
    icons::init();

    if (!screenshot_mode_ && Pa_Initialize() != paNoError) {
        std::cerr << "PortAudio init failed\n";
    }

    // Launch actions (also used by the screenshot mode).
    if (!options_.session_path.empty()) {
        load_session_path(options_.session_path);
    } else if (!options_.open_path.empty()) {
        open_audio_path(options_.open_path);
    }
    if (!options_.transcript_path.empty()) {
        load_transcript(options_.transcript_path, false);
    }
    if (!options_.sync_paths.empty()) {
        set_sync_reference(options_.sync_paths.front());
        for (std::size_t i = 1; i < options_.sync_paths.size(); ++i) {
            add_sync_track(options_.sync_paths[i]);
        }
    }
    if (options_.tab == "polish") workspace_ = Workspace::Polish;
    if (options_.tab == "transcript") workspace_ = Workspace::Transcript;
    if (options_.tab == "sync") workspace_ = Workspace::Sync;
    if ((options_.analyze || options_.polish) && has_audio_) {
        run_analysis();
    }
    if (options_.sync_paths.size() >= 2) {
        run_sync();
    }
    return true;
}

void App::update_dpi() {
    float scale = options_.scale;
    if (scale <= 0.0f) {
        float sx = 1.0f, sy = 1.0f;
        if (window_) {
            glfwGetWindowContentScale(window_, &sx, &sy);
        }
        scale = sx > 0.0f ? sx : 1.0f;
    }
    if (std::abs(scale - dpi_scale_) > 1e-3f || ImGui::GetStyle().FontSizeBase != theme::kUiSize) {
        dpi_scale_ = scale;
        theme::apply_style(scale);
    }
}

void App::shutdown() {
    stop_playback();
    if (analysis_thread_.joinable()) {
        analysis_thread_.join();
    }
    if (polish_thread_.joinable()) {
        polish_thread_.join();
    }
    if (sync_thread_.joinable()) {
        sync_thread_.join();
    }
    if (!window_) {
        return;  // already shut down (shutdown() runs again from the destructor)
    }

    screenshot::release();
    icons::shutdown();
    ImPlot::DestroyContext();
    ImGui_ImplOpenGL3_Shutdown();
    ImGui_ImplGlfw_Shutdown();
    ImGui::DestroyContext();

    glfwDestroyWindow(window_);
    window_ = nullptr;
    glfwTerminate();
    if (!screenshot_mode_) {
        Pa_Terminate();
    }
}

void App::set_status(const std::string& message) {
    std::lock_guard<std::mutex> lock(data_mutex_);
    status_message_ = message;
}

void App::set_error(const std::string& message) {
    std::lock_guard<std::mutex> lock(data_mutex_);
    status_error_ = message;
}

// ---------------------------------------------------------------------------
// Analysis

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

            // Transcript-based markers (fillers / repeats) do not come from the
            // acoustic detectors; carry them over so re-analysis keeps them.
            std::vector<audio_core::Marker> transcript_markers;
            for (const auto& sm : prior.markers) {
                if (sm.marker.type == audio_core::MarkerType::Filler ||
                    sm.marker.type == audio_core::MarkerType::Repeat) {
                    transcript_markers.push_back(sm.marker);
                }
            }
            if (!transcript_markers.empty()) {
                result.markers.merge(transcript_markers);
                result.markers.sort_by_time();
            }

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

// ---------------------------------------------------------------------------
// Playback

void App::start_playback_segment(double start_sec, double end_sec) {
    if (!has_audio_ || screenshot_mode_) {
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
            status_error_ = "No polished render yet: click Render polished first";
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
    double from = playhead_sec_.load();
    if (from >= end - 0.05) {
        from = 0.0;
    }
    start_playback_segment(from, end);
}

void App::toggle_playback() {
    if (playing_) {
        stop_playback();
    } else {
        start_playback();
    }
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
        duration = audio_->samples.empty() ? 0.0
                                           : static_cast<double>(audio_->samples.size()) / audio_->sample_rate;
    }
    const auto& m = local_markers[static_cast<std::size_t>(index)];
    // 1 s pre-roll and post-roll around the marker.
    const double start = (std::max)(0.0, m.start_sec - 1.0);
    const double end = (std::min)(duration, m.end_sec + 1.0);
    start_playback_segment(start, end);
}

void App::stop_playback() {
    playing_ = false;
    if (playback_thread_.joinable()) {
        playback_thread_.join();
    }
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
    session.duration_sec =
        audio_->samples.empty() ? 0.0 : static_cast<double>(audio_->samples.size()) / audio_->sample_rate;
    session.sample_rate = audio_->sample_rate;
    session.config = current_config();
    const auto& all = markers_.all();
    session.markers.reserve(all.size());
    for (std::size_t i = 0; i < all.size(); ++i) {
        const auto decision =
            i < review_decisions_.size() ? review_decisions_[i] : audio_core::ReviewDecision::Pending;
        session.markers.push_back({all[i], decision, {}});
    }
    return session;
}

// ---------------------------------------------------------------------------
// Polish render + exports

void App::reset_polish_state() {
    source_stats_.reset();
    polished_audio_.reset();
    polish_report_.reset();
    polish_extras_.reset();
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
        sig["edit"] = {edit_cfg_.cut_pauses,   edit_cfg_.cut_clicks,   edit_cfg_.cut_breaths,
                       edit_cfg_.cut_fillers,  edit_cfg_.cut_repeats,  edit_cfg_.crossfade_ms,
                       edit_cfg_.pause_keep_sec};
    }
    return sig;
}

namespace {

// Short-term loudness (3 s windows, BS.1770 via measure_loudness) sampled at
// most ~600 times across the file, for the before/after curve only.
void short_term_curve(const std::vector<float>& samples, int sample_rate, double hop_sec, std::vector<double>& times,
                      std::vector<double>& lufs, bool fill_times) {
    const double duration = sample_rate > 0 ? static_cast<double>(samples.size()) / sample_rate : 0.0;
    const std::size_t win = static_cast<std::size_t>(3.0 * sample_rate);
    for (double t = 0.0; t + 3.0 <= duration + 1e-9; t += hop_sec) {
        const std::size_t a = static_cast<std::size_t>(t * sample_rate);
        const std::size_t b = (std::min)(samples.size(), a + win);
        std::vector<float> chunk(samples.begin() + static_cast<std::ptrdiff_t>(a),
                                 samples.begin() + static_cast<std::ptrdiff_t>(b));
        const auto stats = audio_core::measure_loudness(chunk, sample_rate);
        if (fill_times) {
            times.push_back(t + 1.5);
        }
        lufs.push_back((std::max)(stats.integrated_lufs, -60.0));
    }
}

}  // namespace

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
            const auto t0 = std::chrono::steady_clock::now();
            auto result = audio_core::polish(audio->samples, audio->sample_rate, markers, cfg, clean,
                                             apply_cuts ? &edit : nullptr);
            const double render_sec =
                std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
            auto samples = std::make_shared<const std::vector<float>>(std::move(result.samples));
            auto report = std::make_shared<audio_core::PolishReport>(std::move(result.report));
            (void)render_sec;

            auto extras = std::make_shared<PolishExtras>();
            const double duration = static_cast<double>(audio->samples.size()) / audio->sample_rate;
            const double hop = (std::max)(1.0, duration / 600.0);
            short_term_curve(audio->samples, audio->sample_rate, hop, extras->times, extras->source_lufs, true);
            std::vector<double> unused;
            short_term_curve(*samples, audio->sample_rate, hop, unused, extras->polished_lufs, false);
            const auto clip = audio_core::detect_clipping(*samples, audio->sample_rate);
            extras->polished_clipped_percent = clip.clipped_percent;

            auto inputs = std::make_shared<PolishInputs>(PolishInputs{cfg, clean, edit, apply_cuts, markers});
            std::lock_guard<std::mutex> lock(data_mutex_);
            if (generation == audio_generation_) {
                polished_inputs_ = std::move(inputs);
                polished_audio_ = std::move(samples);
                polish_report_ = std::move(report);
                polish_extras_ = std::move(extras);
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
    if (polishing_) {
        return;
    }
    std::string stem;
    {
        std::lock_guard<std::mutex> lock(data_mutex_);
        if (!polished_audio_) {
            return;
        }
        stem = fs::path(file_path_).stem().string();
    }
    const auto path = app::save_wav_dialog("Export Polished Audio", stem + ".polished.wav");
    if (path.empty()) {
        return;
    }
    run_export(path, std::nullopt);
}

void App::run_export(const std::string& path,
                     std::optional<std::pair<audio_core::PodcastMetadata, audio_core::Mp3Config>> mp3) {
    std::shared_ptr<const std::vector<float>> polished;
    std::shared_ptr<const PolishInputs> inputs;
    int sample_rate = 0;
    int channels = 1;
    std::string source;
    {
        std::lock_guard<std::mutex> lock(data_mutex_);
        polished = polished_audio_;
        inputs = polished_inputs_;
        sample_rate = audio_->sample_rate;
        channels = audio_->source_channels;
        source = file_path_;
    }
    if (!polished) {
        return;
    }
    const bool stereo = channels == 2 && inputs;
    if (polish_thread_.joinable()) {
        polish_thread_.join();
    }
    polish_task_ = stereo ? "Rendering stereo" : (mp3 ? "Encoding MP3" : "Writing WAV");
    polishing_ = true;
    polish_thread_ = std::thread([this, path, polished, inputs, sample_rate, stereo, source, mp3 = std::move(mp3)]() {
        try {
            if (stereo) {
                auto loaded = audio_core::AudioFile::load_channels(source);
                auto render = audio_core::polish_channels(std::move(loaded.channels), loaded.sample_rate, inputs->markers,
                                                          inputs->cfg, inputs->clean,
                                                          inputs->apply_cuts ? &inputs->edit : nullptr);
                if (mp3) {
                    audio_core::export_mp3_channels(path, render.channels, loaded.sample_rate, mp3->first, mp3->second);
                } else {
                    audio_core::AudioFile::save_channels(path, render.channels, loaded.sample_rate);
                }
            } else if (mp3) {
                audio_core::export_mp3(path, *polished, sample_rate, mp3->first, mp3->second);
            } else {
                audio_core::AudioFile::save_mono(path, *polished, sample_rate);
            }
            set_status("Wrote " + fs::path(path).filename().string() + (stereo ? " (stereo)" : ""));
        } catch (const std::exception& ex) {
            std::lock_guard<std::mutex> lock(data_mutex_);
            status_error_ = std::string("Export failed: ") + ex.what();
        } catch (...) {
            std::lock_guard<std::mutex> lock(data_mutex_);
            status_error_ = "Export failed";
        }
        polishing_ = false;
    });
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
        stem = fs::path(file_path_).stem().string();
    }
    if (!polished) {
        return;
    }
    std::string path = mp3_.save_path;
    if (path.empty()) {
        path = app::save_mp3_dialog(stem + ".polished.mp3");
    }
    if (path.empty()) {
        return;
    }

    audio_core::PodcastMetadata meta;
    meta.title = mp3_.title[0] ? mp3_.title : stem;
    meta.artist = mp3_.artist;
    meta.album = mp3_.album;
    meta.year = mp3_.year;
    meta.cover_image_path = mp3_.cover_path;
    // Chapters come from the dialog's editable table ("mm:ss.mmm" or
    // "hh:mm:ss.mmm" starts). Rows without a title are skipped.
    for (const auto& row : mp3_.chapters) {
        if (!row.title[0]) {
            continue;
        }
        double parts[3] = {0, 0, 0};
        int n = 0;
        std::string field;
        const std::string text = row.start;
        for (std::size_t i = 0; i <= text.size(); ++i) {
            if (i == text.size() || text[i] == ':') {
                if (n < 3) parts[n++] = std::atof(field.c_str());
                field.clear();
            } else {
                field += text[i];
            }
        }
        double sec = 0.0;
        for (int i = 0; i < n; ++i) sec = sec * 60.0 + parts[i];
        audio_core::Chapter ch;
        ch.start_sec = sec;
        ch.title = row.title;
        meta.chapters.push_back(ch);
    }
    std::sort(meta.chapters.begin(), meta.chapters.end(),
              [](const audio_core::Chapter& a, const audio_core::Chapter& b) { return a.start_sec < b.start_sec; });
    audio_core::Mp3Config mp3cfg;
    mp3cfg.bitrate_kbps = app::kMp3Bitrates[std::clamp(mp3_.bitrate_index, 0, 3)];

    run_export(path, std::make_pair(std::move(meta), mp3cfg));
}

// ---------------------------------------------------------------------------
// Files

void App::open_audio() {
    const auto path = app::open_audio_dialog();
    if (!path.empty()) {
        open_audio_path(path);
    }
}

void App::open_audio_path(const std::string& path) {
    stop_playback();
    try {
        // Decode outside the lock; only the swap needs it.
        auto loaded = std::make_shared<const audio_core::AudioData>(audio_core::AudioFile::load(path));
        auto peaks = WavePeaks::build(std::shared_ptr<const std::vector<float>>(loaded, &loaded->samples),
                                      loaded->sample_rate);
        {
            std::lock_guard<std::mutex> lock(data_mutex_);
            file_path_ = path;
            session_dir_.clear();
            audio_ = std::move(loaded);
            peaks_ = std::move(peaks);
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
        }
        mp3_ = Mp3Fields{};
        autodetect_transcript();
    } catch (const std::exception& ex) {
        set_error(std::string("Could not open file: ") + ex.what());
    }
}

void App::load_session() {
    const auto path = app::open_session_dialog();
    if (!path.empty()) {
        load_session_path(path);
    }
}

void App::load_session_path(const std::string& path) {
    stop_playback();
    try {
        const auto session = audio_core::load_session_json(path);
        // Load the referenced source audio before mutating any state, so a
        // moved/missing source leaves the current session untouched.
        auto loaded = std::make_shared<const audio_core::AudioData>(audio_core::AudioFile::load(session.source_path));
        auto peaks = WavePeaks::build(std::shared_ptr<const std::vector<float>>(loaded, &loaded->samples),
                                      loaded->sample_rate);

        {
            std::lock_guard<std::mutex> lock(data_mutex_);
            file_path_ = session.source_path;
            session_dir_ = fs::path(path).parent_path().string();
            audio_ = std::move(loaded);
            peaks_ = std::move(peaks);
            ++audio_generation_;
            has_audio_ = true;
            status_error_.clear();

            pause_cfg_ = session.config.pause;
            transient_cfg_ = session.config.transient;
            breath_cfg_ = session.config.breath;
            score_cfg_ = session.config.score;
            clean_cfg_ = session.config.clean;
            polish_cfg_ = session.config.polish;
            lufs_custom_ = app::lufs_preset_index(polish_cfg_.loudness.target_lufs) < 0;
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
        }
        mp3_ = Mp3Fields{};
        autodetect_transcript(fs::path(path).parent_path().string());
    } catch (const std::exception& ex) {
        set_error(std::string("Could not load session: ") + ex.what());
    }
}

void App::save_session() {
    if (!has_audio_) {
        return;
    }
    try {
        fs::path out;
        {
            std::lock_guard<std::mutex> lock(data_mutex_);
            out = fs::path(file_path_).replace_extension(".audiotool.json");
            audio_core::save_session_json(out.string(), build_session_snapshot());
        }
        char when[16] = "";
        const std::time_t now = std::time(nullptr);
        std::tm tm_now{};
#ifdef _WIN32
        localtime_s(&tm_now, &now);
#else
        localtime_r(&now, &tm_now);
#endif
        std::strftime(when, sizeof(when), "%H:%M", &tm_now);
        set_status("Session saved " + std::string(when) + " - " + out.filename().string());
    } catch (const std::exception& ex) {
        set_error(ex.what());
    }
}

void App::export_markers() {
    if (!has_audio_) {
        return;
    }
    try {
        std::string dir;
        {
            std::lock_guard<std::mutex> lock(data_mutex_);
            const auto stem = fs::path(file_path_).stem().string();
            dir = fs::path(file_path_).parent_path().string();
            const double duration =
                audio_->samples.empty() ? 0.0 : static_cast<double>(audio_->samples.size()) / audio_->sample_rate;
            const auto session = build_session_snapshot();
            const auto export_list = audio_core::exportable_markers(session);
            audio_core::export_all_marker_formats(dir, stem, export_list, duration, audio_->sample_rate);
            audio_core::Markers json_markers;
            json_markers.merge(export_list);
            json_markers.save_json((fs::path(dir) / (stem + ".markers.json")).string());
        }
        set_status("Markers exported to " + dir);
    } catch (const std::exception& ex) {
        set_error(ex.what());
    }
}

void App::export_cleaned_wav() {
    if (!has_audio_) {
        return;
    }
    const auto path =
        app::save_wav_dialog("Export Cleaned Audio", fs::path(file_path_).stem().string() + ".cleaned.wav");
    if (path.empty()) {
        return;
    }
    try {
        std::lock_guard<std::mutex> lock(data_mutex_);
        // Re-run cleaning over only the non-rejected markers so rejecting
        // a marker actually excludes its region from the exported audio.
        const auto session = build_session_snapshot();
        const auto markers = audio_core::exportable_markers(session);
        const auto cleaned =
            audio_core::SpectralCleaner{}.clean(audio_->samples, audio_->sample_rate, markers, clean_cfg_);
        audio_core::AudioFile::save_mono(path, cleaned, audio_->sample_rate);
        status_message_ = "Wrote " + fs::path(path).filename().string();
    } catch (const std::exception& ex) {
        set_error(ex.what());
    }
}

void App::export_edited_wav() {
    if (!has_audio_) {
        return;
    }
    const auto path =
        app::save_wav_dialog("Export Edited Audio", fs::path(file_path_).stem().string() + ".edited.wav");
    if (path.empty()) {
        return;
    }
    try {
        std::lock_guard<std::mutex> lock(data_mutex_);
        // Only cut non-rejected markers; a rejected marker must never be
        // physically removed from the exported edit.
        const auto session = build_session_snapshot();
        const auto markers = audio_core::exportable_markers(session);
        const auto edited = audio_core::apply_cuts(audio_->samples, audio_->sample_rate, markers, edit_cfg_);
        audio_core::AudioFile::save_mono(path, edited.samples, audio_->sample_rate);
        status_message_ = "Wrote " + fs::path(path).filename().string();
    } catch (const std::exception& ex) {
        set_error(ex.what());
    }
}

void App::seek_to(double sec, bool center_view) {
    double duration = 0.0;
    {
        std::lock_guard<std::mutex> lock(data_mutex_);
        duration = audio_->samples.empty() ? 0.0
                                           : static_cast<double>(audio_->samples.size()) / audio_->sample_rate;
    }
    sec = std::clamp(sec, 0.0, duration);
    const bool was_playing = playing_;
    if (was_playing) {
        stop_playback();
    }
    playhead_sec_ = sec;
    if (center_view) {
        const double span = view_end_sec_ - view_start_sec_;
        if (sec < view_start_sec_ || sec > view_end_sec_) {
            view_start_sec_ = std::clamp(sec - span * 0.5, 0.0, (std::max)(0.0, duration - span));
            view_end_sec_ = view_start_sec_ + span;
        }
    }
    if (was_playing) {
        start_playback();
    }
}

// ---------------------------------------------------------------------------
// Frame

void App::render_ui() {
    UiSnapshot snap;
    int preview_request = -1;
    {
        std::lock_guard<std::mutex> lock(data_mutex_);
        if (marker_remove_request_ >= 0 && marker_remove_request_ < static_cast<int>(markers_.all().size())) {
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
        if (decision_request_index_ >= 0 && decision_request_index_ < static_cast<int>(review_decisions_.size())) {
            review_decisions_[static_cast<std::size_t>(decision_request_index_)] = decision_request_value_;
            edited_cache_dirty_ = true;
            ++markers_revision_;
        }
        decision_request_index_ = -1;

        snap.audio = audio_;
        snap.peaks = peaks_;
        snap.markers = markers_;
        snap.rms = rms_frames_;
        snap.scores = score_frames_;
        snap.review = review_decisions_;
        snap.spec = spectrogram_;
        snap.source_stats = source_stats_;
        snap.polish_report = polish_report_;
        snap.polish_extras = polish_extras_;
        snap.error = status_error_;
        snap.duration =
            audio_->samples.empty() ? 0.0 : static_cast<double>(audio_->samples.size()) / audio_->sample_rate;
        if (polished_audio_ && audio_->sample_rate > 0) {
            snap.polished_sec = static_cast<double>(polished_audio_->size()) / audio_->sample_rate;
            snap.polish_stale = polish_signature() != polished_signature_;
        }
    }
    if (preview_request >= 0) {
        preview_marker_at(preview_request);
    }

    handle_shortcuts(snap);

    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(vp->WorkPos);
    ImGui::SetNextWindowSize(vp->WorkSize);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(px(8), px(8)));
    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
                                   ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoBringToFrontOnFocus |
                                   ImGuiWindowFlags_NoNavFocus | ImGuiWindowFlags_MenuBar |
                                   ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse;
    ImGui::Begin("##app_root", nullptr, flags);
    ImGui::PopStyleVar(4);

    render_menu_bar(snap);
    render_toolbar(snap);

    const float status_h = std::floor(ImGui::GetFrameHeight() + px(12));
    const ImVec2 avail = ImGui::GetContentRegionAvail();
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::BeginChild("##workspace", ImVec2(avail.x, avail.y - status_h), ImGuiChildFlags_None,
                      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    ImGui::PopStyleVar();
    switch (workspace_) {
        case Workspace::Review: render_review(snap); break;
        case Workspace::Polish: render_polish(snap); break;
        case Workspace::Transcript: render_transcript(snap); break;
        case Workspace::Sync: render_sync(); break;
    }
    ImGui::EndChild();
    render_status_bar(snap);

    render_mp3_popup(snap);
    render_shortcuts_popup();

    ImGui::End();
}

void App::render_menu_bar(const UiSnapshot& snap) {
    if (!ImGui::BeginMenuBar()) {
        return;
    }
    ImGuiWindow* win = ImGui::GetCurrentWindow();
    const ImRect bar = win->MenuBarRect();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddLine(ImVec2(bar.Min.x, bar.Max.y - 1), ImVec2(bar.Max.x, bar.Max.y - 1), theme::col(theme::kLine));

    // Wordmark.
    // Drawn without a layout item and skipped with a zero-height Dummy, so the
    // menus that follow keep the menu bar's own text baseline.
    const float wm_h = std::floor(px(20));
    const ImVec2 wm_pos(bar.Min.x + px(10), bar.Min.y + std::floor((bar.GetHeight() - wm_h) * 0.5f));
    const float wm_w = theme::draw_wordmark(dl, wm_pos, wm_h);
    ImGui::Dummy(ImVec2(std::max(0.0f, wm_pos.x + wm_w + px(10) - ImGui::GetCursorScreenPos().x), 0.0f));

    const bool busy = analyzing_ || polishing_;
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(px(4), px(6)));
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(px(8), px(6)));
    if (ImGui::BeginMenu("File")) {
        if (ImGui::MenuItem("Open audio...", "Ctrl+O", false, !busy)) open_audio();
        if (ImGui::MenuItem("Load session...", nullptr, false, !busy)) load_session();
        if (ImGui::MenuItem("Save session", "Ctrl+S", false, has_audio_)) save_session();
        ImGui::Separator();
        if (ImGui::MenuItem("Load transcript...", nullptr, false, has_audio_)) {
            const auto p = app::open_transcript_dialog();
            if (!p.empty()) load_transcript(p, false);
        }
        ImGui::Separator();
        if (ImGui::MenuItem("Export markers", "Ctrl+E", false, has_audio_)) export_markers();
        if (ImGui::MenuItem("Export cleaned WAV...", nullptr, false, has_audio_)) export_cleaned_wav();
        if (ImGui::MenuItem("Export edited WAV...", nullptr, false, has_audio_)) export_edited_wav();
        if (ImGui::MenuItem("Export polished WAV...", nullptr, false, snap.polished_sec > 0 && !busy))
            export_polished_wav();
        if (ImGui::MenuItem("Export MP3...", nullptr, false, snap.polished_sec > 0 && !busy)) open_mp3_dialog();
        ImGui::Separator();
        if (ImGui::MenuItem("Quit", "Alt+F4")) glfwSetWindowShouldClose(window_, GLFW_TRUE);
        ImGui::EndMenu();
    }
    if (ImGui::BeginMenu("Edit")) {
        const bool can = selected_marker_ >= 0 && selected_marker_ < static_cast<int>(snap.review.size());
        if (ImGui::MenuItem("Accept marker", "A", false, can))
            request_decision(selected_marker_, audio_core::ReviewDecision::Accepted);
        if (ImGui::MenuItem("Reject marker", "R", false, can))
            request_decision(selected_marker_, audio_core::ReviewDecision::Rejected);
        if (ImGui::MenuItem("Reset marker", "U", false, can))
            request_decision(selected_marker_, audio_core::ReviewDecision::Pending);
        if (ImGui::MenuItem("Delete marker", "Del", false, can)) marker_remove_request_ = selected_marker_;
        ImGui::EndMenu();
    }
    if (ImGui::BeginMenu("View")) {
        if (ImGui::MenuItem("Review", "Ctrl+Tab", workspace_ == Workspace::Review)) workspace_ = Workspace::Review;
        if (ImGui::MenuItem("Polish", nullptr, workspace_ == Workspace::Polish)) workspace_ = Workspace::Polish;
        if (ImGui::MenuItem("Transcript", nullptr, workspace_ == Workspace::Transcript))
            workspace_ = Workspace::Transcript;
        if (ImGui::MenuItem("Sync", nullptr, workspace_ == Workspace::Sync)) workspace_ = Workspace::Sync;
        ImGui::Separator();
        ImGui::MenuItem("Follow playhead", "F", &follow_playhead_);
        if (ImGui::MenuItem("Fit whole file", "Ctrl+0", false, has_audio_)) {
            view_start_sec_ = 0.0;
            view_end_sec_ = (std::max)(0.5, snap.duration);
        }
        ImGui::EndMenu();
    }
    if (ImGui::BeginMenu("Help")) {
        if (ImGui::MenuItem("Keyboard shortcuts", "F1")) show_shortcuts_ = true;
        ImGui::Separator();
        ImGui::TextDisabled("roomtone 0.3.0");
        ImGui::TextDisabled("Fonts: IBM Plex (SIL OFL 1.1)");
        ImGui::EndMenu();
    }
    ImGui::PopStyleVar(2);

    // Workspace tabs: full bar height, cyan underline on the active tab.
    ImGui::SameLine(0, px(20));
    const char* tab_names[] = {"Review", "Polish", "Transcript", "Sync"};
    for (int i = 0; i < 4; ++i) {
        const bool sel = static_cast<int>(workspace_) == i;
        ImGui::PushFont(sel ? theme::fonts().ui_bold : theme::fonts().ui, 0.0f);
        const ImVec2 ts = ImGui::CalcTextSize(tab_names[i]);
        const float w = ts.x + px(24);
        const ImVec2 p(ImGui::GetCursorScreenPos().x, bar.Min.y);
        ImGui::SetCursorScreenPos(p);
        ImGui::PushID(i);
        if (ImGui::InvisibleButton("##tab", ImVec2(w, bar.GetHeight() - 1))) {
            workspace_ = static_cast<Workspace>(i);
        }
        const bool hovered = ImGui::IsItemHovered();
        ImGui::PopID();
        theme::tooltip(tab_names[i], "Ctrl+Tab / Ctrl+Shift+Tab cycles workspaces");
        if (sel) {
            dl->AddRectFilled(p, ImVec2(p.x + w, bar.Max.y - 1), theme::col(theme::kField));
            dl->AddRectFilled(ImVec2(p.x, bar.Max.y - px(2)), ImVec2(p.x + w, bar.Max.y), theme::col(theme::kCyan));
        } else if (hovered) {
            dl->AddRectFilled(p, ImVec2(p.x + w, bar.Max.y - 1), theme::col(theme::kHover, 0.6f));
        }
        dl->AddText(ImVec2(p.x + px(12), bar.Min.y + std::floor((bar.GetHeight() - ts.y) * 0.5f)),
                    theme::col(sel ? theme::kText : theme::kText2), tab_names[i]);
        ImGui::PopFont();
        ImGui::SameLine(0, px(2));
    }

    // Busy indicator next to the tabs (like the design's "In progress" chip).
    if (analyzing_ || polishing_ || syncing_) {
        const char* task = analyzing_ ? "Analyzing" : polishing_ ? polish_task_ : sync_task_;
        char label[64];
        static const char kDots[][4] = {".", "..", "..."};
        std::snprintf(label, sizeof(label), "%s%s", task, kDots[static_cast<int>(ImGui::GetTime() * 3.0) % 3]);
        const ImVec2 bs = theme::badge_size("Encoding MP3...");
        ImGui::SetCursorScreenPos(
            ImVec2(ImGui::GetCursorScreenPos().x + px(10), bar.Min.y + std::floor((bar.GetHeight() - bs.y) * 0.5f)));
        theme::draw_badge(dl, ImGui::GetCursorScreenPos(), label, theme::BadgeKind::Warn);
        ImGui::Dummy(ImVec2(bs.x, 1));
    }

    // File info on the right, all in mono.
    if (has_audio_) {
        char info[512];
        std::snprintf(info, sizeof(info), "%s \xC2\xB7 %s \xC2\xB7 %s \xC2\xB7 %s",
                      fs::path(file_path_).filename().string().c_str(), app::rate_label(snap.audio->sample_rate).c_str(),
                      snap.audio->source_channels > 1 ? "mixed to mono" : "mono",
                      theme::timecode(snap.duration).c_str());
        ImGui::PushFont(theme::fonts().mono, theme::kMonoSmall);
        const ImVec2 ts = ImGui::CalcTextSize(info);
        const float x = bar.Max.x - ts.x - px(10);
        if (x > ImGui::GetCursorScreenPos().x + px(10)) {
            dl->AddText(ImVec2(x, bar.Min.y + std::floor((bar.GetHeight() - ts.y) * 0.5f)),
                        theme::col(theme::kText2), info);
        }
        ImGui::PopFont();
    }
    ImGui::EndMenuBar();
}

void App::render_toolbar(const UiSnapshot& snap) {
    const bool busy = analyzing_ || polishing_;
    const float pad_y = px(7);
    const float h = ImGui::GetFrameHeight() + pad_y * 2.0f;
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    const float w = ImGui::GetContentRegionAvail().x;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(p0, ImVec2(p0.x + w, p0.y + h), theme::col(theme::kPanel));
    dl->AddLine(ImVec2(p0.x, p0.y + h - 1), ImVec2(p0.x + w, p0.y + h - 1), theme::col(theme::kLine));
    ImGui::SetCursorScreenPos(ImVec2(p0.x + px(8), p0.y + pad_y));

    ImGui::BeginDisabled(busy);
    if (theme::button("Open")) open_audio();
    theme::tooltip("Open an audio file", "Ctrl+O");
    ImGui::SameLine();
    if (theme::button("Load session")) load_session();
    theme::tooltip("Open a .audiotool.json review session (from the GUI or the CLI)");
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::BeginDisabled(!has_audio_ || busy);
    if (theme::button("Analyze", {theme::ButtonKind::Primary})) run_analysis();
    theme::tooltip("Detect pauses, clicks and breaths and measure loudness. Review decisions are kept.");
    ImGui::EndDisabled();

    theme::toolbar_separator();
    ImGui::BeginDisabled(!has_audio_);
    if (theme::glyph_button("##play", playing_ ? theme::Glyph::Pause : theme::Glyph::Play,
                            playing_ ? "Pause" : "Play from the playhead", "Space", true)) {
        toggle_playback();
    }
    ImGui::SameLine();
    if (theme::glyph_button("##stop", theme::Glyph::Stop, "Stop", "K")) {
        stop_playback();
    }
    ImGui::EndDisabled();
    ImGui::SameLine(0, px(10));
    {
        ImGui::PushFont(theme::fonts().mono, 16.0f);
        ImGui::AlignTextToFramePadding();
        ImGui::SetCursorPosY(ImGui::GetCursorPosY() - px(1));
        ImGui::TextUnformatted(theme::timecode(playhead_sec_.load()).c_str());
        ImGui::PopFont();
    }
    theme::toolbar_separator();
    ImGui::AlignTextToFramePadding();
    theme::text_dim("Source");
    ImGui::SameLine();
    const char* sources[] = {"Original", "Cleaned", "Edited", "Polished"};
    const char* keys[] = {"1", "2", "3", "4"};
    int src = static_cast<int>(playback_source_);
    if (theme::segmented("##source", sources, 4, &src, keys)) {
        playback_source_ = static_cast<PlaybackSource>(src);
        stop_playback();
    }
    theme::tooltip("A/B source for playback and previews. Polished needs a render (Polish tab).", "1 2 3 4  \xC2\xB7  B toggles Original/Polished");

    // Right-aligned: export menu + save session.
    const float save_w = px(108);
    const float export_w = px(96);
    const float polish_w = px(90);
    const float right_x = p0.x + w - px(8) - save_w - export_w - polish_w - ImGui::GetStyle().ItemSpacing.x * 2.0f;
    if (right_x > ImGui::GetItemRectMax().x + px(16)) {
        ImGui::SameLine();
        ImGui::SetCursorScreenPos(ImVec2(right_x, p0.y + pad_y));
        if (theme::button("Polish...", {theme::ButtonKind::Default, nullptr, IconId::Leveler, polish_w})) {
            workspace_ = Workspace::Polish;
        }
        theme::tooltip("Open the polish chain (repair + master)", "Ctrl+R renders");
        ImGui::SameLine();
        ImGui::BeginDisabled(!has_audio_);
        if (theme::button("Export   ", {theme::ButtonKind::Default, nullptr, IconId::Count, export_w})) {
            ImGui::OpenPopup("##export_menu");
        }
        {
            const ImVec2 bmax = ImGui::GetItemRectMax();
            const ImVec2 bmin = ImGui::GetItemRectMin();
            const ImVec2 c(bmax.x - px(18), (bmin.y + bmax.y) * 0.5f);
            const float s = px(3.5f);
            ImGui::GetWindowDrawList()->AddTriangleFilled(ImVec2(c.x - s, c.y - s * 0.5f), ImVec2(c.x + s, c.y - s * 0.5f),
                                                          ImVec2(c.x, c.y + s * 0.6f), theme::col(theme::kText2));
        }
        ImGui::EndDisabled();
        if (ImGui::BeginPopup("##export_menu")) {
            if (ImGui::MenuItem("Markers (all formats)", "Ctrl+E")) export_markers();
            if (ImGui::MenuItem("Cleaned WAV...")) export_cleaned_wav();
            if (ImGui::MenuItem("Edited WAV...")) export_edited_wav();
            ImGui::Separator();
            if (ImGui::MenuItem("Polished WAV...", nullptr, false, snap.polished_sec > 0 && !busy))
                export_polished_wav();
            if (ImGui::MenuItem("MP3 with chapters...", nullptr, false, snap.polished_sec > 0 && !busy))
                open_mp3_dialog();
            ImGui::EndPopup();
        }
        ImGui::SameLine();
        ImGui::BeginDisabled(!has_audio_);
        if (theme::button("Save session", {theme::ButtonKind::Default, nullptr, IconId::Count, save_w})) {
            save_session();
        }
        theme::tooltip("Write <name>.audiotool.json next to the audio", "Ctrl+S");
        ImGui::EndDisabled();
    }
    ImGui::SetCursorScreenPos(ImVec2(p0.x, p0.y + h));
    ImGui::Dummy(ImVec2(0, 0));
}

void App::render_status_bar(const UiSnapshot& snap) {
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    const float w = ImGui::GetContentRegionAvail().x;
    const float h = ImGui::GetContentRegionAvail().y;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(p0, ImVec2(p0.x + w, p0.y + h), theme::col(theme::kPanel));
    dl->AddLine(p0, ImVec2(p0.x + w, p0.y), theme::col(theme::kLine));

    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(px(10), std::floor((h - ImGui::GetFrameHeight()) * 0.5f)));
    ImGui::BeginChild("##status", ImVec2(w, h), ImGuiChildFlags_AlwaysUseWindowPadding,
                      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    ImGui::PopStyleVar();
    if (workspace_ == Workspace::Review) {
        render_review_footer(snap);
    } else if (workspace_ == Workspace::Polish) {
        render_polish_footer(snap);
    }

    // Right side: error (coral, dismissable) or the last status message.
    std::string message;
    {
        std::lock_guard<std::mutex> lock(data_mutex_);
        message = status_message_;
    }
    const float right = ImGui::GetWindowContentRegionMax().x;
    if (!snap.error.empty()) {
        const float tw = ImGui::CalcTextSize(snap.error.c_str()).x;
        const float bw = ImGui::GetFrameHeight();
        const float x = std::max(ImGui::GetCursorPosX(), right - tw - bw - px(8));
        ImGui::SameLine(x);
        ImGui::AlignTextToFramePadding();
        theme::text_colored(theme::kCoral, "%s", snap.error.c_str());
        ImGui::SameLine();
        if (theme::glyph_button("##dismiss", theme::Glyph::Close, "Dismiss")) {
            std::lock_guard<std::mutex> lock(data_mutex_);
            status_error_.clear();
        }
    } else {
        if (message.empty()) {
            message = has_audio_ ? (snap.markers.all().empty() ? "Ready \xC2\xB7 run Analyze to detect events"
                                                                : "Ready")
                                 : "Open an audio file to begin";
        }
        const float tw = ImGui::CalcTextSize(message.c_str()).x;
        ImGui::SameLine(std::max(ImGui::GetCursorPosX() + px(12), right - tw));
        ImGui::AlignTextToFramePadding();
        theme::text_dim("%s", message.c_str());
    }
    ImGui::EndChild();
}

void App::render_shortcuts_popup() {
    if (show_shortcuts_) {
        ImGui::OpenPopup("Keyboard shortcuts");
        show_shortcuts_ = false;
    }
    ImGui::SetNextWindowSize(ImVec2(px(520), 0), ImGuiCond_Appearing);
    if (!ImGui::BeginPopupModal("Keyboard shortcuts", nullptr, ImGuiWindowFlags_NoSavedSettings)) {
        return;
    }
    struct Row {
        const char* keys;
        const char* what;
    };
    static const Row rows[] = {
        {"Space", "Play / pause"},
        {"J  K  L", "Back 5 s / stop / play"},
        {"\xE2\x86\x91  \xE2\x86\x93", "Previous / next marker (seeks + selects)"},
        {"A  R  U", "Accept / reject / reset marker (Transcript: cut / keep filler)"},
        {"Shift+A  Shift+R", "Accept / reject all visible markers of this type"},
        {"P", "Preview marker with 1 s pre-roll"},
        {"Del", "Delete marker"},
        {"1 2 3 4", "Source: Original / Cleaned / Edited / Polished"},
        {"B", "Toggle Original \xE2\x87\x84 Polished"},
        {"Z  Ctrl+0  F", "Zoom to marker / fit file / follow playhead"},
        {"Ctrl+O  Ctrl+S  Ctrl+E", "Open / save session / export markers"},
        {"Ctrl+R", "Render polished"},
        {"Ctrl+Tab", "Next workspace (Shift: previous)"},
        {"Tab  Shift+Tab", "Transcript: next / previous filler"},
        {"Ctrl+F", "Transcript: find"},
        {"Enter  Esc", "MP3 dialog: export / cancel"},
    };
    if (ImGui::BeginTable("##keys", 2, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH)) {
        ImGui::TableSetupColumn("Keys", ImGuiTableColumnFlags_WidthFixed, px(170));
        ImGui::TableSetupColumn("Action", ImGuiTableColumnFlags_WidthStretch);
        for (const auto& r : rows) {
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            theme::text_mono_colored(theme::kCyan, "%s", r.keys);
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(r.what);
        }
        ImGui::EndTable();
    }
    ImGui::Dummy(ImVec2(0, px(4)));
    theme::text_dim("Single-key shortcuts are off while a text field has focus.");
    if (theme::button("Close", {theme::ButtonKind::Default, "Esc", IconId::Count, px(100)}) ||
        ImGui::IsKeyPressed(ImGuiKey_Escape)) {
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
}

void App::request_decision(int index, audio_core::ReviewDecision decision) {
    if (index < 0) {
        return;
    }
    decision_request_index_ = index;
    decision_request_value_ = decision;
}

void App::handle_shortcuts(const UiSnapshot& snap) {
    if (screenshot_mode_ || app::text_input_active() || ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId)) {
        return;
    }
    ImGuiIO& io = ImGui::GetIO();
    const bool ctrl = io.KeyCtrl;
    const bool shift = io.KeyShift;
    const auto pressed = [](ImGuiKey key, bool repeat = false) { return ImGui::IsKeyPressed(key, repeat); };

    // Global.
    if (ctrl && pressed(ImGuiKey_Tab)) {
        int w = static_cast<int>(workspace_) + (shift ? 3 : 1);
        workspace_ = static_cast<Workspace>(w % 4);
        return;
    }
    if (ctrl && pressed(ImGuiKey_O) && !analyzing_ && !polishing_) {
        open_audio();
        return;
    }
    if (ctrl && pressed(ImGuiKey_S)) {
        save_session();
        return;
    }
    if (ctrl && pressed(ImGuiKey_E)) {
        export_markers();
        return;
    }
    if (ctrl && pressed(ImGuiKey_R)) {
        run_polish();
        return;
    }
    if (ctrl && pressed(ImGuiKey_0)) {
        view_start_sec_ = 0.0;
        view_end_sec_ = (std::max)(0.5, snap.duration);
        return;
    }
    if (ctrl && workspace_ == Workspace::Transcript && pressed(ImGuiKey_F)) {
        focus_find_ = true;
        return;
    }
    if (ctrl || io.KeyAlt || io.KeySuper) {
        return;
    }
    if (pressed(ImGuiKey_F1)) {
        show_shortcuts_ = true;
    }
    if (pressed(ImGuiKey_Space)) {
        toggle_playback();
    }
    if (pressed(ImGuiKey_K)) {
        stop_playback();
    }
    if (pressed(ImGuiKey_L)) {
        start_playback();
    }
    if (pressed(ImGuiKey_J, true)) {
        seek_to(playhead_sec_.load() - 5.0, true);
    }
    for (int i = 0; i < 4; ++i) {
        if (pressed(static_cast<ImGuiKey>(ImGuiKey_1 + i))) {
            playback_source_ = static_cast<PlaybackSource>(i);
            stop_playback();
        }
    }
    if (pressed(ImGuiKey_B)) {
        playback_source_ =
            playback_source_ == PlaybackSource::Polished ? PlaybackSource::Original : PlaybackSource::Polished;
        const bool was_playing = playing_;
        stop_playback();
        if (was_playing) start_playback();
    }
    if (pressed(ImGuiKey_F)) {
        follow_playhead_ = !follow_playhead_;
    }

    if (workspace_ == Workspace::Transcript) {
        // Tab / Shift+Tab: next / previous filler; A / R: cut / keep it.
        ImGui::SetKeyOwner(ImGuiKey_Tab, ImGui::GetID("##transcript_tab_owner"));
        if (ImGui::IsKeyPressed(ImGuiKey_Tab, ImGuiInputFlags_Repeat, ImGui::GetID("##transcript_tab_owner")) &&
            !filler_hits_.empty()) {
            const int n = static_cast<int>(filler_hits_.size());
            selected_hit_ = selected_hit_ < 0 ? (shift ? n - 1 : 0) : (selected_hit_ + (shift ? n - 1 : 1)) % n;
            seek_to(filler_hits_[static_cast<std::size_t>(selected_hit_)].start_sec, true);
        }
        if (selected_hit_ >= 0) {
            const int m = marker_for_hit(snap, selected_hit_);
            if (pressed(ImGuiKey_A) && !shift && m >= 0) request_decision(m, audio_core::ReviewDecision::Accepted);
            if (pressed(ImGuiKey_R) && !shift && m >= 0) request_decision(m, audio_core::ReviewDecision::Rejected);
            if (pressed(ImGuiKey_U) && m >= 0) request_decision(m, audio_core::ReviewDecision::Pending);
        }
        return;
    }

    if (workspace_ != Workspace::Review) {
        return;
    }
    const auto visible = visible_marker_indices(snap);
    if (!visible.empty() && (pressed(ImGuiKey_DownArrow, true) || pressed(ImGuiKey_UpArrow, true))) {
        const bool down = ImGui::IsKeyDown(ImGuiKey_DownArrow);
        auto it = std::find(visible.begin(), visible.end(), selected_marker_);
        int pos = it == visible.end() ? (down ? -1 : static_cast<int>(visible.size()))
                                      : static_cast<int>(it - visible.begin());
        pos = std::clamp(pos + (down ? 1 : -1), 0, static_cast<int>(visible.size()) - 1);
        select_marker(visible[static_cast<std::size_t>(pos)], snap.duration);
        scroll_to_selected_ = true;
    }
    const bool can_review = selected_marker_ >= 0 && selected_marker_ < static_cast<int>(snap.review.size());
    if (can_review) {
        const auto type = snap.markers.all()[static_cast<std::size_t>(selected_marker_)].type;
        if (shift && (pressed(ImGuiKey_A) || pressed(ImGuiKey_R))) {
            // Bulk: every marker of this type inside the visible time range.
            const auto decision = ImGui::IsKeyDown(ImGuiKey_A) ? audio_core::ReviewDecision::Accepted
                                                               : audio_core::ReviewDecision::Rejected;
            std::lock_guard<std::mutex> lock(data_mutex_);
            const auto& all = markers_.all();
            for (std::size_t i = 0; i < all.size() && i < review_decisions_.size(); ++i) {
                if (all[i].type == type && all[i].end_sec >= view_start_sec_ && all[i].start_sec <= view_end_sec_) {
                    review_decisions_[i] = decision;
                }
            }
            edited_cache_dirty_ = true;
            ++markers_revision_;
        } else if (!shift) {
            if (pressed(ImGuiKey_A)) request_decision(selected_marker_, audio_core::ReviewDecision::Accepted);
            if (pressed(ImGuiKey_R)) request_decision(selected_marker_, audio_core::ReviewDecision::Rejected);
            if (pressed(ImGuiKey_U)) request_decision(selected_marker_, audio_core::ReviewDecision::Pending);
        }
        if (pressed(ImGuiKey_P)) preview_marker_request_ = selected_marker_;
        if (pressed(ImGuiKey_Delete)) marker_remove_request_ = selected_marker_;
        if (pressed(ImGuiKey_Z)) {
            const auto& m = snap.markers.all()[static_cast<std::size_t>(selected_marker_)];
            const double len = (std::max)(0.5, (m.end_sec - m.start_sec) * 4.0);
            const double center = (m.start_sec + m.end_sec) * 0.5;
            view_start_sec_ = (std::max)(0.0, center - len * 0.5);
            view_end_sec_ = (std::min)(snap.duration, center + len * 0.5);
        }
    }
}

bool App::screenshot_tick() {
    // Stage machine for the hidden --screenshot mode: wait for background work
    // the options asked for, then let a few frames settle and save.
    switch (screenshot_stage_) {
        case 0:
            if (analyzing_ || syncing_) return false;
            if (options_.polish && has_audio_) {
                app::apply_recommended_polish(polish_cfg_);
                run_polish();
            }
            screenshot_stage_ = 1;
            return false;
        case 1:
            if (polishing_) return false;
            if (options_.fillers && transcript_) add_fillers_to_review();
            if (options_.select_marker >= 0) {
                double duration = 0.0;
                {
                    std::lock_guard<std::mutex> lock(data_mutex_);
                    duration = audio_->samples.empty()
                                   ? 0.0
                                   : static_cast<double>(audio_->samples.size()) / audio_->sample_rate;
                }
                select_marker(options_.select_marker, duration);
                if (!filler_hits_.empty() && workspace_ == Workspace::Transcript) {
                    selected_hit_ = std::min(options_.select_marker, static_cast<int>(filler_hits_.size()) - 1);
                }
            }
            if (options_.mp3_dialog) open_mp3_dialog();
            screenshot_stage_ = 2;
            screenshot_frame_ = 0;
            return false;
        default:
            return ++screenshot_frame_ >= 6;
    }
}

void App::process_frame() {
    glfwPollEvents();
    update_dpi();
    ImGui_ImplOpenGL3_NewFrame();
    ImGui_ImplGlfw_NewFrame();
    ImGui::NewFrame();
    render_ui();
    ImGui::Render();
    int w, h;
    glfwGetFramebufferSize(window_, &w, &h);
    if (screenshot_mode_) {
        screenshot::bind_target(w, h);
    }
    glViewport(0, 0, w, h);
    const ImVec4 bg = theme::vec(theme::kGround);
    glClearColor(bg.x, bg.y, bg.z, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
    if (screenshot_mode_) {
        if (screenshot_tick()) {
            if (!screenshot::save_png(options_.screenshot_path, w, h)) {
                std::cerr << "Failed to write " << options_.screenshot_path << "\n";
            }
            glfwSetWindowShouldClose(window_, GLFW_TRUE);
        }
        return;
    }
    glfwSwapBuffers(window_);
}

void App::run() {
    while (window_ && !glfwWindowShouldClose(window_)) {
        process_frame();
    }
}
