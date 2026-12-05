#include "catch_common.hpp"

#include "audio_core/Biquad.hpp"

#include <cmath>
#include <limits>
#include <vector>

using audio_core::BiquadCascade;
using audio_core::BiquadType;
using audio_core::biquad_magnitude_db;
using audio_core::design_biquad;
using audio_core::design_butterworth;

namespace {

constexpr double kPi = 3.14159265358979323846;

std::vector<float> sine(int sr, double freq, double amp, double seconds) {
    std::vector<float> out(static_cast<std::size_t>(seconds * sr));
    for (std::size_t i = 0; i < out.size(); ++i) {
        out[i] = static_cast<float>(amp * std::sin(2.0 * kPi * freq * static_cast<double>(i) / sr));
    }
    return out;
}

double rms(const std::vector<float>& x, std::size_t from) {
    double acc = 0.0;
    for (std::size_t i = from; i < x.size(); ++i) {
        acc += static_cast<double>(x[i]) * x[i];
    }
    return std::sqrt(acc / static_cast<double>(x.size() - from));
}

}  // namespace

TEST_CASE("RBJ designs hit their cookbook reference points", "[biquad]") {
    for (const double sr : {8000.0, 44100.0, 48000.0, 192000.0}) {
        const double fc = sr / 16.0;
        const auto lp = design_biquad(BiquadType::Lowpass, sr, fc);
        REQUIRE(biquad_magnitude_db(lp, sr, 0.0) == Approx(0.0).margin(1e-9));
        REQUIRE(biquad_magnitude_db(lp, sr, fc) == Approx(-3.0103).margin(1e-3));

        const auto hp = design_biquad(BiquadType::Highpass, sr, fc);
        REQUIRE(biquad_magnitude_db(hp, sr, sr / 2.0) == Approx(0.0).margin(1e-6));
        REQUIRE(biquad_magnitude_db(hp, sr, fc) == Approx(-3.0103).margin(1e-3));

        const auto bp = design_biquad(BiquadType::Bandpass, sr, fc, 2.0);
        REQUIRE(biquad_magnitude_db(bp, sr, fc) == Approx(0.0).margin(1e-6));
        REQUIRE(biquad_magnitude_db(bp, sr, fc / 8.0) < -10.0);

        const auto notch = design_biquad(BiquadType::Notch, sr, fc, 10.0);
        REQUIRE(biquad_magnitude_db(notch, sr, fc) < -100.0);
        REQUIRE(biquad_magnitude_db(notch, sr, fc * 2.0) == Approx(0.0).margin(0.1));

        const auto peak = design_biquad(BiquadType::Peaking, sr, fc, 1.0, 6.0);
        REQUIRE(biquad_magnitude_db(peak, sr, fc) == Approx(6.0).margin(1e-6));
        REQUIRE(biquad_magnitude_db(peak, sr, 0.0) == Approx(0.0).margin(1e-6));

        const auto ls = design_biquad(BiquadType::LowShelf, sr, fc, 0.7071, -9.0);
        REQUIRE(biquad_magnitude_db(ls, sr, 0.0) == Approx(-9.0).margin(1e-6));
        REQUIRE(biquad_magnitude_db(ls, sr, sr / 2.0) == Approx(0.0).margin(0.05));
        REQUIRE(biquad_magnitude_db(ls, sr, fc) == Approx(-4.5).margin(1e-6));

        const auto hs = design_biquad(BiquadType::HighShelf, sr, fc, 0.7071, 4.0);
        REQUIRE(biquad_magnitude_db(hs, sr, sr / 2.0) == Approx(4.0).margin(1e-6));
        REQUIRE(biquad_magnitude_db(hs, sr, 0.0) == Approx(0.0).margin(1e-6));
    }
}

TEST_CASE("Butterworth cascades are -3 dB at cutoff and roll off at 6 dB/oct/order", "[biquad]") {
    const double sr = 48000.0;
    for (const int order : {2, 4, 6}) {
        BiquadCascade hp(design_butterworth(BiquadType::Highpass, sr, 100.0, order));
        REQUIRE(hp.size() == static_cast<std::size_t>(order / 2));
        REQUIRE(hp.magnitude_db(sr, 100.0) == Approx(-3.0103).margin(0.01));
        REQUIRE(hp.magnitude_db(sr, 10000.0) == Approx(0.0).margin(0.01));
        // One decade below cutoff: ~ -20 dB per order.
        REQUIRE(hp.magnitude_db(sr, 10.0) == Approx(-20.0 * order).margin(0.5));

        BiquadCascade lp(design_butterworth(BiquadType::Lowpass, sr, 1000.0, order));
        REQUIRE(lp.magnitude_db(sr, 1000.0) == Approx(-3.0103).margin(0.01));
        REQUIRE(lp.magnitude_db(sr, 10.0) == Approx(0.0).margin(0.01));
    }
    // Odd orders round up.
    REQUIRE(design_butterworth(BiquadType::Lowpass, sr, 1000.0, 3).size() == 2);
    REQUIRE(design_butterworth(BiquadType::Lowpass, sr, 1000.0, 0).size() == 1);
}

TEST_CASE("Time-domain filtering matches the designed magnitude response", "[biquad]") {
    const int sr = 44100;
    BiquadCascade cascade;
    cascade.add(design_biquad(BiquadType::Peaking, sr, 2000.0, 1.0, -8.0));
    cascade.add(design_biquad(BiquadType::Lowpass, sr, 5000.0, 0.7071));
    for (const double f : {200.0, 2000.0, 6000.0}) {
        cascade.reset();
        auto x = sine(sr, f, 0.5, 1.0);
        const double in_rms = rms(x, x.size() / 2);
        cascade.process(x);
        const double out_db = 20.0 * std::log10(rms(x, x.size() / 2) / in_rms);
        REQUIRE(out_db == Approx(cascade.magnitude_db(sr, f)).margin(0.02));
    }
}

TEST_CASE("Biquad designs stay finite for out-of-range parameters", "[biquad]") {
    const double nan = std::numeric_limits<double>::quiet_NaN();
    for (const double f : {-10.0, 0.0, 1e-9, 24000.0, 1e9, nan}) {
        for (const double q : {0.0, -1.0, 1e-9, 1000.0, nan}) {
            auto c = design_biquad(BiquadType::Peaking, 48000.0, f, q, 12.0);
            audio_core::Biquad b(c);
            double y = 0.0;
            for (int i = 0; i < 1000; ++i) {
                y = b.process(i == 0 ? 1.0 : 0.0);
            }
            REQUIRE(std::isfinite(y));
        }
    }
    const auto identity = design_biquad(BiquadType::Lowpass, 0.0, 1000.0);
    REQUIRE(identity.b0 == 1.0);
    REQUIRE(identity.a1 == 0.0);
}
