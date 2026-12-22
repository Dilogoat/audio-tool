#include "audio_core/Resampler.hpp"

#include <algorithm>
#include <cmath>
#include <numeric>
#include <stdexcept>

namespace audio_core {

namespace {

constexpr double kPi = 3.14159265358979323846;

// Zeroth-order modified Bessel function of the first kind (series expansion).
double bessel_i0(double x) {
    double sum = 1.0;
    double term = 1.0;
    const double half = x * 0.5;
    for (int k = 1; k < 64; ++k) {
        term *= (half / k) * (half / k);
        sum += term;
        if (term < sum * 1e-17) {
            break;
        }
    }
    return sum;
}

}  // namespace

std::vector<float> resample(const std::vector<float>& input, int in_rate, int out_rate,
                            const ResamplerConfig& config) {
    if (in_rate <= 0 || out_rate <= 0) {
        throw std::invalid_argument("resample: sample rates must be positive");
    }
    if (in_rate == out_rate || input.empty()) {
        return input;
    }

    // Output sample n sits at input position n * in_rate / out_rate = n * M / L.
    const long long g = std::gcd(static_cast<long long>(in_rate), static_cast<long long>(out_rate));
    const long long L = out_rate / g;
    const long long M = in_rate / g;

    const long long n_in = static_cast<long long>(input.size());
    const long long n_out = static_cast<long long>(
        std::llround(static_cast<double>(n_in) * out_rate / static_cast<double>(in_rate)));
    std::vector<float> out(static_cast<std::size_t>((std::max)(0LL, n_out)));
    if (out.empty()) {
        return out;
    }

    // Anti-aliasing cutoff in cycles per *input* sample.
    const double ratio = (std::min)(1.0, static_cast<double>(out_rate) / in_rate);
    const double fc = 0.5 * ratio * config.rolloff;
    const int zc = (std::max)(4, config.zero_crossings);
    // Kernel half-width in input samples.
    const int half = static_cast<int>(std::ceil(zc / (2.0 * fc)));
    const int taps = 2 * half;
    const double i0_beta = bessel_i0(config.kaiser_beta);

    // h(x): windowed sinc evaluated x input samples from the output instant.
    auto kernel = [&](double x) {
        const double r = x / (half + 1e-9);
        if (std::fabs(r) >= 1.0) {
            return 0.0;
        }
        const double w = bessel_i0(config.kaiser_beta * std::sqrt(1.0 - r * r)) / i0_beta;
        const double a = 2.0 * kPi * fc * x;
        const double sinc = std::fabs(a) < 1e-12 ? 1.0 : std::sin(a) / a;
        return 2.0 * fc * sinc * w;
    };

    // One coefficient row per fractional phase. Exact for L <= max_phases;
    // otherwise the fraction is quantized to the nearest of max_phases phases.
    const bool exact = L <= config.max_phases;
    const long long phases = exact ? L : (std::max)(2, config.max_phases);
    std::vector<float> table(static_cast<std::size_t>(phases * taps));
    for (long long p = 0; p < phases; ++p) {
        const double frac = static_cast<double>(p) / static_cast<double>(phases);
        double sum = 0.0;
        float* row = table.data() + p * taps;
        for (int k = 0; k < taps; ++k) {
            // Tap k reads input index base + k - half + 1, which lies
            // (frac + half - 1 - k) samples before the output instant.
            const double v = kernel(frac + half - 1 - k);
            row[k] = static_cast<float>(v);
            sum += v;
        }
        // Normalize each phase to unity DC gain so there is no phase-dependent
        // amplitude ripple.
        if (sum != 0.0) {
            for (int k = 0; k < taps; ++k) {
                row[k] = static_cast<float>(row[k] / sum);
            }
        }
    }

    const float* x = input.data();
    for (long long n = 0; n < n_out; ++n) {
        const long long num = n * M;  // input position * L
        const long long base = num / L;
        long long phase;
        if (exact) {
            phase = num % L;
        } else {
            phase = static_cast<long long>(std::llround(static_cast<double>(num % L) / L * phases));
        }
        long long b = base;
        if (phase >= phases) {
            phase -= phases;
            ++b;
        }
        const float* row = table.data() + phase * taps;
        const long long first = b - half + 1;
        double acc = 0.0;
        if (first >= 0 && first + taps <= n_in) {
            const float* src = x + first;
            for (int k = 0; k < taps; ++k) {
                acc += static_cast<double>(row[k]) * src[k];
            }
        } else {
            for (int k = 0; k < taps; ++k) {
                const long long idx = first + k;
                if (idx >= 0 && idx < n_in) {
                    acc += static_cast<double>(row[k]) * x[idx];
                }
            }
        }
        out[static_cast<std::size_t>(n)] = static_cast<float>(acc);
    }
    return out;
}

}  // namespace audio_core
