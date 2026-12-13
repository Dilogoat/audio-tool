#pragma once

#include "audio_core/Editor.hpp"
#include "audio_core/Leveler.hpp"
#include "audio_core/Loudness.hpp"
#include "audio_core/Markers.hpp"
#include "audio_core/NoiseReducer.hpp"
#include "audio_core/Repair.hpp"
#include "audio_core/RoomToneFill.hpp"
#include "audio_core/SpectralCleaner.hpp"
#include "audio_core/VoiceFilters.hpp"

#include <nlohmann/json.hpp>

#include <functional>
#include <string>
#include <vector>

namespace audio_core {

// How breath markers are treated in the polished render.
enum class BreathMode {
    Keep,       // leave breaths alone
    Attenuate,  // SpectralCleaner gain dip (same as --clean)
    RoomTone,   // replace with room tone captured from the recording's pauses
};

std::string breath_mode_to_string(BreathMode mode);
BreathMode breath_mode_from_string(const std::string& name);

// The "polish" render: a fixed-order repair + mastering chain. Each stage is
// off by default; presets and CLI flags switch stages on. Order matters and is
// chosen so each stage sees the input it expects:
//   declip -> dehum -> high-pass/plosive -> click repair -> denoise -> de-ess
//   -> breaths (room tone / attenuate) -> cuts -> leveler -> loudness normalize
// Everything up to the cuts preserves length, so marker times stay valid.
struct PolishConfig {
    bool declip = false;
    DeclipConfig declip_cfg{};

    bool dehum = false;
    HumConfig hum{};

    bool highpass = false;
    PlosiveConfig plosive{};

    bool repair_clicks = false;
    ClickRepairConfig click_repair{};

    bool denoise = false;
    NoiseReduceConfig noise{};

    bool deess = false;
    DeEssConfig deess_cfg{};

    BreathMode breath_mode = BreathMode::Keep;
    RoomToneFillConfig room_tone{};
    double room_tone_max_sec = 2.0;

    bool level = false;
    LevelerConfig leveler{};

    bool normalize = false;
    NormalizeConfig loudness{};

    // True when any stage would change the audio.
    bool any_enabled() const;

    static PolishConfig from_json(const nlohmann::json& j);
    nlohmann::json to_json() const;
};

struct PolishReport {
    std::vector<std::string> stages_run;

    ClipAnalysis clipping{};
    int clip_regions_repaired = 0;
    double declip_headroom_gain_db = 0.0;

    bool hum_detected = false;
    double hum_fundamental_hz = 0.0;

    int plosives_suppressed = 0;
    int clicks_repaired = 0;
    int clicks_skipped = 0;

    double noise_floor_before_dbfs = 0.0;
    double noise_floor_after_dbfs = 0.0;

    int sibilance_events = 0;
    int breaths_filled = 0;

    int regions_cut = 0;
    std::vector<std::pair<double, double>> removed;  // seconds of the input
    double removed_sec = 0.0;

    double leveler_min_gain_db = 0.0;
    double leveler_max_gain_db = 0.0;

    LoudnessStats loudness_before{};
    LoudnessStats loudness_after{};
    double normalize_gain_db = 0.0;

    nlohmann::json to_json() const;
};

struct PolishResult {
    std::vector<float> samples;
    PolishReport report;
};

// `markers` should already be review-filtered (rejected markers removed).
// `cuts` (optional) physically removes the selected marker types.
PolishResult polish(const std::vector<float>& samples, int sample_rate,
                    const std::vector<Marker>& markers, const PolishConfig& config,
                    const CleanConfig& clean = {}, const EditConfig* cuts = nullptr);

struct PolishChannelsResult {
    std::vector<std::vector<float>> channels;
    PolishReport report;
};

// The same chain over planar channels of equal length (mono or stereo).
// Markers come from a mono analysis. Level-dependent stages (declip headroom,
// de-esser, leveler, normalize) share one gain across the channels and room
// tone is taken from the same moment, so the stereo image is preserved. With
// one channel the output is identical to polish(). `on_stage` is called with
// each stage's name as it starts.
PolishChannelsResult polish_channels(std::vector<std::vector<float>> channels, int sample_rate,
                                     const std::vector<Marker>& markers, const PolishConfig& config,
                                     const CleanConfig& clean = {}, const EditConfig* cuts = nullptr,
                                     const std::function<void(const std::string&)>& on_stage = {});

}  // namespace audio_core
