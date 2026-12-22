#include "audio_core/NoiseReducer.hpp"

#include <fftw3.h>

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <utility>
#include <vector>

namespace audio_core {

namespace {

constexpr double kFloorDbfs = -120.0;
// Frames with a mean square below this (-120 dBFS) are digital silence and
// never used for the noise profile.
constexpr double kSilenceMeanSquare = 1e-12;
constexpr double kMinRegionSec = 0.5;

using Index = std::int64_t;

inline double finite_or_zero(float v) {
    return std::isfinite(v) ? static_cast<double>(v) : 0.0;
}

double mean_square_to_dbfs(double ms) {
    if (!(ms > 0.0) || !std::isfinite(ms)) {
        return kFloorDbfs;
    }
    return std::max(kFloorDbfs, 10.0 * std::log10(ms));
}

double mean_square(const std::vector<float>& x, std::size_t start, std::size_t count) {
    if (count == 0) {
        return 0.0;
    }
    double sum = 0.0;
    for (std::size_t i = 0; i < count; ++i) {
        const double v = finite_or_zero(x[start + i]);
        sum += v * v;
    }
    return sum / static_cast<double>(count);
}

// Owns an r2c / c2r FFTW plan pair working in place on `time` / `freq`.
// Kept local (rather than reusing Stft) because the reducer needs padded
// frames that start before sample 0 and a streaming overlap-add synthesis.
class FftPair {
public:
    explicit FftPair(int n)
        : time(static_cast<std::size_t>(n)), freq(static_cast<std::size_t>(n / 2 + 1)) {
        forward_ = fftw_plan_dft_r2c_1d(n, time.data(), reinterpret_cast<fftw_complex*>(freq.data()),
                                        FFTW_ESTIMATE);
        inverse_ = fftw_plan_dft_c2r_1d(n, reinterpret_cast<fftw_complex*>(freq.data()), time.data(),
                                        FFTW_ESTIMATE);
        if (!forward_ || !inverse_) {
            destroy();
            throw std::runtime_error("NoiseReducer: failed to create FFT plans");
        }
    }
    ~FftPair() { destroy(); }
    FftPair(const FftPair&) = delete;
    FftPair& operator=(const FftPair&) = delete;

    void forward() { fftw_execute(forward_); }
    void inverse() { fftw_execute(inverse_); }  // overwrites `freq`

    std::vector<double> time;
    std::vector<std::complex<double>> freq;

private:
    void destroy() {
        if (forward_) {
            fftw_destroy_plan(forward_);
            forward_ = nullptr;
        }
        if (inverse_) {
            fftw_destroy_plan(inverse_);
            inverse_ = nullptr;
        }
    }
    fftw_plan forward_ = nullptr;
    fftw_plan inverse_ = nullptr;
};

// Copies the windowed frame [start, start + n) into `dst`, zero padding outside the signal.
void load_frame(const std::vector<float>& x, Index start, const std::vector<double>& window,
                std::vector<double>& dst) {
    const Index len = static_cast<Index>(x.size());
    const Index n = static_cast<Index>(window.size());
    for (Index i = 0; i < n; ++i) {
        const Index idx = start + i;
        dst[static_cast<std::size_t>(i)] =
            (idx >= 0 && idx < len) ? finite_or_zero(x[static_cast<std::size_t>(idx)]) * window[static_cast<std::size_t>(i)]
                                    : 0.0;
    }
}

// Box average over [b - half, b + half] (clipped at the edges), O(bins).
void box_smooth(const std::vector<double>& in, int half, std::vector<double>& prefix, std::vector<double>& out) {
    const std::size_t count = in.size();
    out.resize(count);
    if (half <= 0) {
        out = in;
        return;
    }
    prefix.assign(count + 1, 0.0);
    for (std::size_t i = 0; i < count; ++i) {
        prefix[i + 1] = prefix[i] + in[i];
    }
    for (std::size_t i = 0; i < count; ++i) {
        const std::size_t lo = i >= static_cast<std::size_t>(half) ? i - static_cast<std::size_t>(half) : 0;
        const std::size_t hi = std::min(count, i + static_cast<std::size_t>(half) + 1);
        out[i] = std::max(0.0, (prefix[hi] - prefix[lo]) / static_cast<double>(hi - lo));
    }
}

// Full frames (entirely inside the signal) lying inside the quiet regions.
std::vector<std::size_t> frames_in_regions(const std::vector<float>& x, int sample_rate,
                                           const std::vector<Marker>& regions, std::size_t n,
                                           std::size_t hop) {
    const std::size_t len = x.size();
    std::vector<std::pair<std::size_t, std::size_t>> spans;
    for (const auto& m : regions) {
        if (!std::isfinite(m.start_sec) || !std::isfinite(m.end_sec)) {
            continue;
        }
        const double a = std::clamp(m.start_sec * sample_rate, 0.0, static_cast<double>(len));
        const double b = std::clamp(m.end_sec * sample_rate, 0.0, static_cast<double>(len));
        const auto sa = static_cast<std::size_t>(std::ceil(a));
        const auto sb = static_cast<std::size_t>(std::floor(b));
        if (sb > sa) {
            spans.emplace_back(sa, sb);
        }
    }
    std::sort(spans.begin(), spans.end());
    std::vector<std::pair<std::size_t, std::size_t>> merged;
    for (const auto& s : spans) {
        if (!merged.empty() && s.first <= merged.back().second) {
            merged.back().second = std::max(merged.back().second, s.second);
        } else {
            merged.push_back(s);
        }
    }
    std::size_t total = 0;
    for (const auto& s : merged) {
        total += s.second - s.first;
    }
    std::vector<std::size_t> starts;
    if (static_cast<double>(total) < kMinRegionSec * sample_rate) {
        return starts;
    }
    for (const auto& s : merged) {
        // Frame grid shared with the auto path: multiples of hop.
        for (std::size_t t = (s.first + hop - 1) / hop * hop; t + n <= s.second; t += hop) {
            if (mean_square(x, t, n) > kSilenceMeanSquare) {
                starts.push_back(t);
            }
        }
    }
    return starts;
}

// The quietest `percent` of non-silent full frames (hop grid starting at 0).
std::vector<std::size_t> quietest_frames(const std::vector<float>& x, std::size_t n, std::size_t hop,
                                         double percent) {
    std::vector<std::size_t> starts;
    if (x.size() < n) {
        return starts;
    }
    const std::size_t frame_count = (x.size() - n) / hop + 1;
    std::vector<float> energy(frame_count);
    std::vector<float> candidates;
    for (std::size_t f = 0; f < frame_count; ++f) {
        energy[f] = static_cast<float>(mean_square(x, f * hop, n));
        if (energy[f] > kSilenceMeanSquare) {
            candidates.push_back(energy[f]);
        }
    }
    if (candidates.empty()) {
        return starts;
    }
    const double pct = std::isfinite(percent) ? std::clamp(percent, 0.0, 100.0) : 10.0;
    auto keep = static_cast<std::size_t>(std::ceil(pct / 100.0 * static_cast<double>(candidates.size())));
    keep = std::clamp<std::size_t>(keep, 1, candidates.size());
    std::nth_element(candidates.begin(), candidates.begin() + static_cast<std::ptrdiff_t>(keep - 1),
                     candidates.end());
    const float threshold = candidates[keep - 1];
    for (std::size_t f = 0; f < frame_count && starts.size() < keep; ++f) {
        if (energy[f] > kSilenceMeanSquare && energy[f] <= threshold) {
            starts.push_back(f * hop);
        }
    }
    return starts;
}

double union_length(const std::vector<std::size_t>& sorted_starts, std::size_t n) {
    std::size_t covered = 0;
    std::size_t end = 0;
    for (const std::size_t t : sorted_starts) {
        const std::size_t from = std::max(t, end);
        if (t + n > from) {
            covered += t + n - from;
        }
        end = std::max(end, t + n);
    }
    return static_cast<double>(covered);
}

double mean_frame_level(const std::vector<float>& x, const std::vector<std::size_t>& starts, std::size_t n) {
    if (starts.empty()) {
        return 0.0;
    }
    double sum = 0.0;
    for (const std::size_t t : starts) {
        sum += mean_square(x, t, n);
    }
    return sum / static_cast<double>(starts.size());
}

}  // namespace

NoiseReduceResult reduce_noise(const std::vector<float>& samples, int sample_rate,
                               const std::vector<Marker>& quiet_regions, const NoiseReduceConfig& config) {
    NoiseReduceResult result;
    result.samples.resize(samples.size());
    for (std::size_t i = 0; i < samples.size(); ++i) {
        result.samples[i] = static_cast<float>(finite_or_zero(samples[i]));
    }
    if (samples.empty() || sample_rate <= 0) {
        return result;
    }

    int n_int = std::clamp(config.fft_size, 16, 1 << 20);
    n_int += n_int % 2;
    const int hop_int = std::clamp(config.hop_size, 1, n_int / 2);
    const auto n = static_cast<std::size_t>(n_int);
    const auto hop = static_cast<std::size_t>(hop_int);
    const std::size_t len = samples.size();

    const double whole_level = mean_square_to_dbfs(mean_square(samples, 0, len));
    result.noise_floor_before_dbfs = whole_level;
    result.noise_floor_after_dbfs = whole_level;
    if (len < n) {
        return result;  // shorter than one frame: nothing reliable to learn from
    }

    // ---- Noise profile -------------------------------------------------------
    std::vector<std::size_t> profile = frames_in_regions(samples, sample_rate, quiet_regions, n, hop);
    if (profile.empty()) {
        profile = quietest_frames(samples, n, hop, config.profile_quietest_percent);
    }
    if (profile.empty()) {
        return result;  // all digital silence
    }
    std::sort(profile.begin(), profile.end());
    profile.erase(std::unique(profile.begin(), profile.end()), profile.end());

    std::vector<double> window(n);
    const double pi = std::acos(-1.0);
    for (std::size_t i = 0; i < n; ++i) {
        // Periodic sqrt-Hann for both analysis and synthesis.
        window[i] = std::sqrt(0.5 - 0.5 * std::cos(2.0 * pi * static_cast<double>(i) / static_cast<double>(n)));
    }

    FftPair fft(n_int);
    const std::size_t bins = n / 2 + 1;
    std::vector<double> noise(bins, 0.0);
    for (const std::size_t t : profile) {
        load_frame(samples, static_cast<Index>(t), window, fft.time);
        fft.forward();
        for (std::size_t b = 0; b < bins; ++b) {
            noise[b] += std::norm(fft.freq[b]);
        }
    }
    for (double& v : noise) {
        v /= static_cast<double>(profile.size());
    }

    result.noise_floor_before_dbfs = mean_square_to_dbfs(mean_frame_level(samples, profile, n));
    result.profile_seconds = union_length(profile, n) / sample_rate;

    // ---- Gain parameters -----------------------------------------------------
    const double reduction_db = std::isfinite(config.reduction_db) ? std::max(0.0, config.reduction_db) : 0.0;
    const bool apply_gain = reduction_db > 0.0;
    const double floor_gain = std::pow(10.0, -reduction_db / 20.0);
    const double sens_db = std::isfinite(config.sensitivity_db) ? std::max(0.0, config.sensitivity_db) : 6.0;
    const double sens_ratio = std::pow(10.0, sens_db / 10.0);
    const double bin_hz = static_cast<double>(sample_rate) / static_cast<double>(n);
    const double smooth_hz = std::isfinite(config.freq_smoothing_hz) ? std::max(0.0, config.freq_smoothing_hz) : 0.0;
    const int half_bins = static_cast<int>(std::min(static_cast<double>(bins), std::floor(smooth_hz / bin_hz / 2.0)));
    const double hop_sec = static_cast<double>(hop) / sample_rate;
    const double release_sec =
        std::isfinite(config.time_smoothing_ms) ? std::max(0.0, config.time_smoothing_ms) / 1000.0 : 0.0;
    const double attack_sec = std::min(release_sec, 0.005);
    const double release_coef = release_sec > 0.0 ? std::exp(-hop_sec / release_sec) : 0.0;
    const double attack_coef = attack_sec > 0.0 ? std::exp(-hop_sec / attack_sec) : 0.0;

    std::vector<double> prefix;
    std::vector<double> noise_smoothed;
    box_smooth(noise, half_bins, prefix, noise_smoothed);
    for (double& v : noise_smoothed) {
        v = std::max(v, 1e-30);
    }

    // Overlap-add normalisation: sum of w^2 over all frames covering a sample
    // depends only on its phase within the hop grid.
    std::vector<double> norm(hop, 0.0);
    for (std::size_t m = 0; m < n; ++m) {
        norm[m % hop] += window[m] * window[m];
    }

    // ---- Streaming analysis / modification / synthesis -----------------------
    std::vector<double> power(bins);
    std::vector<double> power_smoothed;
    std::vector<double> gain_state(bins, 1.0);
    bool first_frame = true;
    std::vector<double> acc(n, 0.0);
    const double inv_n = 1.0 / static_cast<double>(n);
    const Index len_i = static_cast<Index>(len);
    const Index first_start = -static_cast<Index>(n - hop);

    for (Index t = first_start; t < len_i; t += static_cast<Index>(hop)) {
        load_frame(samples, t, window, fft.time);
        fft.forward();

        if (apply_gain) {
            for (std::size_t b = 0; b < bins; ++b) {
                power[b] = std::norm(fft.freq[b]);
            }
            box_smooth(power, half_bins, prefix, power_smoothed);
            for (std::size_t b = 0; b < bins; ++b) {
                const double ratio = power_smoothed[b] / noise_smoothed[b];
                double g;
                if (!(ratio > 1.0)) {
                    g = floor_gain;
                } else if (ratio >= sens_ratio) {
                    g = 1.0;
                } else {
                    const double x = std::clamp(10.0 * std::log10(ratio) / sens_db, 0.0, 1.0);
                    const double s = x * x * (3.0 - 2.0 * x);
                    g = std::pow(10.0, -reduction_db * (1.0 - s) / 20.0);
                }
                double& state = gain_state[b];
                if (first_frame) {
                    state = g;
                } else {
                    const double c = g > state ? attack_coef : release_coef;
                    state = c * state + (1.0 - c) * g;
                }
                fft.freq[b] *= state;
            }
            first_frame = false;
        }

        fft.inverse();
        for (std::size_t i = 0; i < n; ++i) {
            acc[i] += fft.time[i] * window[i] * inv_n;
        }
        // Samples [t, t + hop) receive no further frames: emit them.
        for (std::size_t i = 0; i < hop; ++i) {
            const Index idx = t + static_cast<Index>(i);
            if (idx >= 0 && idx < len_i) {
                const auto phase = static_cast<std::size_t>((idx - first_start) % static_cast<Index>(hop));
                const double v = acc[i] / norm[phase];
                result.samples[static_cast<std::size_t>(idx)] = std::isfinite(v) ? static_cast<float>(v) : 0.0f;
            }
        }
        std::move(acc.begin() + static_cast<std::ptrdiff_t>(hop), acc.end(), acc.begin());
        std::fill(acc.end() - static_cast<std::ptrdiff_t>(hop), acc.end(), 0.0);
    }

    result.noise_floor_after_dbfs = mean_square_to_dbfs(mean_frame_level(result.samples, profile, n));
    return result;
}

}  // namespace audio_core
