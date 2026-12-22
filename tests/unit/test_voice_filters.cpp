#include "catch_common.hpp"

#include "audio_core/Biquad.hpp"
#include "audio_core/VoiceFilters.hpp"

#include <cmath>
#include <cstdint>
#include <limits>
#include <random>
#include <vector>

using namespace audio_core;

namespace {

constexpr double kPi = 3.14159265358979323846;

// Deterministic white noise in [-amp, amp] (mt19937 output is standardised).
std::vector<float> noise(std::size_t n, double amp, std::uint32_t seed) {
    std::mt19937 gen(seed);
    std::vector<float> out(n);
    for (auto& v : out) {
        v = static_cast<float>(amp * (static_cast<double>(gen()) / 4294967295.0 * 2.0 - 1.0));
    }
    return out;
}

void add_sine(std::vector<float>& x, int sr, double freq, double amp) {
    for (std::size_t i = 0; i < x.size(); ++i) {
        x[i] += static_cast<float>(amp * std::sin(2.0 * kPi * freq * static_cast<double>(i) / sr));
    }
}

// Amplitude of a sinusoid at `freq` within [from, to) via a Hann-windowed Goertzel.
double tone_amp(const std::vector<float>& x, int sr, double freq, std::size_t from, std::size_t to) {
    const std::size_t n = to - from;
    const double coeff = 2.0 * std::cos(2.0 * kPi * freq / sr);
    double s1 = 0.0, s2 = 0.0;
    for (std::size_t i = 0; i < n; ++i) {
        const double w = 0.5 - 0.5 * std::cos(2.0 * kPi * static_cast<double>(i) / static_cast<double>(n));
        const double s0 = x[from + i] * w + coeff * s1 - s2;
        s2 = s1;
        s1 = s0;
    }
    const double mag = std::sqrt(std::max(0.0, s1 * s1 + s2 * s2 - coeff * s1 * s2));
    return 4.0 * mag / static_cast<double>(n);
}

double db(double ratio) { return 20.0 * std::log10(ratio); }

// Energy of x inside [from, to) after a test-side band filter.
double band_energy(const std::vector<float>& x, const std::vector<BiquadCoeffs>& filt, std::size_t from,
                   std::size_t to) {
    BiquadCascade c(filt);
    double acc = 0.0;
    for (std::size_t i = 0; i < to; ++i) {
        const double y = c.process(x[i]);
        if (i >= from) {
            acc += y * y;
        }
    }
    return acc;
}

std::vector<float> hum_signal(int sr, double f0, double seconds, std::uint32_t seed) {
    auto x = noise(static_cast<std::size_t>(seconds * sr), 0.003, seed);
    add_sine(x, sr, 1000.0, 0.2);
    for (int h = 1; h <= 5; ++h) {
        add_sine(x, sr, h * f0, 0.02 / h);
    }
    return x;
}

bool all_finite(const std::vector<float>& x) {
    for (const float v : x) {
        if (!std::isfinite(v)) return false;
    }
    return true;
}

}  // namespace

// ---------------------------------------------------------------------------
// Hum
// ---------------------------------------------------------------------------

TEST_CASE("Hum: 60 Hz family is detected and notched, 1 kHz untouched", "[voice][hum]") {
    const int sr = 48000;
    const auto x = hum_signal(sr, 60.0, 6.0, 1);
    const auto res = remove_hum(x, sr);
    REQUIRE(res.samples.size() == x.size());
    REQUIRE(res.hum_detected);
    REQUIRE(res.fundamental_hz == Approx(60.0).margin(0.06));
    REQUIRE(res.hum_level_db < -30.0);
    REQUIRE(res.hum_level_db > -45.0);

    const std::size_t from = 3 * sr, to = 6 * sr;  // after the notch transients settle
    REQUIRE(db(tone_amp(res.samples, sr, 60.0, from, to) / tone_amp(x, sr, 60.0, from, to)) <= -20.0);
    REQUIRE(db(tone_amp(res.samples, sr, 120.0, from, to) / tone_amp(x, sr, 120.0, from, to)) <= -20.0);
    REQUIRE(std::abs(db(tone_amp(res.samples, sr, 1000.0, from, to) / tone_amp(x, sr, 1000.0, from, to))) <= 0.5);
    REQUIRE(all_finite(res.samples));
}

TEST_CASE("Hum: 50 Hz family is detected as 50, including drift", "[voice][hum]") {
    const int sr = 44100;
    for (const double f0 : {50.0, 50.6, 49.3}) {
        const auto x = hum_signal(sr, f0, 6.0, 2);
        const auto res = remove_hum(x, sr);
        REQUIRE(res.hum_detected);
        REQUIRE(res.fundamental_hz == Approx(f0).margin(0.06));
        const std::size_t from = 3 * sr, to = 6 * sr;
        REQUIRE(db(tone_amp(res.samples, sr, f0, from, to) / tone_amp(x, sr, f0, from, to)) <= -20.0);
        REQUIRE(std::abs(db(tone_amp(res.samples, sr, 1000.0, from, to) / tone_amp(x, sr, 1000.0, from, to))) <=
                0.5);
    }
}

TEST_CASE("Hum: detection favours quiet passages", "[voice][hum]") {
    // Loud low-frequency "speech" in 3 of every 4 seconds masks the hum lines
    // (its spectral density around 60-300 Hz exceeds the hum); the hum is only
    // exposed in the gaps.
    const int sr = 48000;
    auto x = hum_signal(sr, 60.0, 8.0, 3);
    auto loud = noise(x.size(), 1.0, 4);
    BiquadCascade(design_butterworth(BiquadType::Lowpass, sr, 300.0, 4)).process(loud);
    double acc = 0.0;
    for (const float v : loud) acc += static_cast<double>(v) * v;
    const auto gain = static_cast<float>(0.25 / std::sqrt(acc / static_cast<double>(loud.size())));
    for (auto& v : loud) v *= gain;
    for (std::size_t i = 0; i < x.size(); ++i) {
        if ((i / sr) % 4 != 0) {
            x[i] += loud[i];
        }
    }
    const auto res = remove_hum(x, sr);
    REQUIRE(res.hum_detected);
    REQUIRE(res.fundamental_hz == Approx(60.0).margin(0.06));
}

TEST_CASE("Hum: clean input is returned unchanged", "[voice][hum]") {
    const int sr = 48000;
    auto x = noise(static_cast<std::size_t>(5 * sr), 0.01, 5);
    add_sine(x, sr, 1000.0, 0.2);
    add_sine(x, sr, 440.0, 0.1);
    const auto res = remove_hum(x, sr);
    REQUIRE_FALSE(res.hum_detected);
    REQUIRE(res.fundamental_hz == 0.0);
    REQUIRE(res.samples == x);
}

TEST_CASE("Hum: forced fundamental notches without detection", "[voice][hum]") {
    const int sr = 16000;
    auto x = noise(static_cast<std::size_t>(3 * sr), 0.01, 6);
    add_sine(x, sr, 60.0, 0.002);
    HumConfig cfg;
    cfg.auto_detect = false;
    cfg.fundamental_hz = 60.0;
    const auto res = remove_hum(x, sr, cfg);
    REQUIRE(res.fundamental_hz == 60.0);
    REQUIRE(res.samples.size() == x.size());
    REQUIRE(db(tone_amp(res.samples, sr, 60.0, sr, 3 * sr) / tone_amp(x, sr, 60.0, sr, 3 * sr)) <= -15.0);

    HumConfig off;
    off.auto_detect = false;
    const auto none = remove_hum(x, sr, off);
    REQUIRE_FALSE(none.hum_detected);
    REQUIRE(none.samples == x);
}

TEST_CASE("Hum: 16 kHz sample rate and edge cases", "[voice][hum]") {
    const int sr = 16000;
    const auto x = hum_signal(sr, 60.0, 4.0, 7);
    const auto res = remove_hum(x, sr);
    REQUIRE(res.hum_detected);
    REQUIRE(res.fundamental_hz == Approx(60.0).margin(0.06));
    REQUIRE(db(tone_amp(res.samples, sr, 60.0, 2 * sr, 4 * sr) / tone_amp(x, sr, 60.0, 2 * sr, 4 * sr)) <= -20.0);

    REQUIRE(remove_hum({}, sr).samples.empty());
    const std::vector<float> tiny(100, 0.1f);
    const auto t = remove_hum(tiny, sr);
    REQUIRE_FALSE(t.hum_detected);
    REQUIRE(t.samples == tiny);

    auto bad = hum_signal(8000, 50.0, 2.0, 8);
    bad[100] = std::numeric_limits<float>::quiet_NaN();
    bad[200] = std::numeric_limits<float>::infinity();
    const auto b = remove_hum(bad, 8000);
    REQUIRE(b.samples.size() == bad.size());
    REQUIRE(all_finite(b.samples));
}

// ---------------------------------------------------------------------------
// High-pass + plosives
// ---------------------------------------------------------------------------

TEST_CASE("High-pass removes 30 Hz rumble while 1 kHz passes", "[voice][plosive]") {
    const int sr = 48000;
    std::vector<float> x(static_cast<std::size_t>(2 * sr), 0.0f);
    add_sine(x, sr, 30.0, 0.3);
    add_sine(x, sr, 1000.0, 0.3);
    const std::size_t from = sr, to = 2 * sr;
    for (const int order : {2, 4}) {
        PlosiveConfig cfg;
        cfg.highpass_order = order;
        const auto res = apply_highpass_and_plosive(x, sr, cfg);
        REQUIRE(res.samples.size() == x.size());
        REQUIRE(res.plosives_suppressed == 0);
        const double rumble_db = db(tone_amp(res.samples, sr, 30.0, from, to) / tone_amp(x, sr, 30.0, from, to));
        REQUIRE(rumble_db <= (order == 2 ? -15.0 : -30.0));
        REQUIRE(std::abs(db(tone_amp(res.samples, sr, 1000.0, from, to) / tone_amp(x, sr, 1000.0, from, to))) <=
                0.1);
    }
}

TEST_CASE("Plosive LF bursts are counted and attenuated only in the low band", "[voice][plosive]") {
    const int sr = 48000;
    const double seconds = 4.0;
    auto x = noise(static_cast<std::size_t>(seconds * sr), 0.002, 9);
    add_sine(x, sr, 1000.0, 0.05);
    const std::vector<double> starts = {0.5, 1.3, 2.1, 2.9};
    const double burst_len = 0.05;
    for (const double t0 : starts) {
        const auto s = static_cast<std::size_t>(t0 * sr);
        const auto len = static_cast<std::size_t>(burst_len * sr);
        for (std::size_t i = 0; i < len; ++i) {
            const double w = 0.5 - 0.5 * std::cos(2.0 * kPi * static_cast<double>(i) / static_cast<double>(len));
            x[s + i] += static_cast<float>(0.6 * w * std::sin(2.0 * kPi * 100.0 * static_cast<double>(i) / sr));
        }
    }

    PlosiveConfig on;
    PlosiveConfig off;
    off.suppress_plosives = false;
    const auto with = apply_highpass_and_plosive(x, sr, on);
    const auto without = apply_highpass_and_plosive(x, sr, off);
    REQUIRE(with.samples.size() == x.size());
    REQUIRE(with.plosives_suppressed == static_cast<int>(starts.size()));
    REQUIRE(without.plosives_suppressed == 0);
    REQUIRE(all_finite(with.samples));

    const auto lp = design_butterworth(BiquadType::Lowpass, sr, 150.0, 4);
    const auto hp = design_butterworth(BiquadType::Highpass, sr, 600.0, 4);
    for (const double t0 : starts) {
        const auto s = static_cast<std::size_t>(t0 * sr);
        const auto e = static_cast<std::size_t>((t0 + burst_len + 0.01) * sr);
        const double lf_red = 10.0 * std::log10(band_energy(with.samples, lp, s, e) / band_energy(without.samples, lp, s, e));
        REQUIRE(lf_red <= -10.0);
        // The 1 kHz content during the burst is left (almost) alone.
        const double hf_change =
            10.0 * std::log10(band_energy(with.samples, hp, s, e) / band_energy(without.samples, hp, s, e));
        REQUIRE(std::abs(hf_change) <= 0.5);

        // Well away from the bursts the output is bit-identical to the plain high-pass.
        const auto q0 = static_cast<std::size_t>((t0 + 0.45) * sr);
        const auto q1 = static_cast<std::size_t>((t0 + 0.75) * sr);
        for (std::size_t i = q0; i < q1; ++i) {
            REQUIRE(with.samples[i] == without.samples[i]);
        }
    }
}

TEST_CASE("Steady low-frequency content is not treated as a plosive", "[voice][plosive]") {
    const int sr = 44100;
    std::vector<float> x(static_cast<std::size_t>(3 * sr), 0.0f);
    add_sine(x, sr, 110.0, 0.3);  // e.g. a low male voice fundamental
    add_sine(x, sr, 1000.0, 0.05);
    const auto res = apply_highpass_and_plosive(x, sr);
    REQUIRE(res.plosives_suppressed == 0);

    PlosiveConfig off;
    off.suppress_plosives = false;
    REQUIRE(res.samples == apply_highpass_and_plosive(x, sr, off).samples);
}

TEST_CASE("High-pass/plosive handles 16 kHz, empty and short input", "[voice][plosive]") {
    const int sr = 16000;
    auto x = noise(static_cast<std::size_t>(2 * sr), 0.002, 10);
    add_sine(x, sr, 1000.0, 0.05);
    const auto s = static_cast<std::size_t>(1.0 * sr);
    const auto len = static_cast<std::size_t>(0.05 * sr);
    for (std::size_t i = 0; i < len; ++i) {
        const double w = 0.5 - 0.5 * std::cos(2.0 * kPi * static_cast<double>(i) / static_cast<double>(len));
        x[s + i] += static_cast<float>(0.6 * w * std::sin(2.0 * kPi * 100.0 * static_cast<double>(i) / sr));
    }
    PlosiveConfig cfg;
    cfg.highpass_order = 4;
    const auto res = apply_highpass_and_plosive(x, sr, cfg);
    REQUIRE(res.samples.size() == x.size());
    REQUIRE(res.plosives_suppressed == 1);

    REQUIRE(apply_highpass_and_plosive({}, sr).samples.empty());
    const std::vector<float> tiny = {0.5f, -0.5f, std::numeric_limits<float>::quiet_NaN()};
    const auto t = apply_highpass_and_plosive(tiny, sr);
    REQUIRE(t.samples.size() == 3);
    REQUIRE(all_finite(t.samples));
}

// ---------------------------------------------------------------------------
// De-esser
// ---------------------------------------------------------------------------

namespace {

// 500 Hz "voice" tone plus band-limited noise bursts ("sibilants").
std::vector<float> sibilant_signal(int sr, double band_lo, double band_hi, const std::vector<double>& starts,
                                   double burst_len) {
    auto x = noise(static_cast<std::size_t>(3 * sr), 0.0005, 11);
    add_sine(x, sr, 500.0, 0.05);
    auto ns = noise(x.size(), 1.0, 12);
    BiquadCascade band(design_butterworth(BiquadType::Highpass, sr, band_lo, 4));
    for (const auto& c : design_butterworth(BiquadType::Lowpass, sr, band_hi, 4)) {
        band.add(c);
    }
    band.process(ns);
    double acc = 0.0;
    for (const float v : ns) acc += static_cast<double>(v) * v;
    const double scale = 0.25 / std::sqrt(acc / static_cast<double>(ns.size()));
    const auto len = static_cast<std::size_t>(burst_len * sr);
    const auto ramp = static_cast<std::size_t>(0.005 * sr);
    for (const double t0 : starts) {
        const auto s = static_cast<std::size_t>(t0 * sr);
        for (std::size_t i = 0; i < len; ++i) {
            double w = 1.0;
            if (i < ramp) w = 0.5 - 0.5 * std::cos(kPi * static_cast<double>(i) / ramp);
            if (len - i < ramp) w = 0.5 - 0.5 * std::cos(kPi * static_cast<double>(len - i) / ramp);
            x[s + i] += static_cast<float>(scale * w * ns[s + i]);
        }
    }
    return x;
}

}  // namespace

TEST_CASE("De-esser reduces 6-8 kHz bursts and leaves a 500 Hz tone alone", "[voice][deess]") {
    const int sr = 48000;
    const std::vector<double> starts = {0.5, 1.2, 1.9, 2.6};
    const double burst_len = 0.08;
    const auto x = sibilant_signal(sr, 6000.0, 8000.0, starts, burst_len);
    const auto res = apply_deesser(x, sr);
    REQUIRE(res.samples.size() == x.size());
    REQUIRE(res.events == static_cast<int>(starts.size()));
    REQUIRE(res.max_reduction_applied_db > 6.0);
    REQUIRE(res.max_reduction_applied_db <= 10.0 + 1e-9);
    REQUIRE(all_finite(res.samples));

    auto band = design_butterworth(BiquadType::Highpass, sr, 6000.0, 4);
    for (const auto& c : design_butterworth(BiquadType::Lowpass, sr, 8000.0, 4)) band.push_back(c);
    for (const double t0 : starts) {
        const auto s = static_cast<std::size_t>(t0 * sr);
        const auto e = static_cast<std::size_t>((t0 + burst_len) * sr);
        const double red = 10.0 * std::log10(band_energy(res.samples, band, s, e) / band_energy(x, band, s, e));
        // Centre of the band is cut by the full 10 dB, the skirts of the 2nd-order
        // dynamic band-cut by less, so the 6-8 kHz energy drops by ~5.5 dB overall.
        REQUIRE(red <= -4.5);
        // 500 Hz during the burst: within 0.1 dB.
        REQUIRE(std::abs(db(tone_amp(res.samples, sr, 500.0, s, e) / tone_amp(x, sr, 500.0, s, e))) <= 0.1);
        // Between bursts the signal is untouched.
        const auto q0 = static_cast<std::size_t>((t0 + burst_len + 0.40) * sr);
        const auto q1 = static_cast<std::size_t>((t0 + burst_len + 0.60) * sr);
        for (std::size_t i = q0; i < std::min(q1, x.size()); ++i) {
            REQUIRE(res.samples[i] == x[i]);
        }
    }
    REQUIRE(std::abs(db(tone_amp(res.samples, sr, 500.0, 0, x.size()) / tone_amp(x, sr, 500.0, 0, x.size()))) <= 0.1);
}

TEST_CASE("De-esser does not dull voiced, non-sibilant speech", "[voice][deess]") {
    const int sr = 48000;
    auto x = noise(static_cast<std::size_t>(2 * sr), 0.001, 13);
    for (int h = 1; h * 150.0 < 4000.0; ++h) {
        add_sine(x, sr, h * 150.0, 0.15 / h);
    }
    // 20 ms fade-in: a hard onset is a genuine broadband click.
    const auto fade = static_cast<std::size_t>(0.02 * sr);
    for (std::size_t i = 0; i < fade; ++i) {
        x[i] *= static_cast<float>(static_cast<double>(i) / static_cast<double>(fade));
    }
    const auto res = apply_deesser(x, sr);
    REQUIRE(res.events == 0);
    REQUIRE(res.max_reduction_applied_db == 0.0);
    REQUIRE(res.samples == x);
}

TEST_CASE("De-esser works at 16 kHz and handles degenerate input", "[voice][deess]") {
    const int sr = 16000;
    const std::vector<double> starts = {0.5, 1.5};
    const auto x = sibilant_signal(sr, 5800.0, 7000.0, starts, 0.08);
    const auto res = apply_deesser(x, sr);
    REQUIRE(res.samples.size() == x.size());
    REQUIRE(res.events == 2);
    auto band = design_butterworth(BiquadType::Highpass, sr, 5800.0, 4);
    for (const auto& c : design_butterworth(BiquadType::Lowpass, sr, 7000.0, 4)) band.push_back(c);
    for (const double t0 : starts) {
        const auto s = static_cast<std::size_t>(t0 * sr);
        const auto e = static_cast<std::size_t>((t0 + 0.08) * sr);
        REQUIRE(10.0 * std::log10(band_energy(res.samples, band, s, e) / band_energy(x, band, s, e)) <= -6.0);
    }

    REQUIRE(apply_deesser({}, sr).samples.empty());
    const std::vector<float> tiny = {0.1f, std::numeric_limits<float>::infinity(), -0.1f};
    const auto t = apply_deesser(tiny, sr);
    REQUIRE(t.samples.size() == 3);
    REQUIRE(all_finite(t.samples));
    // 8 kHz: band clamps to 2.4-3.6 kHz; must run without trouble.
    const auto low = apply_deesser(sibilant_signal(8000, 2500.0, 3500.0, {1.0}, 0.08), 8000);
    REQUIRE(all_finite(low.samples));
}
