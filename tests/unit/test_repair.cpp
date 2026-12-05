#include "catch_common.hpp"

#include "audio_core/Markers.hpp"
#include "audio_core/Repair.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

namespace {

using audio_core::Marker;
using audio_core::MarkerType;

Marker make(MarkerType type, double start, double end) {
    Marker m;
    m.type = type;
    m.start_sec = start;
    m.end_sec = end;
    m.score = 1.0;
    return m;
}

// Deterministic uniform noise in [-1, 1].
struct Lcg {
    std::uint32_t state = 12345u;
    float next() {
        state = state * 1664525u + 1013904223u;
        return static_cast<float>(state >> 8) / static_cast<float>(1u << 24) * 2.0f - 1.0f;
    }
};

std::vector<float> sum_of_sines(int sr, double seconds) {
    const std::size_t n = static_cast<std::size_t>(sr * seconds);
    std::vector<float> x(n);
    for (std::size_t i = 0; i < n; ++i) {
        const double t = static_cast<double>(i) / sr;
        x[i] = static_cast<float>(0.25 * std::sin(2 * M_PI * 220.0 * t) +
                                  0.15 * std::sin(2 * M_PI * 347.0 * t + 0.5) +
                                  0.10 * std::sin(2 * M_PI * 1130.0 * t + 1.3));
    }
    return x;
}

std::vector<float> sine(int sr, double seconds, double freq, double amp) {
    const std::size_t n = static_cast<std::size_t>(sr * seconds);
    std::vector<float> x(n);
    for (std::size_t i = 0; i < n; ++i) {
        x[i] = static_cast<float>(amp * std::sin(2 * M_PI * freq * static_cast<double>(i) / sr));
    }
    return x;
}

std::vector<float> clip(std::vector<float> x, float level) {
    for (auto& v : x) {
        v = std::clamp(v, -level, level);
    }
    return x;
}

// Speech-like: glottal-ish harmonic series with vibrato, syllabic envelope and
// a little noise, normalised to a 0.9 peak.
std::vector<float> speech_like(int sr, double seconds) {
    const std::size_t n = static_cast<std::size_t>(sr * seconds);
    std::vector<float> x(n);
    Lcg rng;
    double phase = 0.0;
    for (std::size_t i = 0; i < n; ++i) {
        const double t = static_cast<double>(i) / sr;
        const double f0 = 120.0 + 15.0 * std::sin(2 * M_PI * 3.0 * t);
        phase += 2 * M_PI * f0 / sr;
        double v = 0.0;
        for (int h = 1; h <= 20; ++h) {
            const double f = h * f0;
            const double formant = 1.0 + 2.0 * std::exp(-std::pow((f - 700.0) / 200.0, 2)) +
                                   1.5 * std::exp(-std::pow((f - 1200.0) / 250.0, 2));
            v += formant / h * std::sin(h * phase + 0.3 * h);
        }
        const double env = 0.5 - 0.5 * std::cos(2 * M_PI * 4.0 * t);
        x[i] = static_cast<float>(v * env + 0.01 * rng.next());
    }
    float peak = 0.0f;
    for (const float v : x) {
        peak = std::max(peak, std::fabs(v));
    }
    for (auto& v : x) {
        v *= 0.9f / peak;
    }
    return x;
}

double rms_error(const std::vector<float>& a, const std::vector<float>& b, std::size_t s, std::size_t e) {
    double acc = 0.0;
    for (std::size_t i = s; i < e; ++i) {
        const double d = static_cast<double>(a[i]) - b[i];
        acc += d * d;
    }
    return std::sqrt(acc / static_cast<double>(e - s));
}

bool all_finite(const std::vector<float>& x) {
    return std::all_of(x.begin(), x.end(), [](float v) { return std::isfinite(v); });
}

}  // namespace

TEST_CASE("ar_interpolate restores a gap in a sum of sines", "[repair]") {
    const int sr = 16000;
    const auto clean = sum_of_sines(sr, 0.5);
    auto x = clean;
    std::fill(x.begin() + 4000, x.begin() + 4160, 0.0f);  // 10 ms dropout
    REQUIRE(audio_core::ar_interpolate(x, 4000, 160));
    REQUIRE(rms_error(x, clean, 4000, 4160) < 0.01);
    REQUIRE(x[3999] == clean[3999]);
    REQUIRE(x[4160] == clean[4160]);
}

TEST_CASE("ar_interpolate falls back without NaN on silence and at edges", "[repair]") {
    std::vector<float> silent(1000, 0.0f);
    REQUIRE_FALSE(audio_core::ar_interpolate(silent, 100, 50));
    REQUIRE(all_finite(silent));

    std::vector<float> tiny{0.1f, 0.2f, 0.3f};
    audio_core::ar_interpolate(tiny, 1, 1);
    REQUIRE(all_finite(tiny));
    audio_core::ar_interpolate(tiny, 10, 5);  // out of range: no-op
    REQUIRE(tiny.size() == 3);
}

TEST_CASE("repair_clicks removes impulsive clicks from a sum of sines", "[repair]") {
    for (const int sr : {16000, 44100}) {
        const auto clean = sum_of_sines(sr, 1.0);
        auto dirty = clean;
        Lcg rng;
        std::vector<Marker> markers;
        const double starts[] = {0.1, 0.3, 0.52, 0.7, 0.9};
        for (const double st : starts) {
            const std::size_t s = static_cast<std::size_t>(st * sr);
            const std::size_t len = static_cast<std::size_t>(0.002 * sr);  // 2 ms click
            for (std::size_t i = s; i < s + len; ++i) {
                dirty[i] = std::clamp(dirty[i] + 0.8f * rng.next(), -1.0f, 1.0f);
            }
            markers.push_back(make(MarkerType::Click, st, st + 0.002));
        }
        markers.push_back(make(MarkerType::Breath, 0.2, 0.25));  // ignored

        const auto res = audio_core::repair_clicks(dirty, sr, markers);
        REQUIRE(res.repaired == 5);
        REQUIRE(res.skipped == 0);
        REQUIRE(res.samples.size() == dirty.size());
        REQUIRE(all_finite(res.samples));

        for (const double st : starts) {
            const std::size_t s = static_cast<std::size_t>(st * sr);
            const std::size_t e = s + static_cast<std::size_t>(0.002 * sr);
            const double before = rms_error(dirty, clean, s, e);
            const double after = rms_error(res.samples, clean, s, e);
            INFO("sr " << sr << " click at " << st << " before " << before << " after " << after);
            REQUIRE(after < 0.1 * before);
        }
        // Audio away from the clicks is untouched, including the breath region.
        for (std::size_t i = static_cast<std::size_t>(0.2 * sr); i < static_cast<std::size_t>(0.25 * sr); ++i) {
            REQUIRE(res.samples[i] == dirty[i]);
        }
    }
}

TEST_CASE("repair_clicks skips oversize regions and merges overlaps", "[repair]") {
    const int sr = 16000;
    const auto clean = sum_of_sines(sr, 1.0);
    auto dirty = clean;
    for (std::size_t i = 8000; i < 8800; ++i) {
        dirty[i] = 0.9f;  // 50 ms corruption: too long to repair
    }
    const std::vector<Marker> markers{
        make(MarkerType::Click, 0.5, 0.55),
        make(MarkerType::Click, 0.2, 0.203),
        make(MarkerType::Click, 0.202, 0.205),  // overlaps the previous one
    };
    const auto res = audio_core::repair_clicks(dirty, sr, markers);
    REQUIRE(res.skipped == 1);
    REQUIRE(res.repaired == 1);
    for (std::size_t i = 8000; i < 8800; ++i) {
        REQUIRE(res.samples[i] == dirty[i]);
    }

    audio_core::ClickRepairConfig cfg;
    cfg.max_gap_ms = 60.0;
    const auto res2 = audio_core::repair_clicks(dirty, sr, markers, cfg);
    REQUIRE(res2.skipped == 0);
    REQUIRE(res2.repaired == 2);
    REQUIRE(all_finite(res2.samples));
}

TEST_CASE("repair_clicks handles edge markers and empty input", "[repair]") {
    const int sr = 8000;
    const auto clean = sum_of_sines(sr, 0.25);
    const double dur = static_cast<double>(clean.size()) / sr;
    const std::vector<Marker> markers{
        make(MarkerType::Click, 0.0, 0.002),
        make(MarkerType::Click, -0.01, 0.001),
        make(MarkerType::Click, dur - 0.002, dur + 0.01),
        make(MarkerType::Click, dur + 1.0, dur + 1.1),  // entirely outside
        make(MarkerType::Click, 0.1, 0.1),              // zero length
    };
    const auto res = audio_core::repair_clicks(clean, sr, markers);
    REQUIRE(res.samples.size() == clean.size());
    REQUIRE(all_finite(res.samples));
    REQUIRE(res.repaired == 3);
    for (const float v : res.samples) {
        REQUIRE(std::fabs(v) <= 1.0f);
    }

    const auto empty = audio_core::repair_clicks({}, sr, markers);
    REQUIRE(empty.samples.empty());
    REQUIRE(empty.repaired == 0);

    // Very short input with a click covering almost everything.
    const std::vector<float> few{0.1f, 0.5f, -0.2f, 0.05f};
    const auto r2 = audio_core::repair_clicks(few, sr, {make(MarkerType::Click, 0.0, 0.0004)});
    REQUIRE(r2.samples.size() == few.size());
    REQUIRE(all_finite(r2.samples));
}

TEST_CASE("detect_clipping finds a sine clipped at 0.6", "[repair]") {
    const int sr = 16000;
    const auto clipped = clip(sine(sr, 1.0, 250.0, 0.8), 0.6f);
    const auto a = audio_core::detect_clipping(clipped, sr);
    REQUIRE_FALSE(a.regions.empty());
    REQUIRE(a.clip_level == Approx(0.6f));
    // |0.8 sin| >= 0.6 for 1 - (2/pi) asin(0.75) ~= 46% of the time.
    REQUIRE(a.clipped_percent == Approx(46.0).margin(4.0));
    // Clipping on every half cycle merges into one region spanning the file.
    REQUIRE(a.regions.size() == 1);
    REQUIRE(a.regions.front().start_sec < 0.01);
    REQUIRE(a.regions.front().end_sec > 0.99);
}

TEST_CASE("detect_clipping finds clipping below full scale only where it occurs", "[repair]") {
    const int sr = 48000;
    auto x = sine(sr, 2.0, 180.0, 0.3);
    // Loud passage between 0.5 s and 0.7 s clipped at 0.7.
    for (std::size_t i = 24000; i < 33600; ++i) {
        x[i] = std::clamp(x[i] * 4.0f, -0.7f, 0.7f);
    }
    const auto a = audio_core::detect_clipping(x, sr);
    REQUIRE(a.clip_level == Approx(0.7f));
    REQUIRE(a.regions.size() == 1);
    REQUIRE(a.regions.front().start_sec == Approx(0.5).margin(0.01));
    REQUIRE(a.regions.front().end_sec == Approx(0.7).margin(0.01));
}

TEST_CASE("detect_clipping reports nothing for unclipped audio", "[repair]") {
    for (const int sr : {16000, 48000}) {
        const auto speech = speech_like(sr, 2.0);
        const auto a = audio_core::detect_clipping(speech, sr);
        REQUIRE(a.regions.empty());
        REQUIRE(a.clipped_percent == 0.0);
        REQUIRE(a.clip_level == Approx(0.9f));
    }
    // A smooth low-frequency peak spans several samples within 0.5% of the max
    // at high rates but is not clipping.
    const auto low = sine(96000, 0.1, 60.0, 0.9);
    REQUIRE(audio_core::detect_clipping(low, 96000).regions.empty());

    REQUIRE(audio_core::detect_clipping({}, 16000).regions.empty());
    REQUIRE(audio_core::detect_clipping(std::vector<float>(100, 0.0f), 16000).regions.empty());
}

TEST_CASE("declip reconstructs a sine clipped at 0.6", "[repair]") {
    const int sr = 16000;
    const auto clean = sine(sr, 1.0, 250.0, 0.8);
    const auto clipped = clip(clean, 0.6f);
    const auto res = audio_core::declip(clipped, sr);
    REQUIRE(res.samples.size() == clipped.size());
    REQUIRE(all_finite(res.samples));
    REQUIRE(res.regions_repaired > 400);  // two runs per 4 ms cycle
    REQUIRE(res.headroom_gain_db == 0.0);

    const double before = rms_error(clipped, clean, 0, clean.size());
    const double after = rms_error(res.samples, clean, 0, clean.size());
    INFO("before " << before << " after " << after);
    REQUIRE(after < 0.25 * before);
    // Constraint: reconstructed samples keep the clipped sign and level.
    for (std::size_t i = 0; i < clipped.size(); ++i) {
        if (clipped[i] >= 0.6f) {
            REQUIRE(res.samples[i] >= 0.6f - 1e-6f);
        } else if (clipped[i] <= -0.6f) {
            REQUIRE(res.samples[i] <= -0.6f + 1e-6f);
        }
    }
}

TEST_CASE("declip adds headroom when the reconstruction exceeds full scale", "[repair]") {
    const int sr = 44100;
    const auto clean = sine(sr, 0.5, 300.0, 1.2);
    const auto clipped = clip(clean, 1.0f);
    const auto res = audio_core::declip(clipped, sr);
    REQUIRE(res.regions_repaired > 0);
    REQUIRE(res.headroom_gain_db < 0.0);
    float peak = 0.0f;
    for (const float v : res.samples) {
        peak = std::max(peak, std::fabs(v));
    }
    REQUIRE(peak <= 0.9801f);
    REQUIRE(peak > 0.9f);

    audio_core::DeclipConfig cfg;
    cfg.apply_headroom = false;
    const auto hard = audio_core::declip(clipped, sr, cfg);
    REQUIRE(hard.headroom_gain_db == 0.0);
    for (const float v : hard.samples) {
        REQUIRE(std::fabs(v) <= 1.0f);
    }
}

TEST_CASE("declip leaves unclipped audio and empty input alone", "[repair]") {
    const int sr = 16000;
    const auto speech = speech_like(sr, 1.0);
    const auto res = audio_core::declip(speech, sr);
    REQUIRE(res.regions_repaired == 0);
    REQUIRE(res.samples == speech);

    const auto empty = audio_core::declip({}, sr);
    REQUIRE(empty.samples.empty());

    // Runs longer than max_run_ms are not touched.
    auto square = sine(sr, 0.5, 20.0, 0.9);
    square = clip(square, 0.3f);  // 20 Hz: ~20 ms flat tops
    const auto sq = audio_core::declip(square, sr);
    REQUIRE(sq.regions_repaired == 0);
    REQUIRE(sq.samples == square);
}
