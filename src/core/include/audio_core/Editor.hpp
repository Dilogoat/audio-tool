#pragma once

#include "audio_core/Markers.hpp"

#include <utility>
#include <vector>

namespace audio_core {

// Controls which marker types are physically removed from the audio and how the
// resulting joins are smoothed. Cutting is destructive to the *copy* only; the
// source file is never modified by this module.
struct EditConfig {
    bool cut_pauses = true;
    bool cut_clicks = false;
    bool cut_breaths = false;
    // Transcript-based disfluency markers (Fillers.hpp).
    bool cut_fillers = false;
    bool cut_repeats = false;
    double crossfade_ms = 5.0;
    // For pauses, optionally keep a short gap instead of removing entirely.
    double pause_keep_sec = 0.0;
    // Removed whatever their type (a reviewer chose these one by one).
    // Pauses among them still keep pause_keep_sec.
    std::vector<Marker> forced;
};

struct EditResult {
    std::vector<float> samples;
    double original_sec = 0.0;
    double edited_sec = 0.0;
    double removed_sec = 0.0;
    int regions_cut = 0;
    // The merged regions that were removed, in seconds of the input, in order.
    std::vector<std::pair<double, double>> removed;
};

// Removes the selected marker regions and re-stitches the kept audio with a
// short equal-power-ish crossfade at each join to avoid clicks.
EditResult apply_cuts(const std::vector<float>& samples, int sample_rate,
                      const std::vector<Marker>& markers, const EditConfig& config = {});

}  // namespace audio_core
