#pragma once

#include <vector>

namespace audio_core {

// Slow speech auto-leveler (AGC) that brings quiet and loud talkers towards a
// common RMS level. Works offline on the whole buffer, so gain changes are
// smoothed in both directions (no lag behind level changes).
struct LevelerConfig {
    // Level each speech passage is pulled towards (windowed RMS, dBFS).
    double target_rms_dbfs = -20.0;
    // Gain limits.
    double max_boost_db = 12.0;
    double max_cut_db = 12.0;
    // RMS measurement window length.
    double window_sec = 0.4;
    // Smoothing time constant for gain reductions (level rising). Gain is
    // smoothed zero-phase (forward + backward pass, each with half of this).
    double attack_sec = 1.0;
    // Smoothing time constant for gain increases (level falling).
    double release_sec = 3.0;
    // 10 ms hops quieter than this are treated as silence/noise floor: they
    // do not contribute to the level estimate and the current gain is held
    // through them instead of boosting the noise.
    double gate_dbfs = -50.0;
    // Additionally cap the gain so that no window's sample peak is pushed
    // above 0 dBFS. (Not a hard guarantee after smoothing; run a limiter
    // such as normalize_loudness afterwards for that.)
    bool avoid_clipping = true;
};

struct LevelerResult {
    std::vector<float> samples;
    // Range of the smoothed gain actually applied (0/0 for silent input).
    double min_gain_db = 0.0;
    double max_gain_db = 0.0;
};

// Output length equals input length. Silent input is returned unchanged.
LevelerResult apply_leveler(const std::vector<float>& samples, int sample_rate,
                            const LevelerConfig& cfg = {});

// Levels planar channels of equal length in place with one shared gain curve
// (from their mean power and loudest peak), so the stereo image does not move.
struct LevelerGainRange {
    double min_gain_db = 0.0;
    double max_gain_db = 0.0;
};
LevelerGainRange level_channels(std::vector<std::vector<float>>& channels, int sample_rate,
                                const LevelerConfig& cfg = {});

}  // namespace audio_core
