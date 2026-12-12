#include "audio_core/Loudness.hpp"

#include <algorithm>
#include <array>
#include <climits>
#include <cmath>
#include <cstddef>
#include <deque>
#include <utility>

namespace audio_core {

namespace {

// ---------------------------------------------------------------------------
// K-weighting (ITU-R BS.1770-4), derived per sample rate from the analog
// prototype exactly as libebur128 / pyloudnorm do: bilinear transform with
// frequency prewarping (K = tan(pi * f0 / fs)).
// ---------------------------------------------------------------------------
struct Biquad {
    double b0 = 1.0, b1 = 0.0, b2 = 0.0, a1 = 0.0, a2 = 0.0;
    double z1 = 0.0, z2 = 0.0;  // transposed direct form II state

    double process(double x) {
        const double y = b0 * x + z1;
        z1 = b1 * x - a1 * y + z2;
        z2 = b2 * x - a2 * y;
        return y;
    }
};

struct KWeighting {
    Biquad shelf;
    Biquad highpass;

    explicit KWeighting(int sample_rate) {
        const double fs = static_cast<double>(sample_rate);
        {
            // Stage 1: high shelf (head acoustic model).
            const double f0 = 1681.974450955533;
            const double gain_db = 3.999843853973347;
            const double q = 0.7071752369554196;
            const double k = std::tan(M_PI * f0 / fs);
            const double vh = std::pow(10.0, gain_db / 20.0);
            const double vb = std::pow(vh, 0.4996667741545416);
            const double a0 = 1.0 + k / q + k * k;
            shelf.b0 = (vh + vb * k / q + k * k) / a0;
            shelf.b1 = 2.0 * (k * k - vh) / a0;
            shelf.b2 = (vh - vb * k / q + k * k) / a0;
            shelf.a1 = 2.0 * (k * k - 1.0) / a0;
            shelf.a2 = (1.0 - k / q + k * k) / a0;
        }
        {
            // Stage 2: RLB high-pass.
            const double f0 = 38.13547087602444;
            const double q = 0.5003270373238773;
            const double k = std::tan(M_PI * f0 / fs);
            const double a0 = 1.0 + k / q + k * k;
            highpass.b0 = 1.0;
            highpass.b1 = -2.0;
            highpass.b2 = 1.0;
            highpass.a1 = 2.0 * (k * k - 1.0) / a0;
            highpass.a2 = (1.0 - k / q + k * k) / a0;
        }
    }

    double process(double x) { return highpass.process(shelf.process(x)); }
};

// ---------------------------------------------------------------------------
// 4x polyphase FIR interpolator for true-peak detection. Phase 0 is the
// original sample; phases 1..3 are Kaiser-windowed-sinc fractional-delay
// filters evaluating x(n + p/4) from 2*kHalf neighbouring samples.
// ---------------------------------------------------------------------------
constexpr int kOversample = 4;
constexpr int kHalf = 8;               // taps on each side
constexpr int kTaps = 2 * kHalf;       // taps per phase: x[n-kHalf+1 .. n+kHalf]

double bessel_i0(double x) {
    double sum = 1.0;
    double term = 1.0;
    const double q = x * x / 4.0;
    for (int k = 1; k < 50; ++k) {
        term *= q / (static_cast<double>(k) * static_cast<double>(k));
        sum += term;
        if (term < 1e-12 * sum) {
            break;
        }
    }
    return sum;
}

class TruePeakInterpolator {
public:
    TruePeakInterpolator() {
        const double beta = 7.0;
        const double i0_beta = bessel_i0(beta);
        for (int p = 1; p < kOversample; ++p) {
            const double frac = static_cast<double>(p) / kOversample;
            double sum = 0.0;
            for (int j = 0; j < kTaps; ++j) {
                const int k = j - kHalf + 1;
                const double t = static_cast<double>(k) - frac;  // never an integer
                const double sinc = std::sin(M_PI * t) / (M_PI * t);
                const double u = t / (kHalf + 0.5);
                const double w = bessel_i0(beta * std::sqrt((std::max)(0.0, 1.0 - u * u))) / i0_beta;
                taps_[p - 1][j] = sinc * w;
                sum += taps_[p - 1][j];
            }
            for (int j = 0; j < kTaps; ++j) {
                taps_[p - 1][j] /= sum;  // unity DC gain per phase
            }
        }
    }

    // Peak magnitude over the interval [n, n+1): the sample itself plus the
    // three interpolated points that follow it. Out-of-range samples are 0.
    double interval_peak(const float* x, long long n, long long size) const {
        double peak = std::fabs(static_cast<double>(x[n]));
        const long long lo = n - kHalf + 1;
        if (lo >= 0 && n + kHalf < size) {
            const float* base = x + lo;
            for (int p = 0; p < kOversample - 1; ++p) {
                double acc = 0.0;
                for (int j = 0; j < kTaps; ++j) {
                    acc += taps_[p][j] * static_cast<double>(base[j]);
                }
                peak = (std::max)(peak, std::fabs(acc));
            }
        } else {
            for (int p = 0; p < kOversample - 1; ++p) {
                double acc = 0.0;
                for (int j = 0; j < kTaps; ++j) {
                    const long long idx = lo + j;
                    if (idx >= 0 && idx < size) {
                        acc += taps_[p][j] * static_cast<double>(x[idx]);
                    }
                }
                peak = (std::max)(peak, std::fabs(acc));
            }
        }
        return peak;
    }

private:
    std::array<std::array<double, kTaps>, kOversample - 1> taps_{};
};

double amplitude_to_db(double a) {
    if (!(a > 0.0) || !std::isfinite(a)) {
        return kPeakFloorDb;
    }
    return (std::max)(kPeakFloorDb, 20.0 * std::log10(a));
}

double energy_to_lufs(double mean_square) {
    if (!(mean_square > 0.0)) {
        return kLoudnessFloorLufs - 100.0;  // below every gate
    }
    return -0.691 + 10.0 * std::log10(mean_square);
}

double sanitize_lufs(double v) {
    if (!std::isfinite(v)) {
        return kLoudnessFloorLufs;
    }
    return (std::max)(kLoudnessFloorLufs, v);
}

long long sub_block_start(long long k, int sample_rate) {
    return std::llround(static_cast<double>(k) * sample_rate / 10.0);
}

using ChannelRefs = std::vector<const std::vector<float>*>;

ChannelRefs refs_of(const std::vector<std::vector<float>>& channels) {
    ChannelRefs refs;
    for (const auto& c : channels) {
        refs.push_back(&c);
    }
    return refs;
}

double true_peak_linear(const ChannelRefs& channels, const TruePeakInterpolator& interp) {
    double peak = 0.0;
    for (const auto* x : channels) {
        const long long n = static_cast<long long>(x->size());
        for (long long i = 0; i < n; ++i) {
            peak = (std::max)(peak, interp.interval_peak(x->data(), i, n));
        }
    }
    return peak;
}

// Look-ahead limiter on all channels (in place, one shared gain) so every
// interpolated peak stays below `ceiling` (linear). Returns the number of samples whose gain was reduced.
long long limit_in_place(std::vector<std::vector<float>>& channels, int sample_rate, double ceiling,
                         double lookahead_ms, double release_ms,
                         const TruePeakInterpolator& interp) {
    const long long n = channels.empty() ? 0 : static_cast<long long>(channels.front().size());
    if (n == 0 || !(ceiling > 0.0)) {
        return 0;
    }
    const long long la = (std::max)(
        1LL, std::llround((std::max)(0.0, lookahead_ms) / 1000.0 * sample_rate));
    const double release_samples = (std::max)(1.0, release_ms / 1000.0 * sample_rate);
    const double release_step = 1.0 - std::exp(-1.0 / release_samples);

    // A: required gain per sample, covering the interpolated intervals on
    // both sides of the sample.
    std::vector<float> g(static_cast<std::size_t>(n));
    double prev_peak = 0.0;
    bool any = false;
    for (long long i = 0; i < n; ++i) {
        double peak = 0.0;
        for (const auto& y : channels) {
            peak = (std::max)(peak, interp.interval_peak(y.data(), i, n));
        }
        const double both = (std::max)(peak, prev_peak);
        prev_peak = peak;
        double r = 1.0;
        if (both > ceiling) {
            r = ceiling / both;
            any = true;
        }
        g[static_cast<std::size_t>(i)] = static_cast<float>(r);
    }
    if (!any) {
        return 0;
    }

    // B: look-ahead minimum t[i] = min(r[i .. i+la]) (sliding window, O(N)).
    std::deque<std::pair<long long, float>> window;
    for (long long i = n - 1; i >= 0; --i) {
        const float v = g[static_cast<std::size_t>(i)];
        while (!window.empty() && window.back().second >= v) {
            window.pop_back();
        }
        window.emplace_back(i, v);
        while (window.front().first > i + la) {
            window.pop_front();
        }
        g[static_cast<std::size_t>(i)] = window.front().second;
    }

    // C: instant attack (already looked ahead), exponential release.
    double env = g[0];
    for (long long i = 0; i < n; ++i) {
        const double t = g[static_cast<std::size_t>(i)];
        env = (std::min)(t, env + (1.0 - env) * release_step);
        g[static_cast<std::size_t>(i)] = static_cast<float>(env);
    }

    // D: moving average over [i-la, i] smooths the attack ramp. Because every
    // e[k] in that window is <= r[i] (i lies in k's look-ahead), the averaged
    // gain still satisfies the peak constraint. Values before 0 use e[0].
    const std::size_t len = static_cast<std::size_t>(la + 1);
    std::vector<float> ring(len, g[0]);
    double sum = static_cast<double>(g[0]) * static_cast<double>(len);
    std::size_t pos = 0;
    long long reduced = 0;
    for (long long i = 0; i < n; ++i) {
        const float e = g[static_cast<std::size_t>(i)];
        sum += static_cast<double>(e) - static_cast<double>(ring[pos]);
        ring[pos] = e;
        pos = (pos + 1) % len;
        // Clamp: never exceed the instantaneous envelope's bound of 1 and
        // guard against accumulated rounding in the running sum.
        const double s = std::clamp(sum / static_cast<double>(len), 0.0, 1.0);
        if (s < 1.0 - 1e-6) {
            ++reduced;
        }
        for (auto& y : channels) {
            y[static_cast<std::size_t>(i)] =
                static_cast<float>(static_cast<double>(y[static_cast<std::size_t>(i)]) * s);
        }
    }
    return reduced;
}

LoudnessStats measure(const ChannelRefs& channels, int sample_rate) {
    LoudnessStats stats;
    if (channels.empty() || channels.front()->empty() || sample_rate <= 0) {
        return stats;
    }
    const long long n = static_cast<long long>(channels.front()->size());

    // Peaks.
    double sample_peak = 0.0;
    for (const auto* samples : channels) {
        for (const float s : *samples) {
            const double a = std::fabs(static_cast<double>(s));
            if (std::isfinite(a)) {
                sample_peak = (std::max)(sample_peak, a);
            }
        }
    }
    const TruePeakInterpolator interp;
    const double true_peak = (std::max)(sample_peak, true_peak_linear(channels, interp));
    stats.sample_peak_dbfs = amplitude_to_db(sample_peak);
    stats.true_peak_dbtp = (std::max)(stats.sample_peak_dbfs, amplitude_to_db(true_peak));

    // K-weighted energy per 100 ms sub-block. 400 ms blocks with 75 % overlap
    // and 3 s short-term blocks are both whole multiples of the 100 ms hop.
    std::vector<double> sub_energy;
    std::vector<long long> sub_count;
    // BS.1770 sums the weighted channel powers (left/right/mono weight 1.0).
    std::vector<KWeighting> kw(channels.size(), KWeighting(sample_rate));
    {
        long long k = 0;
        long long start = 0;
        long long end = sub_block_start(1, sample_rate);
        double acc = 0.0;
        for (long long i = 0; i < n; ++i) {
            for (std::size_t c = 0; c < channels.size(); ++c) {
                const double v = kw[c].process(static_cast<double>((*channels[c])[static_cast<std::size_t>(i)]));
                acc += std::isfinite(v) ? v * v : 0.0;
            }
            if (i + 1 == end) {
                sub_energy.push_back(acc);
                sub_count.push_back(end - start);
                acc = 0.0;
                ++k;
                start = end;
                end = sub_block_start(k + 1, sample_rate);
            }
        }
    }
    const std::size_t subs = sub_energy.size();

    auto block_mean_square = [&](std::size_t first, std::size_t count) {
        double e = 0.0;
        long long c = 0;
        for (std::size_t j = first; j < first + count; ++j) {
            e += sub_energy[j];
            c += sub_count[j];
        }
        return c > 0 ? e / static_cast<double>(c) : 0.0;
    };

    // Integrated loudness (BS.1770-4 gating).
    constexpr std::size_t kMomentarySubs = 4;
    if (subs >= kMomentarySubs) {
        std::vector<double> blocks;
        blocks.reserve(subs - kMomentarySubs + 1);
        for (std::size_t j = 0; j + kMomentarySubs <= subs; ++j) {
            blocks.push_back(block_mean_square(j, kMomentarySubs));
        }
        double sum = 0.0;
        std::size_t count = 0;
        for (const double z : blocks) {
            if (energy_to_lufs(z) > kLoudnessFloorLufs) {
                sum += z;
                ++count;
            }
        }
        if (count > 0) {
            const double relative_gate = energy_to_lufs(sum / static_cast<double>(count)) - 10.0;
            double gated_sum = 0.0;
            std::size_t gated = 0;
            for (const double z : blocks) {
                const double l = energy_to_lufs(z);
                if (l > kLoudnessFloorLufs && l > relative_gate) {
                    gated_sum += z;
                    ++gated;
                }
            }
            if (gated > 0) {
                stats.integrated_lufs =
                    sanitize_lufs(energy_to_lufs(gated_sum / static_cast<double>(gated)));
            }
        }
    }

    // Short-term loudness and loudness range (EBU Tech 3342).
    constexpr std::size_t kShortTermSubs = 30;
    if (subs >= kShortTermSubs) {
        std::vector<double> st_energy;
        st_energy.reserve(subs - kShortTermSubs + 1);
        double st_max = kLoudnessFloorLufs;
        for (std::size_t j = 0; j + kShortTermSubs <= subs; ++j) {
            const double z = block_mean_square(j, kShortTermSubs);
            const double l = energy_to_lufs(z);
            st_max = (std::max)(st_max, l);
            if (l > kLoudnessFloorLufs) {
                st_energy.push_back(z);
            }
        }
        stats.short_term_max_lufs = sanitize_lufs(st_max);

        if (st_energy.size() >= 2) {
            double sum = 0.0;
            for (const double z : st_energy) {
                sum += z;
            }
            const double relative_gate = energy_to_lufs(sum / static_cast<double>(st_energy.size())) - 20.0;
            std::vector<double> gated;
            gated.reserve(st_energy.size());
            for (const double z : st_energy) {
                const double l = energy_to_lufs(z);
                if (l > relative_gate) {
                    gated.push_back(l);
                }
            }
            if (gated.size() >= 2) {
                std::sort(gated.begin(), gated.end());
                const auto pct = [&](double p) {
                    const double idx = p * static_cast<double>(gated.size() - 1);
                    return gated[static_cast<std::size_t>(std::llround(idx))];
                };
                const double lra = pct(0.95) - pct(0.10);
                stats.loudness_range_lu = std::isfinite(lra) ? (std::max)(0.0, lra) : 0.0;
            }
        }
    }
    return stats;
}

}  // namespace

LoudnessStats measure_loudness(const std::vector<float>& samples, int sample_rate) {
    return measure({&samples}, sample_rate);
}

LoudnessStats measure_loudness_channels(const std::vector<std::vector<float>>& channels, int sample_rate) {
    return measure(refs_of(channels), sample_rate);
}

NormalizeResult normalize_loudness(const std::vector<float>& samples, int sample_rate,
                                   const NormalizeConfig& cfg) {
    auto r = normalize_channels({samples}, sample_rate, cfg);
    NormalizeResult result;
    result.samples = std::move(r.channels.front());
    result.gain_db = r.gain_db;
    result.limited_samples = r.limited_samples;
    result.before = r.before;
    result.after = r.after;
    return result;
}

NormalizeChannelsResult normalize_channels(std::vector<std::vector<float>> source, int sample_rate,
                                           const NormalizeConfig& cfg) {
    NormalizeChannelsResult result;
    result.before = measure_loudness_channels(source, sample_rate);
    result.after = result.before;
    if (source.empty() || source.front().empty() || sample_rate <= 0 ||
        result.before.integrated_lufs <= kLoudnessFloorLufs || !std::isfinite(cfg.target_lufs)) {
        result.channels = std::move(source);
        return result;
    }
    result.channels.resize(source.size());

    const double ceiling_db = std::isfinite(cfg.true_peak_ceiling_dbtp) ? cfg.true_peak_ceiling_dbtp : -1.0;
    const double ceiling = std::pow(10.0, ceiling_db / 20.0);
    // Aim slightly under the ceiling: the limiter computes gain from the
    // interpolated peaks of the un-limited signal, and a time-varying gain
    // shifts inter-sample peaks by a tiny amount.
    const double internal_ceiling = ceiling * std::pow(10.0, -0.05 / 20.0);
    const TruePeakInterpolator interp;

    // Static gain + limiter. Limiting removes some loudness, so when the
    // result lands short of the target the static gain is raised (bounded)
    // and the chain re-run from the source, like a two-pass loudnorm.
    constexpr int kMaxGainPasses = 3;
    constexpr double kToleranceLu = 0.2;
    constexpr double kMaxMakeupDb = 6.0;
    const double base_gain_db = cfg.target_lufs - result.before.integrated_lufs;
    double gain_db = base_gain_db;
    for (int attempt = 0; attempt < kMaxGainPasses; ++attempt) {
        const double gain = std::pow(10.0, gain_db / 20.0);
        for (std::size_t c = 0; c < source.size(); ++c) {
            const auto& in = source[c];
            auto& out = result.channels[c];
            out.resize(in.size());
            for (std::size_t i = 0; i < in.size(); ++i) {
                const double v = static_cast<double>(in[i]) * gain;
                out[i] = std::isfinite(v) ? static_cast<float>(v) : 0.0f;
            }
        }

        long long limited = 0;
        for (int pass = 0; pass < 4; ++pass) {
            if (true_peak_linear(refs_of(result.channels), interp) <= ceiling) {
                break;
            }
            const long long reduced =
                limit_in_place(result.channels, sample_rate, internal_ceiling,
                               cfg.limiter_lookahead_ms, cfg.limiter_release_ms, interp);
            limited = (std::max)(limited, reduced);
        }
        // Final guard: if residual overshoot remains, scale the whole buffer.
        const double final_tp = true_peak_linear(refs_of(result.channels), interp);
        if (final_tp > ceiling) {
            const double scale = ceiling / final_tp;
            for (auto& ch : result.channels) {
                for (float& s : ch) {
                    s = static_cast<float>(static_cast<double>(s) * scale);
                }
            }
        }

        result.gain_db = gain_db;
        result.limited_samples = static_cast<int>((std::min)(limited, static_cast<long long>(INT_MAX)));
        result.after = measure_loudness_channels(result.channels, sample_rate);

        const double shortfall = cfg.target_lufs - result.after.integrated_lufs;
        if (limited == 0 || std::fabs(shortfall) <= kToleranceLu ||
            !std::isfinite(shortfall) || attempt + 1 == kMaxGainPasses) {
            break;
        }
        const double next = std::clamp(gain_db + shortfall, base_gain_db, base_gain_db + kMaxMakeupDb);
        if (next == gain_db) {
            break;
        }
        gain_db = next;
    }
    return result;
}

}  // namespace audio_core
