#include "catch_common.hpp"

#include "audio_core/Markers.hpp"
#include "audio_core/RoomToneFill.hpp"

#include <cmath>
#include <random>
#include <vector>

namespace {

double rms(const std::vector<float>& x, std::size_t a, std::size_t b) {
    double acc = 0.0;
    for (std::size_t i = a; i < b; ++i) {
        acc += static_cast<double>(x[i]) * x[i];
    }
    return b > a ? std::sqrt(acc / static_cast<double>(b - a)) : 0.0;
}

std::vector<float> noise(std::size_t n, float level, unsigned seed) {
    std::mt19937 rng(seed);
    std::normal_distribution<float> d(0.0f, level);
    std::vector<float> v(n);
    for (auto& s : v) {
        s = d(rng);
    }
    return v;
}

audio_core::Marker breath(double s, double e) {
    audio_core::Marker m;
    m.type = audio_core::MarkerType::Breath;
    m.start_sec = s;
    m.end_sec = e;
    return m;
}

}  // namespace

TEST_CASE("Room tone fill replaces a breath at the background level", "[roomtone]") {
    const int sr = 16000;
    const float floor_level = 0.003f;
    auto audio = noise(static_cast<std::size_t>(sr) * 3, floor_level, 7);
    // Loud breath from 1.0 to 1.5 s.
    const auto loud = noise(static_cast<std::size_t>(sr) / 2, 0.08f, 9);
    for (std::size_t i = 0; i < loud.size(); ++i) {
        audio[static_cast<std::size_t>(sr) + i] += loud[i];
    }
    const auto tone = noise(static_cast<std::size_t>(sr), floor_level, 11);

    const auto res = audio_core::fill_with_room_tone(audio, sr, {breath(1.0, 1.5)}, tone);
    REQUIRE(res.regions_filled == 1);
    REQUIRE(res.samples.size() == audio.size());

    const double inside = rms(res.samples, sr + 200, sr + sr / 2 - 200);
    REQUIRE(inside == Approx(floor_level).epsilon(0.25));
    // Untouched far away from the region.
    REQUIRE(res.samples[100] == audio[100]);
    REQUIRE(res.samples[audio.size() - 100] == audio[audio.size() - 100]);
}

TEST_CASE("Room tone fill ignores pauses and handles empty tone", "[roomtone]") {
    const int sr = 8000;
    const auto audio = noise(static_cast<std::size_t>(sr), 0.05f, 3);
    audio_core::Marker p = breath(0.2, 0.4);
    p.type = audio_core::MarkerType::Pause;

    const auto tone = noise(1000, 0.01f, 4);
    const auto r1 = audio_core::fill_with_room_tone(audio, sr, {p}, tone);
    REQUIRE(r1.regions_filled == 0);
    REQUIRE(r1.samples == audio);

    const auto r2 = audio_core::fill_with_room_tone(audio, sr, {breath(0.2, 0.4)}, {});
    REQUIRE(r2.regions_filled == 0);
    REQUIRE(r2.samples == audio);
}

TEST_CASE("Room tone fill merges overlapping regions and clamps at edges", "[roomtone]") {
    const int sr = 8000;
    const auto audio = noise(static_cast<std::size_t>(sr), 0.05f, 5);
    const auto tone = noise(2000, 0.01f, 6);
    const auto res = audio_core::fill_with_room_tone(
        audio, sr, {breath(0.0, 0.1), breath(0.05, 0.2), breath(0.95, 1.2)}, tone);
    REQUIRE(res.regions_filled == 2);
    REQUIRE(res.samples.size() == audio.size());
    for (float s : res.samples) {
        REQUIRE(std::isfinite(s));
    }
}
