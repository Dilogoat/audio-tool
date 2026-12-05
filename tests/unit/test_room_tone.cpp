#include "catch_common.hpp"

#include "audio_core/RoomTone.hpp"

#include <algorithm>
#include <cmath>
#include <random>
#include <vector>

namespace {

constexpr int kSr = 48000;
constexpr double kPi = 3.14159265358979323846;

audio_core::Marker pause(double start, double end) {
    audio_core::Marker m;
    m.type = audio_core::MarkerType::Pause;
    m.start_sec = start;
    m.end_sec = end;
    m.score = 1.0;
    return m;
}

std::vector<float> white(std::size_t count, double sigma, unsigned seed) {
    std::mt19937 rng(seed);
    std::normal_distribution<double> d(0.0, sigma);
    std::vector<float> x(count);
    for (auto& v : x) {
        v = static_cast<float>(d(rng));
    }
    return x;
}

double rms(const std::vector<float>& x, std::size_t a, std::size_t b) {
    double sum = 0.0;
    for (std::size_t i = a; i < b; ++i) {
        sum += static_cast<double>(x[i]) * x[i];
    }
    return std::sqrt(sum / static_cast<double>(b - a));
}

double peak(const std::vector<float>& x) {
    double p = 0.0;
    for (const float v : x) {
        p = std::max(p, static_cast<double>(std::abs(v)));
    }
    return p;
}

// 4 s: noise (sigma 0.01) everywhere, loud 1 kHz tone except in [1.5, 2.5],
// plus a click (a few large samples) at 2.0 s inside the quiet gap.
std::vector<float> speech_like_with_click() {
    auto x = white(static_cast<std::size_t>(4 * kSr), 0.01, 7);
    for (std::size_t i = 0; i < x.size(); ++i) {
        const double t = static_cast<double>(i) / kSr;
        if (t < 1.5 || t >= 2.5) {
            x[i] += static_cast<float>(0.3 * std::sin(2.0 * kPi * 1000.0 * t));
        }
    }
    const std::size_t c = 2 * kSr;
    x[c] = 0.9f;
    x[c + 1] = -0.7f;
    x[c + 2] = 0.4f;
    return x;
}

}  // namespace

TEST_CASE("Room tone extraction uses the quiet region and avoids a click", "[room_tone]") {
    const auto x = speech_like_with_click();
    const auto tone = audio_core::extract_room_tone(x, kSr, {pause(1.5, 2.5)});
    REQUIRE(tone.size() >= static_cast<std::size_t>(0.3 * kSr));
    REQUIRE(tone.size() <= static_cast<std::size_t>(0.45 * kSr));  // trimmed, split at the click
    REQUIRE(peak(tone) < 0.08);
    REQUIRE(20.0 * std::log10(rms(tone, 0, tone.size()) / 0.01) == Approx(0.0).margin(1.0));
}

TEST_CASE("Room tone extraction auto-finds the quiet stretch", "[room_tone]") {
    const auto x = speech_like_with_click();
    const auto tone = audio_core::extract_room_tone(x, kSr, {});
    REQUIRE(tone.size() >= static_cast<std::size_t>(0.3 * kSr));
    REQUIRE(peak(tone) < 0.08);
    REQUIRE(20.0 * std::log10(rms(tone, 0, tone.size()) / 0.01) == Approx(0.0).margin(1.0));

    // Unusable markers (too short after trimming) fall back to the auto search.
    const auto fallback = audio_core::extract_room_tone(x, kSr, {pause(0.2, 0.25)});
    REQUIRE(fallback.size() == tone.size());
}

TEST_CASE("Room tone extraction caps length and handles degenerate input", "[room_tone]") {
    const auto x = white(static_cast<std::size_t>(10 * kSr), 0.02, 3);
    REQUIRE(audio_core::extract_room_tone(x, kSr, {pause(1.0, 6.0)}).size() == static_cast<std::size_t>(2 * kSr));
    REQUIRE(audio_core::extract_room_tone(x, kSr, {pause(1.0, 6.0)}, 0.5).size() ==
            static_cast<std::size_t>(kSr / 2));

    REQUIRE(audio_core::extract_room_tone({}, kSr, {}).empty());
    REQUIRE(audio_core::extract_room_tone(std::vector<float>(kSr, 0.0f), kSr, {}).empty());
    REQUIRE(audio_core::extract_room_tone(std::vector<float>(100, 0.01f), kSr, {}).empty());
}

TEST_CASE("Synthesized room tone is level-stable, sized and deterministic", "[room_tone]") {
    const auto source = white(static_cast<std::size_t>(kSr), 0.05, 11);
    const double source_rms = rms(source, 0, source.size());
    double source_max_step = 0.0;
    for (std::size_t i = 1; i < source.size(); ++i) {
        source_max_step = std::max(source_max_step, static_cast<double>(std::abs(source[i] - source[i - 1])));
    }

    const std::size_t count = static_cast<std::size_t>(5 * kSr) + 123;
    const auto a = audio_core::synthesize_room_tone(source, count, 42);
    REQUIRE(a.size() == count);

    const std::size_t win = kSr / 20;  // 50 ms
    for (std::size_t s = 0; s + win <= count; s += win) {
        const double diff_db = 20.0 * std::log10(rms(a, s, s + win) / source_rms);
        INFO("window at " << s << " diff " << diff_db << " dB");
        REQUIRE(std::abs(diff_db) <= 1.0);
    }
    double max_step = 0.0;
    for (std::size_t i = 1; i < count; ++i) {
        max_step = std::max(max_step, static_cast<double>(std::abs(a[i] - a[i - 1])));
    }
    REQUIRE(max_step <= 1.5 * source_max_step);

    REQUIRE(audio_core::synthesize_room_tone(source, count, 42) == a);
    REQUIRE(audio_core::synthesize_room_tone(source, count, 43) != a);

    // Not a periodic loop of the source.
    bool repeats = true;
    for (std::size_t i = 0; i < 1000 && repeats; ++i) {
        repeats = a[i] == a[i + source.size()];
    }
    REQUIRE_FALSE(repeats);
}

TEST_CASE("Synthesized room tone degenerate cases", "[room_tone]") {
    REQUIRE(audio_core::synthesize_room_tone({}, 10) == std::vector<float>(10, 0.0f));
    REQUIRE(audio_core::synthesize_room_tone({0.1f, 0.2f}, 0).empty());
    const auto one = audio_core::synthesize_room_tone({0.25f}, 7);
    REQUIRE(one == std::vector<float>(7, 0.25f));
    const auto tiny = audio_core::synthesize_room_tone({0.1f, -0.1f, 0.05f}, 50, 5);
    REQUIRE(tiny.size() == 50);
    for (const float v : tiny) {
        REQUIRE(std::isfinite(v));
    }
}
