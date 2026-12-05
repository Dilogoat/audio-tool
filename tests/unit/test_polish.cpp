#include "catch_common.hpp"

#include "audio_core/Pipeline.hpp"
#include "audio_core/Polish.hpp"

#include <cmath>
#include <random>
#include <vector>

namespace {

// Speech-like test signal: syllable bursts of a harmonic tone, a quiet guest
// section, background noise, 60 Hz hum, and a few clipped peaks.
std::vector<float> messy_episode(int sr, double seconds) {
    const double pi = 3.14159265358979323846;
    std::mt19937 rng(42);
    std::normal_distribution<double> noise(0.0, 0.004);
    const auto n = static_cast<std::size_t>(sr * seconds);
    std::vector<float> x(n);
    for (std::size_t i = 0; i < n; ++i) {
        const double t = static_cast<double>(i) / sr;
        const double syllable = std::fmod(t, 0.5) < 0.3 ? 1.0 : 0.0;
        const double speaker = t < seconds / 2 ? 0.9 : 0.08;  // loud host, quiet guest
        double v = 0.0;
        for (int h = 1; h <= 5; ++h) {
            v += std::sin(2 * pi * 150.0 * h * t) / h;
        }
        v = v * 0.5 * speaker * syllable;
        v += 0.01 * std::sin(2 * pi * 60.0 * t) + 0.005 * std::sin(2 * pi * 180.0 * t);
        v += noise(rng);
        x[i] = static_cast<float>(std::clamp(v, -0.45, 0.45));  // hard clip on the host
    }
    return x;
}

}  // namespace

TEST_CASE("Polish with no stages leaves audio untouched", "[polish]") {
    const int sr = 16000;
    const auto x = messy_episode(sr, 4.0);
    audio_core::PolishConfig cfg;
    REQUIRE_FALSE(cfg.any_enabled());
    const auto r = audio_core::polish(x, sr, {}, cfg);
    REQUIRE(r.samples == x);
    REQUIRE(r.report.stages_run.empty());
}

TEST_CASE("Full polish chain produces finite, loudness-normalized output", "[polish]") {
    const int sr = 16000;
    const auto x = messy_episode(sr, 12.0);

    audio_core::PipelineConfig pcfg;
    audio_core::Pipeline pipeline(pcfg);
    audio_core::AudioData audio;
    audio.samples = x;
    audio.sample_rate = sr;
    const auto analysis = pipeline.analyze(audio, false);

    audio_core::PolishConfig cfg;
    cfg.declip = cfg.dehum = cfg.highpass = cfg.repair_clicks = cfg.denoise = cfg.deess = true;
    cfg.level = cfg.normalize = true;
    cfg.breath_mode = audio_core::BreathMode::RoomTone;
    cfg.loudness.target_lufs = -16.0;
    cfg.loudness.true_peak_ceiling_dbtp = -1.0;
    REQUIRE(cfg.any_enabled());

    audio_core::EditConfig cuts;
    cuts.cut_pauses = true;
    cuts.pause_keep_sec = 0.3;

    const auto r = audio_core::polish(x, sr, analysis.markers.all(), cfg, {}, &cuts);
    REQUIRE(r.samples.size() <= x.size());
    for (float s : r.samples) {
        REQUIRE(std::isfinite(s));
        REQUIRE(std::abs(s) <= 1.0f);
    }
    REQUIRE(r.report.hum_detected);
    REQUIRE(r.report.hum_fundamental_hz == Approx(60.0).margin(1.5));
    REQUIRE(r.report.clipping.clipped_percent > 0.0);
    REQUIRE(r.report.loudness_after.integrated_lufs == Approx(-16.0).margin(1.0));
    REQUIRE(r.report.loudness_after.true_peak_dbtp <= -0.9);
    REQUIRE(r.report.stages_run.front() == "declip");
    REQUIRE(r.report.stages_run.back() == "normalize");

    const auto j = r.report.to_json();
    REQUIRE(j.contains("loudness_after"));
    REQUIRE(j.at("hum").at("detected").get<bool>());
}

TEST_CASE("Polish config JSON round trip and partial presets", "[polish]") {
    audio_core::PolishConfig c;
    c.denoise = true;
    c.noise.reduction_db = 9.0;
    c.normalize = true;
    c.loudness.target_lufs = -19.0;
    c.breath_mode = audio_core::BreathMode::RoomTone;

    const auto back = audio_core::PolishConfig::from_json(c.to_json());
    REQUIRE(back.denoise);
    REQUIRE(back.noise.reduction_db == 9.0);
    REQUIRE(back.normalize);
    REQUIRE(back.loudness.target_lufs == -19.0);
    REQUIRE(back.breath_mode == audio_core::BreathMode::RoomTone);
    REQUIRE_FALSE(back.dehum);

    // Booleans and partial objects are both accepted; missing fields keep defaults.
    const auto partial = audio_core::PolishConfig::from_json(
        nlohmann::json::parse(R"({"dehum": true, "normalize": {"target_lufs": -18}, "breaths": "attenuate"})"));
    REQUIRE(partial.dehum);
    REQUIRE_FALSE(partial.normalize);  // object without "enabled" sets params only
    REQUIRE(partial.loudness.target_lufs == -18.0);
    REQUIRE(partial.loudness.true_peak_ceiling_dbtp == audio_core::NormalizeConfig{}.true_peak_ceiling_dbtp);
    REQUIRE(partial.breath_mode == audio_core::BreathMode::Attenuate);

    // Whole pipeline config carries the polish block.
    audio_core::PipelineConfig pc;
    pc.polish = c;
    const auto pc2 = audio_core::PipelineConfig::from_json(pc.to_json());
    REQUIRE(pc2.polish.loudness.target_lufs == -19.0);
}
