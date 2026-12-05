#pragma once

// Internal helpers shared by the App translation units (App.cpp and the
// per-workspace *View.cpp files).

#include "App.hpp"
#include "Theme.hpp"

#include "audio_core/Polish.hpp"

#include <imgui.h>

#include <string>

struct App::UiSnapshot {
    // Shared pointers, not copies: this snapshot is rebuilt every frame.
    std::shared_ptr<const audio_core::AudioData> audio;
    std::shared_ptr<const WavePeaks> peaks;
    audio_core::Markers markers;
    std::vector<audio_core::RmsFrame> rms;
    std::vector<audio_core::ScoreFrame> scores;
    std::vector<audio_core::ReviewDecision> review;
    std::shared_ptr<const SpectrogramImage> spec;
    std::shared_ptr<const SourceStats> source_stats;
    std::shared_ptr<const audio_core::PolishReport> polish_report;
    std::shared_ptr<const PolishExtras> polish_extras;
    std::string error;
    double duration = 0.0;
    double polished_sec = 0.0;  // 0 when there is no polished render
    bool polish_stale = false;  // settings or markers changed since the render
};

namespace app {

// Native file dialogs (empty string = cancelled / unsupported platform).
std::string open_audio_dialog(const char* title = "Open Audio File");
std::string save_wav_dialog(const char* title, const std::string& default_name);
std::string save_mp3_dialog(const std::string& default_name);
std::string save_caption_dialog(const std::string& default_name, bool vtt);
std::string open_cover_dialog();
std::string open_chapters_dialog();
std::string open_session_dialog();
std::string open_transcript_dialog();
std::string pick_folder_dialog(const char* title);

// Config fields are doubles; SliderFloat on a reinterpret_cast double* would
// write a float into half of a double.
bool slider_double(const char* id, double* value, double lo, double hi, const char* format);
// Slider + numeric field pair (Ctrl+click the slider to type).
bool slider_field(const char* label, double* value, double lo, double hi, const char* format, float label_w);

template <std::size_t N>
void copy_to_buffer(char (&dst)[N], const std::string& src) {
    std::snprintf(dst, N, "%s", src.c_str());
}

// Podcast delivery wants true peaks at or below -1 dBTP.
constexpr double kTruePeakWarnDbtp = -1.0;

struct LufsPreset {
    const char* label;
    double lufs;
};
extern const LufsPreset kLufsPresets[3];
constexpr int kLufsPresetCount = 3;
int lufs_preset_index(double lufs);
extern const int kMp3Bitrates[4];

std::string format_lufs(double v);
std::string format_peak(double v);
bool stage_ran(const audio_core::PolishReport& report, const char* stage);
// The same stage set as the CLI's --polish-all.
void apply_recommended_polish(audio_core::PolishConfig& p);

// True while a text field has keyboard focus (single-key shortcuts are off).
bool text_input_active();

// "48 kHz", "44.1 kHz"
std::string rate_label(int sample_rate);

}  // namespace app
