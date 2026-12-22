#include "catch_common.hpp"

#include "audio_core/Loudness.hpp"

#include <cmath>
#include <cstdint>
#include <vector>

namespace {

std::vector<float> sine(int sr, double freq, double amplitude, double seconds, double phase = 0.0) {
    const auto n = static_cast<std::size_t>(std::llround(seconds * sr));
    std::vector<float> out(n);
    for (std::size_t i = 0; i < n; ++i) {
        out[i] = static_cast<float>(amplitude * std::sin(2.0 * M_PI * freq * static_cast<double>(i) / sr + phase));
    }
    return out;
}

// Deterministic white noise in [-1, 1].
std::vector<float> noise(std::size_t n, double amplitude, std::uint32_t seed = 12345u) {
    std::vector<float> out(n);
    std::uint32_t s = seed;
    for (auto& v : out) {
        s = s * 1664525u + 1013904223u;
        v = static_cast<float>(amplitude * (static_cast<double>(s >> 8) / 8388608.0 - 1.0));
    }
    return out;
}

void require_finite(const audio_core::LoudnessStats& s) {
    REQUIRE(std::isfinite(s.integrated_lufs));
    REQUIRE(std::isfinite(s.loudness_range_lu));
    REQUIRE(std::isfinite(s.sample_peak_dbfs));
    REQUIRE(std::isfinite(s.true_peak_dbtp));
    REQUIRE(std::isfinite(s.short_term_max_lufs));
}

}  // namespace

TEST_CASE("997 Hz sine at -20 dBFS measures -23 LUFS at 44.1 and 48 kHz", "[loudness]") {
    for (const int sr : {44100, 48000}) {
        const auto x = sine(sr, 997.0, 0.1, 10.0);
        const auto s = audio_core::measure_loudness(x, sr);
        INFO("sample rate " << sr);
        REQUIRE(s.integrated_lufs == Approx(-23.0).margin(0.1));
        REQUIRE(s.short_term_max_lufs == Approx(-23.0).margin(0.1));
        REQUIRE(s.loudness_range_lu < 0.1);
        REQUIRE(s.sample_peak_dbfs == Approx(-20.0).margin(0.05));
        REQUIRE(s.true_peak_dbtp == Approx(-20.0).margin(0.05));
    }
}

TEST_CASE("K-weighting is derived for arbitrary sample rates", "[loudness]") {
    for (const int sr : {16000, 22050, 32000, 88200, 96000, 192000}) {
        const auto x = sine(sr, 997.0, 0.1, 5.0);
        const auto s = audio_core::measure_loudness(x, sr);
        INFO("sample rate " << sr);
        REQUIRE(s.integrated_lufs == Approx(-23.0).margin(0.1));
    }
    // 8 kHz: 997 Hz is a quarter of the band, the prewarped shelf still lands close.
    const auto x8 = sine(8000, 997.0, 0.1, 5.0);
    REQUIRE(audio_core::measure_loudness(x8, 8000).integrated_lufs == Approx(-23.0).margin(0.3));
}

TEST_CASE("True peak catches inter-sample overs", "[loudness]") {
    const int sr = 48000;
    // fs/4 sine with 45 degree phase: every sample sits at 0.707 * A.
    const auto x = sine(sr, sr / 4.0, 1.0, 1.0, M_PI / 4.0);
    const auto s = audio_core::measure_loudness(x, sr);
    REQUIRE(s.sample_peak_dbfs == Approx(-3.01).margin(0.05));
    REQUIRE(s.true_peak_dbtp == Approx(0.0).margin(0.2));
    REQUIRE(s.true_peak_dbtp >= s.sample_peak_dbfs);
}

TEST_CASE("Loudness range reflects alternating levels", "[loudness]") {
    const int sr = 48000;
    std::vector<float> x;
    for (int seg = 0; seg < 6; ++seg) {
        const double amp = (seg % 2 == 0) ? 0.1 : 0.1 * std::pow(10.0, -10.0 / 20.0);
        const auto part = sine(sr, 997.0, amp, 10.0);
        x.insert(x.end(), part.begin(), part.end());
    }
    const auto s = audio_core::measure_loudness(x, sr);
    REQUIRE(s.loudness_range_lu == Approx(10.0).margin(0.5));
    REQUIRE(s.short_term_max_lufs == Approx(-23.0).margin(0.1));
}

TEST_CASE("Relative gate ignores quiet passages", "[loudness]") {
    const int sr = 48000;
    auto x = sine(sr, 997.0, 0.1, 10.0);
    const auto quiet = sine(sr, 997.0, 0.001, 10.0);  // -40 dB: below the -10 LU gate
    x.insert(x.end(), quiet.begin(), quiet.end());
    REQUIRE(audio_core::measure_loudness(x, sr).integrated_lufs == Approx(-23.0).margin(0.1));
}

TEST_CASE("Silence, empty and very short input yield finite sentinels", "[loudness]") {
    const auto silent = audio_core::measure_loudness(std::vector<float>(48000 * 5, 0.0f), 48000);
    require_finite(silent);
    REQUIRE(silent.integrated_lufs == audio_core::kLoudnessFloorLufs);
    REQUIRE(silent.short_term_max_lufs == audio_core::kLoudnessFloorLufs);
    REQUIRE(silent.loudness_range_lu == 0.0);
    REQUIRE(silent.sample_peak_dbfs == audio_core::kPeakFloorDb);
    REQUIRE(silent.true_peak_dbtp == audio_core::kPeakFloorDb);

    require_finite(audio_core::measure_loudness({}, 48000));
    require_finite(audio_core::measure_loudness({0.5f}, 48000));
    require_finite(audio_core::measure_loudness({0.5f, -0.5f}, 0));

    const auto short_sig = audio_core::measure_loudness(sine(48000, 997.0, 0.1, 0.2), 48000);
    require_finite(short_sig);
    REQUIRE(short_sig.integrated_lufs == audio_core::kLoudnessFloorLufs);
    REQUIRE(short_sig.sample_peak_dbfs == Approx(-20.0).margin(0.05));
}

TEST_CASE("Normalization hits target loudness under the true-peak ceiling", "[loudness]") {
    for (const int sr : {44100, 48000}) {
        INFO("sample rate " << sr);
        const auto x = sine(sr, 997.0, 0.02, 10.0);  // about -37 LUFS
        const auto r = audio_core::normalize_loudness(x, sr);
        REQUIRE(r.samples.size() == x.size());
        REQUIRE(r.before.integrated_lufs == Approx(-37.0).margin(0.2));
        REQUIRE(r.after.integrated_lufs == Approx(-16.0).margin(0.5));
        REQUIRE(r.gain_db == Approx(-16.0 - r.before.integrated_lufs));
        REQUIRE(r.after.true_peak_dbtp <= -1.0 + 0.1);
        require_finite(r.after);
    }
}

TEST_CASE("Normalization limits peaky material to the ceiling", "[loudness]") {
    const int sr = 48000;
    // Quiet noise bed with sparse full-scale clicks: hitting -16 LUFS needs
    // far more gain than the clicks allow, so the limiter must act.
    auto x = noise(static_cast<std::size_t>(sr) * 10, 0.05);
    for (std::size_t i = 1000; i + 1 < x.size(); i += static_cast<std::size_t>(sr) / 2) {
        x[i] = 0.9f;
        x[i + 1] = -0.9f;
    }
    audio_core::NormalizeConfig cfg;
    cfg.target_lufs = -16.0;
    cfg.true_peak_ceiling_dbtp = -1.0;
    const auto r = audio_core::normalize_loudness(x, sr, cfg);
    REQUIRE(r.samples.size() == x.size());
    REQUIRE(r.limited_samples > 0);
    REQUIRE(r.after.true_peak_dbtp <= -1.0 + 0.1);
    REQUIRE(r.after.integrated_lufs == Approx(-16.0).margin(0.5));
    for (const float v : r.samples) {
        REQUIRE(std::isfinite(v));
    }
}

TEST_CASE("Normalization leaves silent and unmeasurable input untouched", "[loudness]") {
    const std::vector<float> silent(48000 * 3, 0.0f);
    const auto r = audio_core::normalize_loudness(silent, 48000);
    REQUIRE(r.samples == silent);
    REQUIRE(r.gain_db == 0.0);
    REQUIRE(r.limited_samples == 0);
    require_finite(r.after);

    const auto empty = audio_core::normalize_loudness({}, 48000);
    REQUIRE(empty.samples.empty());
    REQUIRE(empty.gain_db == 0.0);

    const std::vector<float> tiny{0.1f, -0.1f, 0.2f};
    const auto t = audio_core::normalize_loudness(tiny, 48000);
    REQUIRE(t.samples == tiny);
    REQUIRE(t.gain_db == 0.0);
}
