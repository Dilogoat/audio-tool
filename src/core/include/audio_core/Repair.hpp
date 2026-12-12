#pragma once

#include "audio_core/Markers.hpp"

#include <cstddef>
#include <vector>

namespace audio_core {

// ---------------------------------------------------------------------------
// Shared building block: least-squares autoregressive (LSAR) gap interpolation.
//
// Replaces samples[gap_start, gap_start + gap_len) in place with the values that
// minimise the forward + backward prediction error of an AR model fitted to the
// surrounding audio (Janssen / Vaseghi-Godsill LSAR, two passes). Only a window
// of `context` samples on each side of the gap is read, so the cost is local to
// the gap. context <= 0 picks a default (max(4 * order, gap_len, 64)).
// max_order is clamped to [2, 64] and reduced automatically when there is too
// little clean context.
//
// Returns true when the AR reconstruction was used. On an ill-conditioned or
// degenerate solve (silence, no context, non-finite result) it falls back to a
// cubic/linear bridge between the gap edges and returns false. The output never
// contains NaN/inf. An out-of-range or empty gap is clipped to the buffer.
bool ar_interpolate(std::vector<float>& samples, std::size_t gap_start, std::size_t gap_len,
                    int context = 0, int max_order = 48);

// ---------------------------------------------------------------------------
// Click repair: re-synthesises MarkerType::Click regions from their context
// instead of attenuating them.

struct ClickRepairConfig {
    // Click regions (after merging overlaps) longer than this are left untouched.
    double max_gap_ms = 20.0;
    // Clean audio read on each side of a click to fit the AR model. Automatically
    // widened to at least the gap length and 3x the AR order.
    double context_ms = 15.0;
    // Extra samples replaced on each side of the marker so the click's skirts go too.
    double pad_ms = 0.5;
};

struct ClickRepairResult {
    std::vector<float> samples;
    int repaired = 0;
    int skipped = 0;
};

// Only MarkerType::Click markers are used; others are ignored. Overlapping or
// touching click markers are merged into one region (counted once). Markers
// partly outside the file are clipped to it; fully outside ones are ignored.
ClickRepairResult repair_clicks(const std::vector<float>& samples, int sample_rate,
                                const std::vector<Marker>& markers,
                                const ClickRepairConfig& config = {});

// ---------------------------------------------------------------------------
// Clipping detection.

struct ClipRegion {
    double start_sec = 0.0;
    double end_sec = 0.0;
};

struct ClipAnalysis {
    // Clipped runs, with runs closer than 10 ms merged into one region.
    std::vector<ClipRegion> regions;
    // Percentage of all samples that lie inside a clipped run (0..100).
    double clipped_percent = 0.0;
    // Absolute level at which clipping was found (largest of the clipped
    // polarities); the file's peak |value| when nothing is clipped.
    float clip_level = 0.0f;
};

// A clipped run is >= min_run consecutive samples of one polarity at or above
// level_fraction * that polarity's peak, which are flat compared to the slope
// leading into and out of the run. Positive and negative peaks are handled
// separately, so asymmetric clipping and clipping below 0 dBFS (e.g. at 0.7) are
// found, while a naturally rounded peak (even one several samples wide) is not.
ClipAnalysis detect_clipping(const std::vector<float>& samples, int sample_rate, int min_run = 3,
                             double level_fraction = 0.995);

// ---------------------------------------------------------------------------
// Declipping.

struct DeclipConfig {
    double level_fraction = 0.995;
    int min_run = 3;
    // Clipped runs longer than this are left as they are (too little to go on).
    double max_run_ms = 10.0;
    // If the reconstruction peaks above 1.0, scale the whole file so the peak is
    // 0.98. When false, the output is hard-limited to [-1, 1] instead.
    bool apply_headroom = true;
};

struct DeclipResult {
    std::vector<float> samples;
    int regions_repaired = 0;      // clipped runs reconstructed
    double headroom_gain_db = 0.0;  // <= 0; 0 when no gain was applied
};

// Reconstructs clipped runs with LSAR interpolation constrained (active-set
// approximation) so every reconstructed sample keeps the clipped sample's sign
// and is at least as loud as the clip level. Output has the same length as the
// input.
DeclipResult declip(const std::vector<float>& samples, int sample_rate,
                    const DeclipConfig& config = {});

// Declips planar channels in place, with one shared headroom gain. The result's
// `samples` stays empty; regions_repaired is the total over the channels.
DeclipResult declip_channels(std::vector<std::vector<float>>& channels, int sample_rate,
                             const DeclipConfig& config = {});

}  // namespace audio_core
