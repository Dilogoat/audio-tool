#include "audio_core/Leveler.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <deque>
#include <utility>

namespace audio_core {

namespace {

constexpr double kHopSec = 0.010;  // gain control rate: 100 Hz

double safe_or(double v, double fallback) { return std::isfinite(v) ? v : fallback; }

}  // namespace

LevelerResult apply_leveler(const std::vector<float>& samples, int sample_rate,
                            const LevelerConfig& cfg) {
    LevelerResult result;
    std::vector<std::vector<float>> channels{samples};
    const auto range = level_channels(channels, sample_rate, cfg);
    result.samples = std::move(channels.front());
    result.min_gain_db = range.min_gain_db;
    result.max_gain_db = range.max_gain_db;
    return result;
}

LevelerGainRange level_channels(std::vector<std::vector<float>>& channels, int sample_rate,
                                const LevelerConfig& cfg) {
    LevelerGainRange result;
    if (channels.empty() || channels.front().empty() || sample_rate <= 0) {
        return result;
    }

    const double target_db = safe_or(cfg.target_rms_dbfs, -20.0);
    const double max_boost = (std::max)(0.0, safe_or(cfg.max_boost_db, 12.0));
    const double max_cut = (std::max)(0.0, safe_or(cfg.max_cut_db, 12.0));
    const double gate_db = safe_or(cfg.gate_dbfs, -50.0);

    const std::size_t n = channels.front().size();
    const double channel_count = static_cast<double>(channels.size());
    const std::size_t hop = static_cast<std::size_t>(
        (std::max)(1LL, std::llround(kHopSec * sample_rate)));
    const std::size_t hops = (n + hop - 1) / hop;
    const double hop_sec = static_cast<double>(hop) / sample_rate;

    // Per-hop gating: a 10 ms hop is "voiced" when its own RMS reaches the
    // gate. Window levels are computed from voiced hops only, so a window that
    // straddles the end of a phrase is not mistaken for a quiet talker (which
    // would otherwise pump up the gain that is then held through the pause).
    const double gate_ms = std::pow(10.0, gate_db / 10.0);
    std::vector<double> prefix_e(hops + 1, 0.0);        // voiced energy
    std::vector<double> prefix_n(hops + 1, 0.0);        // voiced sample count
    std::vector<float> peak(hops, 0.0f);
    std::vector<char> voiced(hops, 0);
    bool any_voiced = false;
    for (std::size_t h = 0; h < hops; ++h) {
        double e = 0.0;
        float p = 0.0f;
        const std::size_t begin = h * hop;
        const std::size_t end = (std::min)(n, begin + hop);
        // One shared envelope (mean power, loudest peak) keeps the stereo
        // image still: every channel gets the same gain.
        for (const auto& samples : channels) {
            for (std::size_t i = begin; i < end; ++i) {
                const float v = std::isfinite(samples[i]) ? samples[i] : 0.0f;
                e += static_cast<double>(v) * static_cast<double>(v);
                p = (std::max)(p, std::fabs(v));
            }
        }
        e /= channel_count;
        const double count = static_cast<double>(end - begin);
        const bool is_voiced = e > 0.0 && e / count >= gate_ms;
        voiced[h] = is_voiced ? 1 : 0;
        any_voiced = any_voiced || is_voiced;
        prefix_e[h + 1] = prefix_e[h] + (is_voiced ? e : 0.0);
        prefix_n[h + 1] = prefix_n[h] + (is_voiced ? count : 0.0);
        peak[h] = p;
    }

    // Desired gain per voiced hop from a centred RMS window; unvoiced hops are
    // filled with the held gain below.
    const long long win = (std::max)(
        1LL, std::llround((std::max)(kHopSec, safe_or(cfg.window_sec, 0.4)) / hop_sec));
    std::vector<double> gain_db(hops, 0.0);
    std::deque<std::size_t> maxq;  // sliding max of peaks over the window
    std::size_t next_in = 0;
    for (std::size_t h = 0; h < hops && any_voiced; ++h) {
        const long long lo_signed = static_cast<long long>(h) - win / 2;
        const std::size_t lo = static_cast<std::size_t>((std::max)(0LL, lo_signed));
        const std::size_t hi = static_cast<std::size_t>(
            (std::min)(static_cast<long long>(hops), lo_signed + win));  // exclusive
        while (next_in < hi) {
            while (!maxq.empty() && peak[maxq.back()] <= peak[next_in]) {
                maxq.pop_back();
            }
            maxq.push_back(next_in++);
        }
        while (!maxq.empty() && maxq.front() < lo) {
            maxq.pop_front();
        }
        if (!voiced[h]) {
            continue;
        }

        // Hop h is voiced and inside [lo, hi), so the count is positive.
        const double ms = (prefix_e[hi] - prefix_e[lo]) / (prefix_n[hi] - prefix_n[lo]);
        const double level_db = 10.0 * std::log10(ms);
        double g = std::isfinite(level_db) ? std::clamp(target_db - level_db, -max_cut, max_boost) : 0.0;
        if (cfg.avoid_clipping && !maxq.empty()) {
            const double pk = static_cast<double>(peak[maxq.front()]);
            if (pk > 0.0) {
                g = (std::max)(-max_cut, (std::min)(g, -20.0 * std::log10(pk)));
            }
        }
        gain_db[h] = g;
    }
    if (!any_voiced) {
        return result;  // silence / noise floor only: leave untouched
    }

    // Hold the gain through gated stretches (leading ones take the first
    // voiced gain, so silence is never pumped up nor ramped).
    {
        std::size_t first = 0;
        while (!voiced[first]) {
            ++first;
        }
        double held = gain_db[first];
        for (std::size_t h = 0; h < hops; ++h) {
            if (voiced[h]) {
                held = gain_db[h];
            } else {
                gain_db[h] = held;
            }
        }
    }

    // Zero-phase smoothing: a forward then a backward one-pole pass, each
    // with half the configured time constant (attack when the gain goes down,
    // release when it goes up). The backward pass cancels the lag, so cuts
    // start just before loud passages instead of after them.
    const auto coef = [&](double tau) {
        return tau > 0.0 ? 1.0 - std::exp(-hop_sec / (0.5 * tau)) : 1.0;
    };
    const double attack = coef(safe_or(cfg.attack_sec, 1.0));
    const double release = coef(safe_or(cfg.release_sec, 3.0));
    {
        double g = gain_db[0];
        for (std::size_t h = 0; h < hops; ++h) {
            const double d = gain_db[h];
            g += (d - g) * (d < g ? attack : release);
            gain_db[h] = g;
        }
        g = gain_db[hops - 1];
        for (std::size_t h = hops; h-- > 0;) {
            const double d = gain_db[h];
            g += (d - g) * (d < g ? attack : release);
            gain_db[h] = g;
        }
    }

    result.min_gain_db = *std::min_element(gain_db.begin(), gain_db.end());
    result.max_gain_db = *std::max_element(gain_db.begin(), gain_db.end());

    // Per-sample gain: linear interpolation between hop centres.
    std::vector<double> lin(hops);
    for (std::size_t h = 0; h < hops; ++h) {
        lin[h] = std::pow(10.0, gain_db[h] / 20.0);
    }
    const double half = static_cast<double>(hop) / 2.0;
    for (std::size_t i = 0; i < n; ++i) {
        const double pos = (static_cast<double>(i) + 0.5 - half) / static_cast<double>(hop);
        double g;
        if (pos <= 0.0) {
            g = lin[0];
        } else {
            const std::size_t h = static_cast<std::size_t>(pos);
            if (h + 1 >= hops) {
                g = lin[hops - 1];
            } else {
                const double frac = pos - static_cast<double>(h);
                g = lin[h] + (lin[h + 1] - lin[h]) * frac;
            }
        }
        for (auto& samples : channels) {
            const double v = static_cast<double>(samples[i]) * g;
            samples[i] = std::isfinite(v) ? static_cast<float>(v) : 0.0f;
        }
    }
    return result;
}

}  // namespace audio_core
