#pragma once

#include "audio_core/Markers.hpp"

#include <vector>

namespace audio_core {

struct NoiseReduceConfig {
    // Maximum attenuation applied to bins judged to be noise (gain floor is
    // -reduction_db). 0 makes the reducer an exact pass-through.
    double reduction_db = 12.0;
    // How far above the learned noise floor a bin must be to pass untouched.
    // Bins at or below the noise floor get the full reduction; between 0 dB and
    // sensitivity_db above it the gain eases smoothly from floor to unity.
    double sensitivity_db = 6.0;
    // Total width of the frequency smoothing applied to the power used for the
    // gain decision (reduces musical noise).
    double freq_smoothing_hz = 150.0;
    // Release time constant of the per-bin gain (attack is fast, <= 5 ms), so
    // onsets are preserved while isolated noise spikes do not flicker.
    double time_smoothing_ms = 50.0;
    int fft_size = 2048;  // clamped to >= 16 and made even
    int hop_size = 512;   // clamped to [1, fft_size / 2]
    // Auto profile: fraction of the quietest (non-silent) frames to learn from.
    double profile_quietest_percent = 10.0;
};

struct NoiseReduceResult {
    std::vector<float> samples;
    // Mean level of the profile frames before / after processing. -120 dBFS is
    // used as a finite sentinel for silence or when no profile was available.
    double noise_floor_before_dbfs = -120.0;
    double noise_floor_after_dbfs = -120.0;
    // Seconds of audio (union of profile frames) the noise profile was learned from.
    double profile_seconds = 0.0;
};

// Broadband STFT noise reduction (spectral gating with smooth gain curve).
//
// The per-bin noise profile is learned from frames lying fully inside
// `quiet_regions` (any marker type is accepted; typically MarkerType::Pause)
// when those regions total >= 0.5 s and contain usable frames. Otherwise the
// quietest `profile_quietest_percent` of non-silent frames is used.
//
// Streams frame by frame (sqrt-Hann analysis/synthesis, weighted overlap-add
// with exact normalisation), so memory is the output buffer plus a few small
// per-frame vectors. Output has the same length as the input and is sample
// aligned; with reduction_db <= 0 it equals the input to float rounding.
// Input shorter than one FFT frame, or entirely digital silence, is returned
// unchanged.
NoiseReduceResult reduce_noise(const std::vector<float>& samples, int sample_rate,
                               const std::vector<Marker>& quiet_regions,
                               const NoiseReduceConfig& config = {});

}  // namespace audio_core
