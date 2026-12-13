#pragma once

#include "audio_core/Markers.hpp"

#include <cstddef>
#include <cstdint>
#include <vector>

namespace audio_core {

// Extracts up to `max_sec` of clean background ("room tone").
//
// Candidate stretches come from `quiet_regions` (any marker type, clipped to
// the signal) when given; if none is given or none yields usable audio, the
// quietest steady stretches are found automatically (10 ms blocks within 6 dB
// of the 10th-percentile non-silent level). Every candidate is trimmed by
// 50 ms at each end and split around transients/clicks (5 ms blocks whose peak
// or RMS stands out from the stretch's median level, plus a 10 ms guard).
// The longest clean piece wins (ties within 2x length go to the quieter one),
// and its centre `max_sec` is returned. Returns fewer samples if little is
// available and an empty vector if nothing of at least 50 ms is found.
std::vector<float> extract_room_tone(const std::vector<float>& samples, int sample_rate,
                                     const std::vector<Marker>& quiet_regions,
                                     double max_sec = 2.0);

// The same search, returning where the tone is (length 0: none found), so every
// channel of a stereo recording can take its tone from the same moment.
struct RoomToneSpan {
    std::size_t begin = 0;
    std::size_t length = 0;
};
RoomToneSpan locate_room_tone(const std::vector<float>& samples, int sample_rate,
                              const std::vector<Marker>& quiet_regions, double max_sec = 2.0);
std::vector<float> copy_room_tone(const std::vector<float>& samples, const RoomToneSpan& span);

// Generates `count` samples of seamless room tone from `tone`: randomly offset
// chunks (half the tone length each) joined with equal-power (sin/cos)
// crossfades of a third of the chunk, at most 4096 samples. Offsets that would
// continue the previous chunk are avoided, so there is no periodic loop and no
// level bump. Empty tone yields zeros. Deterministic for a given seed.
std::vector<float> synthesize_room_tone(const std::vector<float>& tone, std::size_t count,
                                        std::uint32_t seed = 1);

}  // namespace audio_core
