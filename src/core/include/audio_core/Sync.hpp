#pragma once

#include <cstddef>
#include <vector>

namespace audio_core {

// Double-ender alignment: finds where a separately recorded track (each guest
// records locally) lines up against a reference (usually the call/backup
// recording that contains everyone), including clock drift between the two
// recorders, and renders the track onto the reference timeline.
//
// Timing model: an event at reference time t (seconds) is found in the other
// track at  tau(t) = offset_sec + (1 + drift_ppm * 1e-6) * t.
// A positive offset means the other recorder started earlier than the reference.
struct SyncConfig {
    // Largest start offset searched in the coarse pass, in either direction.
    double max_offset_sec = 60.0;
    // Fine pass: GCC-PHAT window length and spacing of measurement points.
    double window_sec = 4.0;
    double hop_sec = 30.0;
    // Fine pass search range around the predicted offset.
    double search_sec = 0.25;
    // Minimum GCC-PHAT peak-to-mean ratio for a window to count as an anchor.
    double min_confidence = 6.0;
    // When false the drift is fixed at 0 and only an offset is estimated.
    bool estimate_drift = true;
};

struct SyncAnchor {
    double ref_sec = 0.0;     // centre of the measurement window on the reference
    double offset_sec = 0.0;  // measured tau(t) - t at that point
    double confidence = 0.0;  // GCC-PHAT peak-to-mean ratio
    bool used = false;        // kept by the robust fit
};

struct SyncResult {
    double offset_sec = 0.0;
    double drift_ppm = 0.0;
    double coarse_offset_sec = 0.0;  // envelope cross-correlation estimate (10 ms resolution)
    double residual_ms = 0.0;        // RMS fit residual over the anchors used
    int anchors_used = 0;
    // True when enough consistent anchors were found to trust the result.
    bool reliable = false;
    std::vector<SyncAnchor> anchors;
};

// Both signals must share `sample_rate` (use resample_to() first if not).
SyncResult estimate_sync(const std::vector<float>& reference, const std::vector<float>& other,
                         int sample_rate, const SyncConfig& config = {});

// Renders `other` (at other_rate) onto the reference timeline: output sample n
// (at out_rate) is other at tau(n / out_rate), band-limited interpolated. Parts
// of the timeline the other track does not cover are silent. Output length is
// `out_len` samples.
std::vector<float> apply_sync(const std::vector<float>& other, int other_rate, const SyncResult& sync,
                              std::size_t out_len, int out_rate);

// Plain sample-rate conversion with the same band-limited interpolator.
std::vector<float> resample_to(const std::vector<float>& samples, int from_rate, int to_rate);

}  // namespace audio_core
