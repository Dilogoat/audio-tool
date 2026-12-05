#include "audio_core/Sync.hpp"

#include <fftw3.h>

#include <algorithm>
#include <cmath>
#include <complex>
#include <memory>
#include <numeric>
#include <stdexcept>

namespace audio_core {

namespace {

constexpr double kPi = 3.14159265358979323846;

std::size_t next_pow2(std::size_t n) {
    std::size_t p = 1;
    while (p < n) {
        p <<= 1;
    }
    return p;
}

// Owns an FFTW real<->complex plan pair for one transform size.
class RealFft {
public:
    explicit RealFft(std::size_t n)
        : n_(n),
          time_(static_cast<double*>(fftw_malloc(sizeof(double) * n))),
          freq_(static_cast<fftw_complex*>(fftw_malloc(sizeof(fftw_complex) * (n / 2 + 1)))) {
        if (time_ == nullptr || freq_ == nullptr) {
            throw std::bad_alloc();
        }
        fwd_ = fftw_plan_dft_r2c_1d(static_cast<int>(n), time_, freq_, FFTW_ESTIMATE);
        inv_ = fftw_plan_dft_c2r_1d(static_cast<int>(n), freq_, time_, FFTW_ESTIMATE);
    }
    ~RealFft() {
        fftw_destroy_plan(fwd_);
        fftw_destroy_plan(inv_);
        fftw_free(time_);
        fftw_free(freq_);
    }
    RealFft(const RealFft&) = delete;
    RealFft& operator=(const RealFft&) = delete;

    std::size_t size() const { return n_; }
    std::size_t bins() const { return n_ / 2 + 1; }

    // Zero-padded forward transform of `x`.
    std::vector<std::complex<double>> forward(const float* x, std::size_t len) {
        std::fill(time_, time_ + n_, 0.0);
        for (std::size_t i = 0; i < (std::min)(len, n_); ++i) {
            time_[i] = std::isfinite(x[i]) ? x[i] : 0.0;
        }
        fftw_execute(fwd_);
        std::vector<std::complex<double>> out(bins());
        for (std::size_t k = 0; k < bins(); ++k) {
            out[k] = {freq_[k][0], freq_[k][1]};
        }
        return out;
    }

    std::vector<std::complex<double>> forward(const std::vector<double>& x) {
        std::fill(time_, time_ + n_, 0.0);
        std::copy(x.begin(), x.begin() + static_cast<std::ptrdiff_t>((std::min)(x.size(), n_)), time_);
        fftw_execute(fwd_);
        std::vector<std::complex<double>> out(bins());
        for (std::size_t k = 0; k < bins(); ++k) {
            out[k] = {freq_[k][0], freq_[k][1]};
        }
        return out;
    }

    // Inverse transform (unnormalized, as FFTW).
    std::vector<double> inverse(const std::vector<std::complex<double>>& spec) {
        for (std::size_t k = 0; k < bins(); ++k) {
            freq_[k][0] = spec[k].real();
            freq_[k][1] = spec[k].imag();
        }
        fftw_execute(inv_);
        return std::vector<double>(time_, time_ + n_);
    }

private:
    std::size_t n_;
    double* time_;
    fftw_complex* freq_;
    fftw_plan fwd_{};
    fftw_plan inv_{};
};

// 10 ms RMS envelope with the mean removed: the coarse pass correlates these,
// which works between a mixture and one of its components and is cheap even
// for multi-hour files.
std::vector<double> envelope(const std::vector<float>& x, std::size_t frame) {
    const std::size_t frames = x.size() / frame;
    std::vector<double> env(frames);
    for (std::size_t f = 0; f < frames; ++f) {
        double acc = 0.0;
        for (std::size_t i = f * frame; i < (f + 1) * frame; ++i) {
            const double v = std::isfinite(x[i]) ? x[i] : 0.0;
            acc += v * v;
        }
        env[f] = std::sqrt(acc / static_cast<double>(frame));
    }
    if (!env.empty()) {
        const double mean = std::accumulate(env.begin(), env.end(), 0.0) / static_cast<double>(env.size());
        for (auto& e : env) {
            e -= mean;
        }
    }
    return env;
}

// Coarse candidates: the strongest envelope cross-correlation peaks (at least
// 0.5 s apart), best first. Several are kept because speech with repeated
// phrases or regular turn-taking produces strong false peaks; the fine pass
// decides between them.
std::vector<double> coarse_offsets(const std::vector<float>& ref, const std::vector<float>& other, int sr,
                                   double max_offset_sec, std::size_t max_candidates) {
    const std::size_t frame = static_cast<std::size_t>((std::max)(1, sr / 100));
    const auto er = envelope(ref, frame);
    const auto eo = envelope(other, frame);
    if (er.empty() || eo.empty()) {
        return {0.0};
    }
    RealFft fft(next_pow2(er.size() + eo.size()));
    const auto R = fft.forward(er);
    const auto O = fft.forward(eo);
    std::vector<std::complex<double>> X(R.size());
    for (std::size_t k = 0; k < R.size(); ++k) {
        X[k] = std::conj(R[k]) * O[k];
    }
    const auto c = fft.inverse(X);  // c[k] = sum_i er[i] * eo[i + k] (circular)

    const long long n = static_cast<long long>(fft.size());
    const long long max_lag = static_cast<long long>(std::llround(max_offset_sec * 100.0));
    const long long hi = (std::min)(max_lag, static_cast<long long>(eo.size()) - 1);
    const long long lo = -(std::min)(max_lag, static_cast<long long>(er.size()) - 1);
    auto value = [&](long long lag) { return c[static_cast<std::size_t>(lag >= 0 ? lag : n + lag)]; };

    std::vector<std::pair<double, long long>> peaks;  // (value, lag) of local maxima
    for (long long lag = lo; lag <= hi; ++lag) {
        const double v = value(lag);
        if ((lag == lo || v >= value(lag - 1)) && (lag == hi || v > value(lag + 1))) {
            peaks.emplace_back(v, lag);
        }
    }
    std::sort(peaks.begin(), peaks.end(), [](const auto& x, const auto& y) { return x.first > y.first; });
    std::vector<double> out;
    std::vector<long long> taken;
    for (const auto& [v, lag] : peaks) {
        const bool near = std::any_of(taken.begin(), taken.end(), [&](long long t) { return std::llabs(t - lag) < 50; });
        if (near) {
            continue;
        }
        taken.push_back(lag);
        out.push_back(static_cast<double>(lag) * static_cast<double>(frame) / sr);
        if (out.size() >= max_candidates) {
            break;
        }
    }
    if (out.empty()) {
        out.push_back(0.0);
    }
    return out;
}

struct PhatPeak {
    double lag = 0.0;  // samples, sub-sample precision
    double confidence = 0.0;
};

// GCC-PHAT between ref_seg (length w) and oth_seg (length w + max_lag). Returns
// the lag l in [0, max_lag] where oth_seg[j + l] best matches ref_seg[j].
PhatPeak gcc_phat(RealFft& fft, const float* ref_seg, std::size_t w, const float* oth_seg,
                  std::size_t oth_len, std::size_t max_lag, int sr) {
    const auto R = fft.forward(ref_seg, w);
    const auto O = fft.forward(oth_seg, oth_len);
    const double bin_hz = static_cast<double>(sr) / static_cast<double>(fft.size());
    const double lo_hz = 80.0;
    const double hi_hz = (std::min)(5000.0, 0.45 * sr);
    std::vector<std::complex<double>> X(R.size());
    for (std::size_t k = 0; k < R.size(); ++k) {
        const double f = static_cast<double>(k) * bin_hz;
        if (f < lo_hz || f > hi_hz) {
            continue;
        }
        const auto v = std::conj(R[k]) * O[k];
        const double mag = std::abs(v);
        if (mag > 1e-20) {
            X[k] = v / mag;  // phase transform: keep timing, drop spectral colour
        }
    }
    const auto c = fft.inverse(X);

    std::size_t p = 0;
    double best = -1e300;
    double abs_sum = 0.0;
    for (std::size_t l = 0; l <= max_lag; ++l) {
        abs_sum += std::abs(c[l]);
        if (c[l] > best) {
            best = c[l];
            p = l;
        }
    }
    PhatPeak out;
    const double mean_abs = abs_sum / static_cast<double>(max_lag + 1);
    out.confidence = mean_abs > 0.0 ? best / mean_abs : 0.0;
    double delta = 0.0;
    if (p > 0 && p < max_lag) {
        const double y0 = c[p - 1];
        const double y1 = c[p];
        const double y2 = c[p + 1];
        const double denom = y0 - 2.0 * y1 + y2;
        if (std::abs(denom) > 1e-20) {
            delta = std::clamp(0.5 * (y0 - y2) / denom, -0.5, 0.5);
        }
    }
    out.lag = static_cast<double>(p) + delta;
    return out;
}

double rms(const float* x, std::size_t n) {
    double acc = 0.0;
    for (std::size_t i = 0; i < n; ++i) {
        acc += static_cast<double>(x[i]) * x[i];
    }
    return n > 0 ? std::sqrt(acc / static_cast<double>(n)) : 0.0;
}

// Weighted least squares fit of lag = a + d * t over the used anchors.
void fit_line(const std::vector<SyncAnchor>& anchors, bool with_slope, double& a, double& d) {
    double sw = 0, st = 0, sl = 0, stt = 0, stl = 0;
    for (const auto& an : anchors) {
        if (!an.used) {
            continue;
        }
        const double w = an.confidence;
        sw += w;
        st += w * an.ref_sec;
        sl += w * an.offset_sec;
        stt += w * an.ref_sec * an.ref_sec;
        stl += w * an.ref_sec * an.offset_sec;
    }
    if (sw <= 0.0) {
        return;
    }
    const double det = sw * stt - st * st;
    if (with_slope && det > 1e-9 * sw * sw) {
        d = (sw * stl - st * sl) / det;
        a = (sl - d * st) / sw;
    } else {
        d = 0.0;
        a = sl / sw;
    }
}

double median(std::vector<double> v) {
    if (v.empty()) {
        return 0.0;
    }
    const auto mid = v.begin() + static_cast<std::ptrdiff_t>(v.size() / 2);
    std::nth_element(v.begin(), mid, v.end());
    return *mid;
}

double bessel_i0(double x) {
    double sum = 1.0;
    double term = 1.0;
    const double q = x * x / 4.0;
    for (int k = 1; k < 50; ++k) {
        term *= q / (static_cast<double>(k) * k);
        sum += term;
        if (term < sum * 1e-16) {
            break;
        }
    }
    return sum;
}

// Kaiser-windowed sinc interpolator, `kPhases` fractional positions x 2*kHalf taps.
class Interpolator {
public:
    static constexpr int kHalf = 16;
    static constexpr int kPhases = 1024;

    explicit Interpolator(double cutoff) : table_(static_cast<std::size_t>(kPhases + 1) * 2 * kHalf) {
        const double beta = 8.0;
        const double i0b = bessel_i0(beta);
        for (int p = 0; p <= kPhases; ++p) {
            const double frac = static_cast<double>(p) / kPhases;
            double sum = 0.0;
            float* row = &table_[static_cast<std::size_t>(p) * 2 * kHalf];
            for (int k = -kHalf + 1; k <= kHalf; ++k) {
                const double x = static_cast<double>(k) - frac;
                const double arg = cutoff * x;
                const double s = std::abs(arg) < 1e-12 ? 1.0 : std::sin(kPi * arg) / (kPi * arg);
                const double r = x / kHalf;
                const double win = std::abs(r) >= 1.0 ? 0.0 : bessel_i0(beta * std::sqrt(1.0 - r * r)) / i0b;
                const double h = cutoff * s * win;
                row[k + kHalf - 1] = static_cast<float>(h);
                sum += h;
            }
            if (sum > 1e-12) {
                for (int k = 0; k < 2 * kHalf; ++k) {
                    row[k] = static_cast<float>(row[k] / sum);
                }
            }
        }
    }

    // Value of x at fractional sample position `pos`; outside the signal is 0.
    float at(const std::vector<float>& x, double pos) const {
        const double fl = std::floor(pos);
        long long i0 = static_cast<long long>(fl);
        int phase = static_cast<int>(std::lround((pos - fl) * kPhases));
        if (phase == kPhases) {
            phase = 0;
            ++i0;
        }
        const float* row = &table_[static_cast<std::size_t>(phase) * 2 * kHalf];
        const long long n = static_cast<long long>(x.size());
        const long long first = i0 - kHalf + 1;
        const long long last = i0 + kHalf;
        if (last < 0 || first >= n) {
            return 0.0f;
        }
        double acc = 0.0;
        if (first >= 0 && last < n) {
            const float* src = x.data() + first;
            for (int k = 0; k < 2 * kHalf; ++k) {
                acc += static_cast<double>(src[k]) * row[k];
            }
        } else {
            for (int k = 0; k < 2 * kHalf; ++k) {
                const long long idx = first + k;
                if (idx >= 0 && idx < n) {
                    acc += static_cast<double>(x[static_cast<std::size_t>(idx)]) * row[k];
                }
            }
        }
        return static_cast<float>(acc);
    }

private:
    std::vector<float> table_;
};

}  // namespace

namespace {

// Physically plausible recorder clock mismatch; consumer devices sit well
// inside +/-200 ppm. Anything beyond this is a wrong alignment, not drift.
constexpr double kMaxDrift = 1000e-6;

struct Pass {
    std::vector<SyncAnchor> anchors;
    double a = 0.0;
    double d = 0.0;
    double score = 0.0;  // total confidence of anchors kept by the robust fit
};

// One full fine pass starting from a coarse offset: GCC-PHAT anchors measured
// in time order while the offset/drift line is tracked, then a robust refit.
Pass fine_pass(const std::vector<float>& reference, const std::vector<float>& other, int sr,
               const SyncConfig& cfg, RealFft& fft, double start_offset, int max_windows) {
    Pass pass;
    pass.a = start_offset;
    const std::size_t w = static_cast<std::size_t>((std::max)(0.5, cfg.window_sec) * sr);
    const std::size_t search = static_cast<std::size_t>((std::max)(0.01, cfg.search_sec) * sr);
    const std::size_t max_lag = 2 * search;
    const double ref_dur = static_cast<double>(reference.size()) / sr;
    const double hop = (std::max)(cfg.window_sec * 0.5, cfg.hop_sec);
    const double half_w = 0.5 * static_cast<double>(w) / sr;
    if (reference.size() < w) {
        return pass;
    }

    double& a = pass.a;
    double& d = pass.d;
    int accepted = 0;
    double first_t = 0.0;
    for (double t = half_w; t + half_w <= ref_dur + 1e-9; t += hop) {
        const long long rs = static_cast<long long>(std::llround((t - half_w) * sr));
        const double pred = a + d * t;
        const long long os =
            rs + static_cast<long long>(std::llround(pred * sr)) - static_cast<long long>(search);
        const std::size_t oth_len = w + max_lag;
        if (os < 0 || os + static_cast<long long>(oth_len) > static_cast<long long>(other.size())) {
            continue;
        }
        const float* rseg = reference.data() + rs;
        const float* oseg = other.data() + os;
        if (rms(rseg, w) < 1e-4 || rms(oseg, oth_len) < 1e-4) {
            continue;
        }
        const auto peak = gcc_phat(fft, rseg, w, oseg, oth_len, max_lag, sr);
        SyncAnchor an;
        an.ref_sec = t;
        an.offset_sec = static_cast<double>(os - rs) / sr + peak.lag / sr;
        an.confidence = peak.confidence;
        an.used = peak.confidence >= cfg.min_confidence;
        pass.anchors.push_back(an);
        if (max_windows > 0 && static_cast<int>(pass.anchors.size()) >= max_windows) {
            break;
        }
        if (!an.used) {
            continue;
        }
        if (accepted == 0) {
            first_t = t;
        }
        ++accepted;
        // Track as we go so the search window follows the drift.
        const bool slope = cfg.estimate_drift && (t - first_t) >= 4.0 * cfg.window_sec;
        fit_line(pass.anchors, slope, a, d);
        d = std::clamp(d, -kMaxDrift, kMaxDrift);
    }

    // Robust refit: drop anchors far from the line (echo/bleed mismatches).
    for (int iter = 0; iter < 3; ++iter) {
        std::vector<double> resid;
        for (const auto& an : pass.anchors) {
            if (an.used) {
                resid.push_back(std::abs(an.offset_sec - (a + d * an.ref_sec)));
            }
        }
        if (resid.size() < 3) {
            break;
        }
        const double thr = (std::max)(3.0 * 1.4826 * median(resid), 0.0005);
        bool changed = false;
        for (auto& an : pass.anchors) {
            if (an.used && std::abs(an.offset_sec - (a + d * an.ref_sec)) > thr) {
                an.used = false;
                changed = true;
            }
        }
        fit_line(pass.anchors, cfg.estimate_drift, a, d);
        if (!changed) {
            break;
        }
    }
    for (const auto& an : pass.anchors) {
        if (an.used) {
            pass.score += an.confidence;
        }
    }
    return pass;
}

}  // namespace

SyncResult estimate_sync(const std::vector<float>& reference, const std::vector<float>& other,
                         int sample_rate, const SyncConfig& cfg) {
    SyncResult res;
    if (reference.empty() || other.empty() || sample_rate <= 0) {
        return res;
    }
    // GCC-PHAT only uses 80 Hz - 5 kHz, so analyse at 16 kHz: 3x less work at
    // 48 kHz with no loss of timing precision (sub-sample peak interpolation).
    constexpr int kAnalysisRate = 16000;
    std::vector<float> ref_lo;
    std::vector<float> oth_lo;
    const std::vector<float>* ref_p = &reference;
    const std::vector<float>* oth_p = &other;
    int sr = sample_rate;
    if (sr > kAnalysisRate) {
        ref_lo = resample_to(reference, sr, kAnalysisRate);
        oth_lo = resample_to(other, sr, kAnalysisRate);
        ref_p = &ref_lo;
        oth_p = &oth_lo;
        sr = kAnalysisRate;
    }
    const auto& ref_a = *ref_p;
    const auto& oth_a = *oth_p;
    const auto candidates = coarse_offsets(ref_a, oth_a, sr, (std::max)(0.0, cfg.max_offset_sec), 5);

    const std::size_t w = static_cast<std::size_t>((std::max)(0.5, cfg.window_sec) * sr);
    const std::size_t max_lag = 2 * static_cast<std::size_t>((std::max)(0.01, cfg.search_sec) * sr);
    RealFft fft(next_pow2(2 * w + max_lag));

    // Verify every coarse candidate with a short precise pass, then run the
    // full pass from the one whose anchors agree best.
    double best_score = -1.0;
    res.coarse_offset_sec = candidates.front();
    if (candidates.size() > 1) {
        for (const double cand : candidates) {
            const Pass p = fine_pass(ref_a, oth_a, sr, cfg, fft, cand, 12);
            if (p.score > best_score) {
                best_score = p.score;
                res.coarse_offset_sec = cand;
            }
        }
    }
    Pass best = fine_pass(ref_a, oth_a, sr, cfg, fft, res.coarse_offset_sec, 0);
    res.anchors = std::move(best.anchors);
    const double a = best.a;
    const double d = best.d;

    double sq = 0.0;
    int used = 0;
    double t_min = 1e300;
    double t_max = -1e300;
    for (const auto& an : res.anchors) {
        if (an.used) {
            const double r = an.offset_sec - (a + d * an.ref_sec);
            sq += r * r;
            ++used;
            t_min = (std::min)(t_min, an.ref_sec);
            t_max = (std::max)(t_max, an.ref_sec);
        }
    }
    if (used > 0) {
        res.offset_sec = a;
        res.drift_ppm = cfg.estimate_drift ? d * 1e6 : 0.0;
        res.residual_ms = std::sqrt(sq / used) * 1000.0;
    } else {
        res.offset_sec = res.coarse_offset_sec;
    }
    // A drift estimate from anchors bunched together is noise, not drift.
    if (used > 0 && cfg.estimate_drift && (t_max - t_min) < 4.0 * cfg.window_sec) {
        res.drift_ppm = 0.0;
        double acc = 0.0;
        double wsum = 0.0;
        for (const auto& an : res.anchors) {
            if (an.used) {
                acc += an.confidence * an.offset_sec;
                wsum += an.confidence;
            }
        }
        res.offset_sec = acc / wsum;
    }
    res.anchors_used = used;
    res.reliable = used >= 3 && res.residual_ms < 2.0 && std::abs(res.drift_ppm) < kMaxDrift * 1e6;
    return res;
}

std::vector<float> apply_sync(const std::vector<float>& other, int other_rate, const SyncResult& sync,
                              std::size_t out_len, int out_rate) {
    std::vector<float> out(out_len, 0.0f);
    if (other.empty() || other_rate <= 0 || out_rate <= 0) {
        return out;
    }
    const double b = 1.0 + sync.drift_ppm * 1e-6;
    const double start = sync.offset_sec * other_rate;
    const double step = b * static_cast<double>(other_rate) / out_rate;

    // Fast path: pure integer shift at the same rate, no drift.
    const double rounded = std::round(start);
    if (other_rate == out_rate && sync.drift_ppm == 0.0 && std::abs(start - rounded) < 1e-9) {
        const long long shift = static_cast<long long>(rounded);
        for (std::size_t n = 0; n < out_len; ++n) {
            const long long src = static_cast<long long>(n) + shift;
            if (src >= 0 && src < static_cast<long long>(other.size())) {
                out[n] = other[static_cast<std::size_t>(src)];
            }
        }
        return out;
    }

    // Downsampling needs the interpolator's cutoff lowered to avoid aliasing.
    const double cutoff = step > 1.0 ? 0.97 / step : 1.0;
    const Interpolator interp(cutoff);
    for (std::size_t n = 0; n < out_len; ++n) {
        out[n] = interp.at(other, start + step * static_cast<double>(n));
    }
    return out;
}

std::vector<float> resample_to(const std::vector<float>& samples, int from_rate, int to_rate) {
    if (from_rate <= 0 || to_rate <= 0 || from_rate == to_rate) {
        return samples;
    }
    const auto len = static_cast<std::size_t>(
        std::llround(static_cast<double>(samples.size()) * to_rate / from_rate));
    return apply_sync(samples, from_rate, SyncResult{}, len, to_rate);
}

}  // namespace audio_core
