#pragma once

#include "audio_core/Markers.hpp"

#include <cstdint>
#include <vector>

namespace audio_core {

// Replaces breath (and optionally click) regions with synthesized room tone
// instead of attenuating them. Attenuation leaves a "hole" that is quieter than
// the surrounding background, which listeners hear as gating; room tone keeps
// the noise floor continuous. Same length as the input.
struct RoomToneFillConfig {
    bool breaths = true;
    bool clicks = false;
    // Equal-power crossfade between voice and room tone, placed just outside
    // each region so the marked span is fully replaced.
    double ramp_ms = 10.0;
    // Linear gain on the room tone (1.0 = as captured).
    double tone_gain = 1.0;
    std::uint32_t seed = 1;
};

struct RoomToneFillResult {
    std::vector<float> samples;
    int regions_filled = 0;
};

// `tone` is a clean room-tone capture, e.g. from extract_room_tone(). If it is
// empty, the input is returned unchanged with regions_filled = 0 so the caller
// can fall back to attenuation.
RoomToneFillResult fill_with_room_tone(const std::vector<float>& samples, int sample_rate,
                                       const std::vector<Marker>& markers,
                                       const std::vector<float>& tone,
                                       const RoomToneFillConfig& config = {});

}  // namespace audio_core
