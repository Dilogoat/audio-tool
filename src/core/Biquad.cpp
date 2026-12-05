#include "audio_core/Biquad.hpp"

#include <algorithm>
#include <cmath>
#include <complex>

namespace audio_core {

namespace {

constexpr double kPi = 3.14159265358979323846;

double clamp_freq(double sample_rate, double freq_hz) {
    const double nyq = 0.5 * sample_rate;
    if (!std::isfinite(freq_hz)) {
        freq_hz = 0.5 * nyq;
    }
    return std::clamp(freq_hz, nyq * 1e-6, nyq * 0.9999);
}

}  // namespace

BiquadCoeffs design_biquad(BiquadType type, double sample_rate, double freq_hz, double q,
                           double gain_db) {
    if (!(sample_rate > 0.0) || !std::isfinite(sample_rate)) {
        return {};
    }
    const double f = clamp_freq(sample_rate, freq_hz);
    q = std::isfinite(q) ? (std::max)(q, 1e-3) : 0.7071067811865476;
    gain_db = std::isfinite(gain_db) ? std::clamp(gain_db, -120.0, 120.0) : 0.0;

    const double w0 = 2.0 * kPi * f / sample_rate;
    const double cw = std::cos(w0);
    const double sw = std::sin(w0);
    const double alpha = sw / (2.0 * q);
    const double A = std::pow(10.0, gain_db / 40.0);

    double b0 = 1.0, b1 = 0.0, b2 = 0.0, a0 = 1.0, a1 = 0.0, a2 = 0.0;
    switch (type) {
        case BiquadType::Lowpass:
            b0 = (1.0 - cw) / 2.0;
            b1 = 1.0 - cw;
            b2 = (1.0 - cw) / 2.0;
            a0 = 1.0 + alpha;
            a1 = -2.0 * cw;
            a2 = 1.0 - alpha;
            break;
        case BiquadType::Highpass:
            b0 = (1.0 + cw) / 2.0;
            b1 = -(1.0 + cw);
            b2 = (1.0 + cw) / 2.0;
            a0 = 1.0 + alpha;
            a1 = -2.0 * cw;
            a2 = 1.0 - alpha;
            break;
        case BiquadType::Bandpass:
            b0 = alpha;
            b1 = 0.0;
            b2 = -alpha;
            a0 = 1.0 + alpha;
            a1 = -2.0 * cw;
            a2 = 1.0 - alpha;
            break;
        case BiquadType::Notch:
            b0 = 1.0;
            b1 = -2.0 * cw;
            b2 = 1.0;
            a0 = 1.0 + alpha;
            a1 = -2.0 * cw;
            a2 = 1.0 - alpha;
            break;
        case BiquadType::Peaking:
            b0 = 1.0 + alpha * A;
            b1 = -2.0 * cw;
            b2 = 1.0 - alpha * A;
            a0 = 1.0 + alpha / A;
            a1 = -2.0 * cw;
            a2 = 1.0 - alpha / A;
            break;
        case BiquadType::LowShelf: {
            const double s = 2.0 * std::sqrt(A) * alpha;
            b0 = A * ((A + 1.0) - (A - 1.0) * cw + s);
            b1 = 2.0 * A * ((A - 1.0) - (A + 1.0) * cw);
            b2 = A * ((A + 1.0) - (A - 1.0) * cw - s);
            a0 = (A + 1.0) + (A - 1.0) * cw + s;
            a1 = -2.0 * ((A - 1.0) + (A + 1.0) * cw);
            a2 = (A + 1.0) + (A - 1.0) * cw - s;
            break;
        }
        case BiquadType::HighShelf: {
            const double s = 2.0 * std::sqrt(A) * alpha;
            b0 = A * ((A + 1.0) + (A - 1.0) * cw + s);
            b1 = -2.0 * A * ((A - 1.0) + (A + 1.0) * cw);
            b2 = A * ((A + 1.0) + (A - 1.0) * cw - s);
            a0 = (A + 1.0) - (A - 1.0) * cw + s;
            a1 = 2.0 * ((A - 1.0) - (A + 1.0) * cw);
            a2 = (A + 1.0) - (A - 1.0) * cw - s;
            break;
        }
    }

    BiquadCoeffs c;
    c.b0 = b0 / a0;
    c.b1 = b1 / a0;
    c.b2 = b2 / a0;
    c.a1 = a1 / a0;
    c.a2 = a2 / a0;
    return c;
}

std::vector<BiquadCoeffs> design_butterworth(BiquadType type, double sample_rate, double cutoff_hz,
                                             int order) {
    const BiquadType t = type == BiquadType::Highpass ? BiquadType::Highpass : BiquadType::Lowpass;
    order = (std::max)(order, 2);
    order = std::min(order + (order % 2), 64);
    const int sections = order / 2;
    std::vector<BiquadCoeffs> out;
    out.reserve(static_cast<std::size_t>(sections));
    for (int k = 1; k <= sections; ++k) {
        // Pole pair k of an order-n Butterworth prototype: Q = 1 / (2 sin((2k-1) pi / (2n))).
        const double q = 1.0 / (2.0 * std::sin((2.0 * k - 1.0) * kPi / (2.0 * order)));
        out.push_back(design_biquad(t, sample_rate, cutoff_hz, q));
    }
    return out;
}

double biquad_magnitude_db(const BiquadCoeffs& c, double sample_rate, double freq_hz) {
    if (!(sample_rate > 0.0)) {
        return 0.0;
    }
    const double w = 2.0 * kPi * freq_hz / sample_rate;
    const std::complex<double> z1 = std::polar(1.0, -w);
    const std::complex<double> z2 = z1 * z1;
    const std::complex<double> num = c.b0 + c.b1 * z1 + c.b2 * z2;
    const std::complex<double> den = 1.0 + c.a1 * z1 + c.a2 * z2;
    const double mag = std::abs(num) / (std::max)(std::abs(den), 1e-300);
    return 20.0 * std::log10((std::max)(mag, 1e-20));
}

void Biquad::process(std::vector<float>& samples) {
    for (auto& s : samples) {
        s = static_cast<float>(process(static_cast<double>(s)));
    }
}

BiquadCascade::BiquadCascade(const std::vector<BiquadCoeffs>& stages) {
    stages_.reserve(stages.size());
    for (const auto& c : stages) {
        stages_.emplace_back(c);
    }
}

void BiquadCascade::reset() {
    for (auto& s : stages_) {
        s.reset();
    }
}

void BiquadCascade::process(std::vector<float>& samples) {
    for (auto& s : samples) {
        s = static_cast<float>(process(static_cast<double>(s)));
    }
}

double BiquadCascade::magnitude_db(double sample_rate, double freq_hz) const {
    double db = 0.0;
    for (const auto& s : stages_) {
        db += biquad_magnitude_db(s.coeffs(), sample_rate, freq_hz);
    }
    return db;
}

}  // namespace audio_core
