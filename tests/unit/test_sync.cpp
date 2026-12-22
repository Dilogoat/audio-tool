#include "catch_common.hpp"

#include "audio_core/Sync.hpp"

#include <cmath>
#include <random>
#include <vector>

namespace {

constexpr double kPi = 3.14159265358979323846;

// An analytic "voice": syllables made of many random partials, so it is
// noise-like (no periodic correlation ambiguity) yet can be evaluated at any
// real-valued time, which lets a test render a drifting local recording exactly.
struct Voice {
    struct Syllable {
        double start, dur;
        std::vector<double> freq, phase, amp;
    };
    std::vector<Syllable> syl;

    Voice(unsigned seed, double total, double turn, bool first_half) {
        std::mt19937 rng(seed);
        std::uniform_real_distribution<double> u(0.0, 1.0);
        for (double t0 = first_half ? 0.0 : turn; t0 < total; t0 += 2 * turn) {
            double t = t0 + 0.1;
            while (t < t0 + turn - 0.3) {
                Syllable s;
                s.start = t;
                s.dur = 0.15 + 0.25 * u(rng);
                for (int i = 0; i < 30; ++i) {
                    s.freq.push_back(120.0 + 3400.0 * u(rng));
                    s.phase.push_back(2 * kPi * u(rng));
                    s.amp.push_back(0.02 / (1.0 + 0.1 * i));
                }
                syl.push_back(s);
                t += s.dur + 0.05 + 0.15 * u(rng);
            }
        }
    }

    double at(double t) const {
        double v = 0.0;
        for (const auto& s : syl) {
            if (t < s.start || t >= s.start + s.dur) {
                continue;
            }
            const double env = std::sin(kPi * (t - s.start) / s.dur);
            for (std::size_t i = 0; i < s.freq.size(); ++i) {
                v += env * s.amp[i] * std::sin(2 * kPi * s.freq[i] * t + s.phase[i]);
            }
        }
        return v;
    }
};

struct DoubleEnder {
    std::vector<float> reference;  // call recording: host + guest + line noise
    std::vector<float> guest;      // guest's local recording, offset + drifting clock
};

DoubleEnder make_double_ender(int sr, double seconds, double offset, double drift_ppm) {
    const Voice host(1, seconds, 5.0, true);
    const Voice guest(2, seconds, 5.0, false);
    std::mt19937 rng(3);
    std::normal_distribution<double> noise(0.0, 0.002);
    DoubleEnder d;
    d.reference.resize(static_cast<std::size_t>(seconds * sr));
    for (std::size_t n = 0; n < d.reference.size(); ++n) {
        const double t = static_cast<double>(n) / sr;
        d.reference[n] = static_cast<float>(host.at(t) + 0.8 * guest.at(t) + noise(rng));
    }
    // Local file time tau maps to call time t = (tau - offset) / b.
    const double b = 1.0 + drift_ppm * 1e-6;
    d.guest.resize(static_cast<std::size_t>((seconds + offset) * sr));
    for (std::size_t m = 0; m < d.guest.size(); ++m) {
        const double tau = static_cast<double>(m) / sr;
        d.guest[m] = static_cast<float>(guest.at((tau - offset) / b) + noise(rng));
    }
    return d;
}

}  // namespace

TEST_CASE("Sync finds offset and clock drift of a double-ender", "[sync]") {
    const int sr = 16000;
    const double seconds = 90.0;
    const double offset = 1.7;
    const double drift = 80.0;
    const auto d = make_double_ender(sr, seconds, offset, drift);

    audio_core::SyncConfig cfg;
    cfg.hop_sec = 5.0;
    const auto r = audio_core::estimate_sync(d.reference, d.guest, sr, cfg);

    REQUIRE(r.coarse_offset_sec == Approx(offset).margin(0.03));
    REQUIRE(r.reliable);
    REQUIRE(r.anchors_used >= 5);
    REQUIRE(r.offset_sec == Approx(offset).margin(0.0005));
    REQUIRE(r.drift_ppm == Approx(drift).margin(5.0));
    REQUIRE(r.residual_ms < 0.5);

    // Rendering onto the call timeline lines the guest up with the call copy.
    const Voice guest(2, seconds, 5.0, false);
    const auto aligned = audio_core::apply_sync(d.guest, sr, r, d.reference.size(), sr);
    REQUIRE(aligned.size() == d.reference.size());
    double num = 0, den_a = 0, den_b = 0;
    const std::size_t from = static_cast<std::size_t>(80.0 * sr);  // late: drift matters most here
    for (std::size_t n = from; n < aligned.size(); ++n) {
        const double truth = guest.at(static_cast<double>(n) / sr);
        num += aligned[n] * truth;
        den_a += static_cast<double>(aligned[n]) * aligned[n];
        den_b += truth * truth;
    }
    REQUIRE(num / std::sqrt(den_a * den_b) > 0.95);
}

TEST_CASE("Sync handles a late-starting track without drift", "[sync]") {
    const int sr = 16000;
    const auto d = make_double_ender(sr, 60.0, -3.25, 0.0);
    // The guest started 3.25 s late, so its file lacks the first 3.25 s.
    audio_core::SyncConfig cfg;
    cfg.hop_sec = 5.0;
    const auto r = audio_core::estimate_sync(d.reference, d.guest, sr, cfg);
    REQUIRE(r.reliable);
    REQUIRE(r.offset_sec == Approx(-3.25).margin(0.0005));
    REQUIRE(std::abs(r.drift_ppm) < 5.0);

    const auto aligned = audio_core::apply_sync(d.guest, sr, r, d.reference.size(), sr);
    for (std::size_t n = 0; n < static_cast<std::size_t>(3.2 * sr); ++n) {
        REQUIRE(aligned[n] == 0.0f);  // nothing recorded yet on the guest side
    }
}

TEST_CASE("Sync reports unrelated recordings as unreliable", "[sync]") {
    const int sr = 8000;
    std::mt19937 rng(9);
    std::normal_distribution<float> n(0.0f, 0.1f);
    std::vector<float> a(static_cast<std::size_t>(sr) * 40), b(static_cast<std::size_t>(sr) * 40);
    for (auto& s : a) s = n(rng);
    for (auto& s : b) s = n(rng);
    audio_core::SyncConfig cfg;
    cfg.hop_sec = 4.0;
    const auto r = audio_core::estimate_sync(a, b, sr, cfg);
    REQUIRE_FALSE(r.reliable);

    const auto empty = audio_core::estimate_sync({}, b, sr);
    REQUIRE_FALSE(empty.reliable);
    REQUIRE(empty.anchors.empty());
}

TEST_CASE("resample_to preserves tone frequency and level", "[sync]") {
    const double f = 1000.0;
    std::vector<float> x(48000);
    for (std::size_t n = 0; n < x.size(); ++n) {
        x[n] = static_cast<float>(0.5 * std::sin(2 * kPi * f * static_cast<double>(n) / 48000.0));
    }
    for (int to : {16000, 44100, 96000}) {
        const auto y = audio_core::resample_to(x, 48000, to);
        REQUIRE(y.size() == static_cast<std::size_t>(to));
        double err = 0.0;
        double ref = 0.0;
        for (std::size_t n = 100; n + 100 < y.size(); ++n) {
            const double truth = 0.5 * std::sin(2 * kPi * f * static_cast<double>(n) / to);
            err += (y[n] - truth) * (y[n] - truth);
            ref += truth * truth;
        }
        REQUIRE(10.0 * std::log10(ref / err) > 60.0);  // > 60 dB SNR
    }
    REQUIRE(audio_core::resample_to(x, 48000, 48000) == x);
}
