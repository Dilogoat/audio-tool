#include "catch_common.hpp"

#include "audio_core/NoiseReducer.hpp"

#include <algorithm>
#include <cmath>
#include <random>
#include <vector>

namespace {

constexpr int kSr = 44100;
constexpr double kPi = 3.14159265358979323846;

audio_core::Marker pause(double start, double end) {
    audio_core::Marker m;
    m.type = audio_core::MarkerType::Pause;
    m.start_sec = start;
    m.end_sec = end;
    m.score = 1.0;
    return m;
}

// 6 s: white noise (sigma 0.01) throughout, 1 kHz tone bursts (amp 0.3) at
// [0.5,1.5], [2.5,3.5], [4.5,5.5]; gaps elsewhere.
std::vector<float> bursts_in_noise() {
    std::mt19937 rng(1234);
    std::normal_distribution<double> noise(0.0, 0.01);
    std::vector<float> x(static_cast<std::size_t>(6 * kSr));
    for (std::size_t i = 0; i < x.size(); ++i) {
        const double t = static_cast<double>(i) / kSr;
        double v = noise(rng);
        if ((t >= 0.5 && t < 1.5) || (t >= 2.5 && t < 3.5) || (t >= 4.5 && t < 5.5)) {
            v += 0.3 * std::sin(2.0 * kPi * 1000.0 * t);
        }
        x[i] = static_cast<float>(v);
    }
    return x;
}

std::vector<audio_core::Marker> gap_markers() {
    return {pause(0.0, 0.5), pause(1.5, 2.5), pause(3.5, 4.5), pause(5.5, 6.0)};
}

double level_db(const std::vector<float>& x, double a, double b) {
    const auto s = static_cast<std::size_t>(a * kSr);
    const auto e = static_cast<std::size_t>(b * kSr);
    double sum = 0.0;
    for (std::size_t i = s; i < e; ++i) {
        sum += static_cast<double>(x[i]) * x[i];
    }
    return 10.0 * std::log10(sum / static_cast<double>(e - s) + 1e-30);
}

// Gap interiors (100 ms away from burst edges) and burst interiors.
const double kGaps[][2] = {{0.1, 0.4}, {1.6, 2.4}, {3.6, 4.4}, {5.6, 5.9}};
const double kTones[][2] = {{0.6, 1.4}, {2.6, 3.4}, {4.6, 5.4}};

void check_reduction(const std::vector<float>& in, const std::vector<float>& out) {
    REQUIRE(out.size() == in.size());
    for (const auto& g : kGaps) {
        const double drop = level_db(in, g[0], g[1]) - level_db(out, g[0], g[1]);
        INFO("gap " << g[0] << ".." << g[1] << " drop " << drop << " dB");
        REQUIRE(drop >= 8.0);
    }
    for (const auto& t : kTones) {
        const double change = level_db(out, t[0], t[1]) - level_db(in, t[0], t[1]);
        INFO("tone " << t[0] << ".." << t[1] << " change " << change << " dB");
        REQUIRE(std::abs(change) <= 1.0);
    }
    for (const float v : out) {
        REQUIRE(std::isfinite(v));
    }
}

}  // namespace

TEST_CASE("Noise reducer lowers the floor in marked gaps and keeps the tone", "[noise_reducer]") {
    const auto in = bursts_in_noise();
    audio_core::NoiseReduceConfig cfg;
    cfg.reduction_db = 12.0;
    const auto r = audio_core::reduce_noise(in, kSr, gap_markers(), cfg);
    check_reduction(in, r.samples);

    REQUIRE(std::isfinite(r.noise_floor_before_dbfs));
    REQUIRE(std::isfinite(r.noise_floor_after_dbfs));
    REQUIRE(r.noise_floor_before_dbfs == Approx(-40.0).margin(1.0));
    REQUIRE(r.noise_floor_after_dbfs <= r.noise_floor_before_dbfs - 8.0);
    // Profile from frames fully inside the 3 s of pauses.
    REQUIRE(r.profile_seconds > 2.5);
    REQUIRE(r.profile_seconds <= 3.0);
}

TEST_CASE("Noise reducer learns an auto profile without markers", "[noise_reducer]") {
    const auto in = bursts_in_noise();
    const auto r = audio_core::reduce_noise(in, kSr, {});
    check_reduction(in, r.samples);
    REQUIRE(r.profile_seconds > 0.0);
    REQUIRE(r.noise_floor_before_dbfs == Approx(-40.0).margin(1.0));
}

TEST_CASE("Noise reducer falls back to auto profile when markers are too short", "[noise_reducer]") {
    const auto in = bursts_in_noise();
    const auto r = audio_core::reduce_noise(in, kSr, {pause(1.9, 2.0)});
    check_reduction(in, r.samples);
}

TEST_CASE("Noise reducer is transparent at 0 dB reduction", "[noise_reducer]") {
    const auto in = bursts_in_noise();
    audio_core::NoiseReduceConfig cfg;
    cfg.reduction_db = 0.0;
    for (const int hop : {512, 300, 1024}) {
        cfg.hop_size = hop;
        const auto r = audio_core::reduce_noise(in, kSr, gap_markers(), cfg);
        REQUIRE(r.samples.size() == in.size());
        double max_diff = 0.0;
        for (std::size_t i = 0; i < in.size(); ++i) {
            max_diff = std::max(max_diff, std::abs(static_cast<double>(r.samples[i]) - in[i]));
        }
        INFO("hop " << hop << " max diff " << max_diff);
        REQUIRE(max_diff < 1e-5);
    }
}

TEST_CASE("Noise reducer handles empty, short and silent input", "[noise_reducer]") {
    const auto empty = audio_core::reduce_noise({}, kSr, {});
    REQUIRE(empty.samples.empty());
    REQUIRE(std::isfinite(empty.noise_floor_before_dbfs));
    REQUIRE(std::isfinite(empty.noise_floor_after_dbfs));

    std::vector<float> short_in(100, 0.1f);
    const auto s = audio_core::reduce_noise(short_in, kSr, {pause(0.0, 1.0)});
    REQUIRE(s.samples == short_in);
    REQUIRE(std::isfinite(s.noise_floor_before_dbfs));

    const std::vector<float> silent(static_cast<std::size_t>(kSr), 0.0f);
    const auto z = audio_core::reduce_noise(silent, kSr, {});
    REQUIRE(z.samples == silent);
    REQUIRE(z.noise_floor_before_dbfs == Approx(-120.0));
    REQUIRE(z.noise_floor_after_dbfs == Approx(-120.0));

    // Odd sizes and tiny FFTs are sanitised rather than rejected.
    audio_core::NoiseReduceConfig cfg;
    cfg.fft_size = 3;
    cfg.hop_size = 0;
    const auto in = bursts_in_noise();
    const std::vector<float> part(in.begin(), in.begin() + 4410);
    const auto odd = audio_core::reduce_noise(part, kSr, {}, cfg);
    REQUIRE(odd.samples.size() == part.size());
    for (const float v : odd.samples) {
        REQUIRE(std::isfinite(v));
    }
}
