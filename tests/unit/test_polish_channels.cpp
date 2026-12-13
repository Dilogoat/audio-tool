#include "catch_common.hpp"

#include <catch2/matchers/catch_matchers.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include "audio_core/AudioFile.hpp"
#include "audio_core/Pipeline.hpp"
#include "audio_core/Polish.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <random>
#include <stdexcept>
#include <vector>

namespace {

constexpr int kRate = 44100;

// Syllable bursts over noise and 50 Hz hum, with a click, so every stage works.
std::vector<float> speechish(double seconds, unsigned seed) {
    std::mt19937 rng(seed);
    std::normal_distribution<double> noise(0.0, 0.003);
    std::vector<float> x(static_cast<std::size_t>(kRate * seconds));
    const double pi = std::acos(-1.0);
    for (std::size_t i = 0; i < x.size(); ++i) {
        const double t = static_cast<double>(i) / kRate;
        double v = 0.0;
        if (std::fmod(t, 2.0) < 1.2) {
            for (int h = 1; h <= 6; ++h) {
                v += std::sin(2 * pi * 140.0 * h * t) / h;
            }
            v *= t < seconds / 2 ? 0.35 : 0.1;
            v += 0.05 * std::sin(2 * pi * 6500.0 * t) * (std::fmod(t, 0.6) < 0.1 ? 1.0 : 0.0);
        }
        v += 0.01 * std::sin(2 * pi * 50.0 * t) + noise(rng);
        x[i] = static_cast<float>(std::clamp(v, -0.5, 0.5));
    }
    x[kRate * 3 / 2] = 0.9f;
    return x;
}

std::vector<audio_core::Marker> detect(const std::vector<float>& x) {
    audio_core::AudioData audio;
    audio.samples = x;
    audio.sample_rate = kRate;
    auto markers = audio_core::Pipeline(audio_core::PipelineConfig{}).analyze(audio, false).markers.all();
    audio_core::Marker breath;
    breath.type = audio_core::MarkerType::Breath;
    breath.start_sec = 3.3;
    breath.end_sec = 3.6;
    markers.push_back(breath);
    return markers;
}

audio_core::PolishConfig everything() {
    audio_core::PolishConfig cfg;
    cfg.declip = cfg.dehum = cfg.highpass = cfg.repair_clicks = cfg.denoise = cfg.deess = true;
    cfg.level = cfg.normalize = true;
    cfg.breath_mode = audio_core::BreathMode::RoomTone;
    return cfg;
}

}  // namespace

TEST_CASE("Polishing one channel matches the mono chain", "[polish][channels]") {
    const auto x = speechish(12.0, 1);
    const auto markers = detect(x);
    const auto mono = audio_core::polish(x, kRate, markers, everything());
    const auto one = audio_core::polish_channels({x}, kRate, markers, everything());
    REQUIRE(one.channels.size() == 1);
    REQUIRE(one.channels[0] == mono.samples);
}

TEST_CASE("Polished stereo keeps level differences between channels", "[polish][channels]") {
    // The same source, 6 dB quieter on the right: a linked chain keeps it there.
    const auto left = speechish(12.0, 2);
    auto right = left;
    for (auto& v : right) {
        v *= 0.5f;
    }
    const auto markers = detect(left);
    const auto r = audio_core::polish_channels({left, right}, kRate, markers, everything());
    REQUIRE(r.channels.size() == 2);
    REQUIRE(r.channels[0].size() == left.size());
    REQUIRE(r.channels[1].size() == left.size());
    double a = 0.0;
    double b = 0.0;
    for (std::size_t i = 0; i < left.size(); ++i) {
        a += static_cast<double>(r.channels[0][i]) * r.channels[0][i];
        b += static_cast<double>(r.channels[1][i]) * r.channels[1][i];
    }
    REQUIRE_THAT(10.0 * std::log10(a / b), Catch::Matchers::WithinAbs(6.02, 0.3));
    REQUIRE_THAT(r.report.loudness_after.integrated_lufs, Catch::Matchers::WithinAbs(-16.0, 0.5));
    REQUIRE(r.report.loudness_after.true_peak_dbtp <= -0.99);
}

TEST_CASE("A silent channel stays silent", "[polish][channels]") {
    const auto left = speechish(8.0, 3);
    const std::vector<float> right(left.size(), 0.0f);
    const auto r = audio_core::polish_channels({left, right}, kRate, detect(left), everything());
    for (const float v : r.channels[1]) {
        REQUIRE(v == 0.0f);
    }
}

TEST_CASE("Stereo loudness sums channel power", "[loudness][channels]") {
    const auto x = speechish(5.0, 4);
    const double mono = audio_core::measure_loudness(x, kRate).integrated_lufs;
    const double stereo = audio_core::measure_loudness_channels({x, x}, kRate).integrated_lufs;
    REQUIRE_THAT(stereo - mono, Catch::Matchers::WithinAbs(3.01, 0.02));
}

TEST_CASE("Channels of different length are rejected", "[polish][channels]") {
    REQUIRE_THROWS_AS(audio_core::polish_channels({std::vector<float>(10), std::vector<float>(9)}, kRate, {}, {}),
                      std::invalid_argument);
}

TEST_CASE("Stereo WAV round-trips through load_channels", "[audio_file][channels]") {
    const auto path = (std::filesystem::temp_directory_path() / "roomtone_stereo_roundtrip.wav").string();
    const std::vector<std::vector<float>> in{std::vector<float>(1000, 0.5f), std::vector<float>(1000, -0.25f)};
    audio_core::AudioFile::save_channels(path, in, kRate);
    const auto out = audio_core::AudioFile::load_channels(path);
    const auto mono = audio_core::AudioFile::load(path);
    REQUIRE_NOTHROW(audio_core::AudioFile::load(path, 1.0));
    REQUIRE_THROWS_AS(audio_core::AudioFile::load(path, 0.01), std::runtime_error);
    std::remove(path.c_str());
    REQUIRE(out.sample_rate == kRate);
    REQUIRE(out.channels.size() == 2);
    REQUIRE(out.channels[0].size() == 1000);
    REQUIRE_THAT(out.channels[0][500], Catch::Matchers::WithinAbs(0.5, 1e-4));
    REQUIRE_THAT(out.channels[1][500], Catch::Matchers::WithinAbs(-0.25, 1e-4));
    REQUIRE(mono.source_channels == 2);
    REQUIRE_THAT(mono.samples[500], Catch::Matchers::WithinAbs(0.125, 1e-4));
}
