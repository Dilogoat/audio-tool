#pragma once

#include <cmath>
#include <cstddef>
#include <vector>

namespace audio_core {

enum class BiquadType { Lowpass, Highpass, Bandpass, Notch, Peaking, LowShelf, HighShelf };

// Normalised coefficients (a0 == 1):
//   y[n] = b0 x[n] + b1 x[n-1] + b2 x[n-2] - a1 y[n-1] - a2 y[n-2]
// The defaults are an identity (pass-through) filter.
struct BiquadCoeffs {
    double b0 = 1.0;
    double b1 = 0.0;
    double b2 = 0.0;
    double a1 = 0.0;
    double a2 = 0.0;
};

// RBJ "Audio EQ Cookbook" designs for any sample rate.
// - freq_hz is clamped into (0, Nyquist) so the design is always stable/finite.
// - q is clamped to >= 1e-3. For shelves q is the cookbook Q (0.7071 == slope S of 1).
// - Bandpass is the constant 0 dB peak-gain variant, so (1 - Bandpass) == Notch
//   at the same freq/q (useful for phase-coherent split-band processing).
// - gain_db is used by Peaking, LowShelf and HighShelf only.
BiquadCoeffs design_biquad(BiquadType type, double sample_rate, double freq_hz,
                           double q = 0.7071067811865476, double gain_db = 0.0);

// Butterworth lowpass/highpass of the given order as cascaded biquad sections.
// Odd orders are rounded up to the next even order; order < 2 is treated as 2.
// `type` must be Lowpass or Highpass (anything else is treated as Lowpass).
std::vector<BiquadCoeffs> design_butterworth(BiquadType type, double sample_rate, double cutoff_hz,
                                             int order);

// Magnitude response |H(e^jw)| in dB at freq_hz (floored at -400 dB, never inf).
double biquad_magnitude_db(const BiquadCoeffs& c, double sample_rate, double freq_hz);

// Single section, transposed direct form II with double-precision state.
class Biquad {
public:
    Biquad() = default;
    explicit Biquad(const BiquadCoeffs& c) : c_(c) {}

    void set_coeffs(const BiquadCoeffs& c) { c_ = c; }
    const BiquadCoeffs& coeffs() const { return c_; }
    void reset() { z1_ = z2_ = 0.0; }

    double process(double x) {
        const double y = c_.b0 * x + z1_;
        z1_ = c_.b1 * x - c_.a1 * y + z2_;
        z2_ = c_.b2 * x - c_.a2 * y;
        // Flush decaying state long before it can turn denormal (slow) during silence.
        if (std::fabs(z1_) < 1e-150) z1_ = 0.0;
        if (std::fabs(z2_) < 1e-150) z2_ = 0.0;
        return y;
    }

    // In-place, continuing from the current state.
    void process(std::vector<float>& samples);

private:
    BiquadCoeffs c_{};
    double z1_ = 0.0;
    double z2_ = 0.0;
};

// Serial chain of biquad sections. An empty cascade is a pass-through.
class BiquadCascade {
public:
    BiquadCascade() = default;
    explicit BiquadCascade(const std::vector<BiquadCoeffs>& stages);

    void add(const BiquadCoeffs& c) { stages_.emplace_back(c); }
    void reset();
    std::size_t size() const { return stages_.size(); }
    bool empty() const { return stages_.empty(); }

    double process(double x) {
        for (auto& s : stages_) {
            x = s.process(x);
        }
        return x;
    }

    // In-place, continuing from the current state.
    void process(std::vector<float>& samples);

    double magnitude_db(double sample_rate, double freq_hz) const;

private:
    std::vector<Biquad> stages_;
};

}  // namespace audio_core
