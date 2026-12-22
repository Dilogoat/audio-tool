#pragma once

#include <vector>

namespace audio_core {

// Floor reported for loudness values (LUFS) when there is nothing to measure:
// silence, input shorter than one gating block, or everything below the
// absolute gate. Values are never NaN or -inf so they serialize cleanly.
inline constexpr double kLoudnessFloorLufs = -70.0;
// Floor reported for peak values (dBFS / dBTP) of digital silence.
inline constexpr double kPeakFloorDb = -120.0;

struct LoudnessStats {
    // ITU-R BS.1770-4 gated integrated loudness. kLoudnessFloorLufs if no
    // 400 ms block passes the gates (silence or input < 400 ms).
    double integrated_lufs = kLoudnessFloorLufs;
    // EBU Tech 3342 loudness range in LU. 0 when fewer than two short-term
    // (3 s) blocks pass the gates.
    double loudness_range_lu = 0.0;
    // Largest absolute sample value in dBFS (kPeakFloorDb for silence).
    double sample_peak_dbfs = kPeakFloorDb;
    // Inter-sample (4x oversampled) peak in dBTP; always >= sample_peak_dbfs.
    double true_peak_dbtp = kPeakFloorDb;
    // Highest short-term (3 s window, 100 ms hop) loudness. kLoudnessFloorLufs
    // when the input is shorter than 3 s or silent.
    double short_term_max_lufs = kLoudnessFloorLufs;
};

// Measures mono loudness (channel weight 1.0). K-weighting is derived from the
// analog prototype for the given sample rate, so any rate (8 kHz - 192 kHz)
// is handled. O(N) time, O(N / (sample_rate / 10)) extra memory.
LoudnessStats measure_loudness(const std::vector<float>& samples, int sample_rate);

// Programme loudness of planar channels of equal length: weighted powers are
// summed (BS.1770, weight 1.0 each), peaks are the maximum over the channels.
LoudnessStats measure_loudness_channels(const std::vector<std::vector<float>>& channels, int sample_rate);

struct NormalizeConfig {
    double target_lufs = -16.0;
    double true_peak_ceiling_dbtp = -1.0;
    double limiter_lookahead_ms = 5.0;
    double limiter_release_ms = 50.0;
};

struct NormalizeResult {
    std::vector<float> samples;
    // Static gain applied before limiting (0 for silent/unmeasurable input).
    // Includes up to +6 dB of make-up when limiting pulled the result more
    // than 0.2 LU below target.
    double gain_db = 0.0;
    LoudnessStats before;
    LoudnessStats after;
    // Number of samples where the limiter reduced gain below the static gain.
    int limited_samples = 0;
};

// Applies a static gain so the integrated loudness hits cfg.target_lufs, then
// a look-ahead, true-peak-aware limiter so the output's true peak does not
// exceed cfg.true_peak_ceiling_dbtp. Output length equals input length.
// Input with no measurable loudness (silence, < 400 ms) is returned unchanged
// with gain_db = 0. If limiting costs loudness, the static gain is raised and
// the chain re-run (at most 3 passes, at most +6 dB make-up), so only extreme
// crest factors leave the result noticeably below target.
NormalizeResult normalize_loudness(const std::vector<float>& samples, int sample_rate,
                                   const NormalizeConfig& cfg = {});

struct NormalizeChannelsResult {
    std::vector<std::vector<float>> channels;
    double gain_db = 0.0;
    LoudnessStats before;
    LoudnessStats after;
    int limited_samples = 0;
};

// Same, for planar channels of equal length, with the gain and the limiter
// linked across channels.
NormalizeChannelsResult normalize_channels(std::vector<std::vector<float>> channels, int sample_rate,
                                           const NormalizeConfig& cfg = {});

}  // namespace audio_core
