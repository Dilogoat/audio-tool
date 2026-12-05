#include "audio_core/RoomToneFill.hpp"

#include "audio_core/RoomTone.hpp"

#include <algorithm>
#include <cmath>

namespace audio_core {

namespace {

struct Span {
    long long start = 0;
    long long end = 0;
};

}  // namespace

RoomToneFillResult fill_with_room_tone(const std::vector<float>& samples, int sample_rate,
                                       const std::vector<Marker>& markers,
                                       const std::vector<float>& tone,
                                       const RoomToneFillConfig& config) {
    RoomToneFillResult result;
    result.samples = samples;
    if (samples.empty() || sample_rate <= 0 || tone.empty()) {
        return result;
    }

    const long long n = static_cast<long long>(samples.size());
    const long long ramp = (std::max)(0LL, std::llround(config.ramp_ms / 1000.0 * sample_rate));

    std::vector<Span> spans;
    for (const auto& m : markers) {
        const bool wanted = (m.type == MarkerType::Breath && config.breaths) ||
                            (m.type == MarkerType::Click && config.clicks);
        if (!wanted) {
            continue;
        }
        const long long s = std::clamp(std::llround(m.start_sec * sample_rate), 0LL, n);
        const long long e = std::clamp(std::llround(m.end_sec * sample_rate), 0LL, n);
        if (e > s) {
            spans.push_back({s, e});
        }
    }
    if (spans.empty()) {
        return result;
    }

    // Merge spans whose crossfades would overlap so no sample is blended twice.
    std::sort(spans.begin(), spans.end(), [](const Span& a, const Span& b) { return a.start < b.start; });
    std::vector<Span> merged{spans.front()};
    for (std::size_t i = 1; i < spans.size(); ++i) {
        if (spans[i].start - ramp <= merged.back().end + ramp) {
            merged.back().end = (std::max)(merged.back().end, spans[i].end);
        } else {
            merged.push_back(spans[i]);
        }
    }

    const double half_pi = 1.57079632679489661923;
    const double tone_gain = (std::max)(0.0, config.tone_gain);
    auto& out = result.samples;

    for (std::size_t r = 0; r < merged.size(); ++r) {
        const auto& sp = merged[r];
        const long long a = (std::max)(0LL, sp.start - ramp);
        const long long b = (std::min)(n, sp.end + ramp);
        const auto fill = synthesize_room_tone(tone, static_cast<std::size_t>(b - a),
                                               config.seed + static_cast<std::uint32_t>(r));

        for (long long i = a; i < b; ++i) {
            // Tone weight: 0 outside, 1 inside the marked span, raised along
            // an equal-power (sin/cos) curve across each ramp. Voice and room
            // tone are uncorrelated, so equal power keeps the level steady.
            double w = 1.0;
            if (i < sp.start) {
                w = (static_cast<double>(i - (sp.start - ramp)) + 0.5) / static_cast<double>(ramp);
            } else if (i >= sp.end) {
                w = (static_cast<double>(sp.end + ramp - 1 - i) + 0.5) / static_cast<double>(ramp);
            }
            w = std::clamp(w, 0.0, 1.0);
            const double voice = std::cos(w * half_pi);
            const double room = std::sin(w * half_pi);
            const auto idx = static_cast<std::size_t>(i);
            out[idx] = static_cast<float>(samples[idx] * voice +
                                          fill[static_cast<std::size_t>(i - a)] * tone_gain * room);
        }
        ++result.regions_filled;
    }
    return result;
}

}  // namespace audio_core
