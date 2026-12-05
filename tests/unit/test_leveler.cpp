#include "catch_common.hpp"

#include "audio_core/Leveler.hpp"

#include <cmath>
#include <cstdint>
#include <vector>

namespace {

// Speech-like test signal: noise carrier with a ~4 Hz syllabic envelope.
// `rms_dbfs` is the approximate RMS level of the section.
void append_speech(std::vector<float>& out, int sr, double seconds, double rms_dbfs,
                   std::uint32_t& seed) {
    const auto n = static_cast<std::size_t>(std::llround(seconds * sr));
    // Envelope 0.5 * (1 - cos) has mean square 3/8; uniform noise has 1/3.
    const double target = std::pow(10.0, rms_dbfs / 20.0);
    const double amp = target / std::sqrt(3.0 / 8.0 * 1.0 / 3.0);
    for (std::size_t i = 0; i < n; ++i) {
        seed = seed * 1664525u + 1013904223u;
        const double carrier = static_cast<double>(seed >> 8) / 8388608.0 - 1.0;
        const double env = 0.5 * (1.0 - std::cos(2.0 * M_PI * 4.0 * static_cast<double>(i) / sr));
        out.push_back(static_cast<float>(amp * env * carrier));
    }
}

double rms_db(const std::vector<float>& x, std::size_t begin, std::size_t end) {
    double e = 0.0;
    for (std::size_t i = begin; i < end; ++i) {
        e += static_cast<double>(x[i]) * static_cast<double>(x[i]);
    }
    return 10.0 * std::log10(e / static_cast<double>(end - begin));
}

}  // namespace

TEST_CASE("Leveler evens out alternating quiet and loud talkers", "[leveler]") {
    const int sr = 48000;
    const double section = 8.0;
    std::vector<float> x;
    std::uint32_t seed = 42u;
    for (int s = 0; s < 6; ++s) {
        append_speech(x, sr, section, (s % 2 == 0) ? -32.0 : -14.0, seed);
    }

    const auto r = audio_core::apply_leveler(x, sr);
    REQUIRE(r.samples.size() == x.size());
    for (const float v : r.samples) {
        REQUIRE(std::isfinite(v));
    }

    // Compare the steady middle 4 s of each quiet/loud pair.
    const auto sec = static_cast<std::size_t>(section * sr);
    const auto mid = [&](const std::vector<float>& v, int s) {
        const std::size_t b = static_cast<std::size_t>(s) * sec + sec / 4;
        return rms_db(v, b, b + sec / 2);
    };
    for (int pair = 0; pair < 3; ++pair) {
        const double before = mid(x, 2 * pair + 1) - mid(x, 2 * pair);
        const double after = mid(r.samples, 2 * pair + 1) - mid(r.samples, 2 * pair);
        INFO("pair " << pair << " before " << before << " dB, after " << after << " dB");
        REQUIRE(before == Approx(18.0).margin(0.5));
        REQUIRE(std::fabs(after) < 4.0);
    }
    REQUIRE(r.max_gain_db > 6.0);
    REQUIRE(r.max_gain_db <= 12.0 + 1e-9);
    REQUIRE(r.min_gain_db < 0.0);
    REQUIRE(r.min_gain_db >= -12.0 - 1e-9);
}

TEST_CASE("Leveler holds gain through silence instead of boosting noise", "[leveler]") {
    const int sr = 48000;
    std::vector<float> x;
    std::uint32_t seed = 7u;
    append_speech(x, sr, 5.0, -20.0, seed);           // already at target: ~0 dB gain
    append_speech(x, sr, 5.0, -70.0, seed);           // noise floor, below the gate
    append_speech(x, sr, 5.0, -20.0, seed);

    const auto r = audio_core::apply_leveler(x, sr);
    REQUIRE(r.samples.size() == x.size());
    const std::size_t sec = static_cast<std::size_t>(sr);
    const double gap_before = rms_db(x, 6 * sec, 9 * sec);
    const double gap_after = rms_db(r.samples, 6 * sec, 9 * sec);
    REQUIRE(std::fabs(gap_after - gap_before) < 1.5);
}

TEST_CASE("Leveler leaves silent and degenerate input untouched", "[leveler]") {
    const std::vector<float> silent(48000 * 2, 0.0f);
    const auto r = audio_core::apply_leveler(silent, 48000);
    REQUIRE(r.samples == silent);
    REQUIRE(r.min_gain_db == 0.0);
    REQUIRE(r.max_gain_db == 0.0);

    REQUIRE(audio_core::apply_leveler({}, 48000).samples.empty());
    const std::vector<float> tiny{0.1f, -0.2f, 0.3f};
    REQUIRE(audio_core::apply_leveler(tiny, 48000).samples.size() == tiny.size());
    REQUIRE(audio_core::apply_leveler(tiny, 0).samples == tiny);

    // Noise floor only (below gate): unchanged.
    std::vector<float> floor_noise;
    std::uint32_t seed = 3u;
    append_speech(floor_noise, 48000, 2.0, -65.0, seed);
    REQUIRE(audio_core::apply_leveler(floor_noise, 48000).samples == floor_noise);
}
