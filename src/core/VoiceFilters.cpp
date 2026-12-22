#include "audio_core/VoiceFilters.hpp"

#include "audio_core/Biquad.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <stdexcept>
#include <utility>

namespace audio_core {

namespace {

constexpr double kPi = 3.14159265358979323846;

double sane(float v) {
    return std::isfinite(v) ? static_cast<double>(v) : 0.0;
}

float to_out(double v) {
    return std::isfinite(v) ? static_cast<float>(v) : 0.0f;
}

double to_db_power(double p) {
    return 10.0 * std::log10((std::max)(p, 1e-20));
}

// One-pole smoothing coefficient for a time constant in seconds.
double smoothing_coeff(double tau_sec, double fs) {
    const double samples = tau_sec * fs;
    if (!(samples > 1e-9)) {
        return 1.0;
    }
    return 1.0 - std::exp(-1.0 / samples);
}

// Runs `detect(j) -> gain` `lookahead` samples ahead of `apply(i, gain)`, so the
// gain computed while analysing sample j is applied to sample j - lookahead.
// Only a (lookahead + 1)-entry ring buffer is kept.
template <class Detect, class Apply>
void run_with_lookahead(std::size_t n, std::size_t lookahead, Detect&& detect, Apply&& apply) {
    std::vector<double> ring(lookahead + 1, 1.0);
    double last = 1.0;
    for (std::size_t j = 0; j < n + lookahead; ++j) {
        if (j < n) {
            last = detect(j);
        }
        ring[j % ring.size()] = last;
        if (j >= lookahead) {
            const std::size_t i = j - lookahead;
            apply(i, ring[j % ring.size()]);
        }
    }
}

// ---------------------------------------------------------------------------
// Hum detection
// ---------------------------------------------------------------------------

double goertzel_power(const std::vector<double>& x, double freq, double fs) {
    const double coeff = 2.0 * std::cos(2.0 * kPi * freq / fs);
    double s1 = 0.0;
    double s2 = 0.0;
    for (const double v : x) {
        const double s0 = v + coeff * s1 - s2;
        s2 = s1;
        s1 = s0;
    }
    return (std::max)(0.0, s1 * s1 + s2 * s2 - coeff * s1 * s2);
}

struct HumEstimate {
    bool detected = false;
    double fundamental_hz = 0.0;
    double level_db = -200.0;
};

constexpr int kDriftSteps = 41;  // -1 .. +1 Hz in 0.05 Hz steps
constexpr double kDriftStepHz = 0.05;
constexpr int kMaxDetHarmonics = 6;
// Neighbouring spectrum: outside the +-2 Hz Hann main lobe of a 1 s block and
// never on a line of the other (50 vs 60 Hz) family.
constexpr double kNeighbourOffsets[] = {-6.5, -5.5, -4.5, -3.5, 3.5, 4.5, 5.5, 6.5};
constexpr std::size_t kNumNeighbours = sizeof(kNeighbourOffsets) / sizeof(kNeighbourOffsets[0]);

HumEstimate detect_hum(const std::vector<float>& x, double fs, const HumConfig& cfg,
                       const std::vector<double>& candidates) {
    HumEstimate best;
    const std::size_t n = x.size();
    const std::size_t one_sec = static_cast<std::size_t>(std::llround(fs));
    const std::size_t block = std::min(n, one_sec);
    // Need at least ~0.5 s for the +-3.5..6.5 Hz neighbours to be resolved.
    if (block < 64 || block < one_sec / 2 || candidates.empty()) {
        return best;
    }

    // Rank one-second blocks (50 % overlap) by energy and keep the quietest
    // (speech pauses, where hum is most exposed). Digital silence is skipped.
    const std::size_t hop = std::max<std::size_t>(1, block / 2);
    std::vector<std::pair<double, std::size_t>> energies;
    energies.reserve((n - block) / hop + 1);
    for (std::size_t start = 0; start + block <= n; start += hop) {
        double acc = 0.0;
        for (std::size_t i = start; i < start + block; ++i) {
            const double v = sane(x[i]);
            acc += v * v;
        }
        const double ms = acc / static_cast<double>(block);
        if (ms > 1e-12) {
            energies.emplace_back(ms, start);
        }
    }
    if (energies.empty()) {
        return best;
    }
    std::sort(energies.begin(), energies.end());
    const std::size_t count = energies.size();
    std::size_t k = count / 4;
    k = (std::max)(k, std::min<std::size_t>(count, 4));
    k = std::min<std::size_t>(k, 16);

    std::vector<double> window(block);
    for (std::size_t i = 0; i < block; ++i) {
        window[i] = 0.5 - 0.5 * std::cos(2.0 * kPi * static_cast<double>(i) / static_cast<double>(block));
    }
    std::vector<double> buf(block);
    auto load_block = [&](std::size_t r) {
        const std::size_t start = energies[r].second;
        for (std::size_t i = 0; i < block; ++i) {
            buf[i] = sane(x[start + i]) * window[i];
        }
    };

    const int det_harmonics = std::clamp(cfg.harmonics, 1, kMaxDetHarmonics);
    const std::size_t nc = candidates.size();
    // Usable harmonics per candidate (neighbours must stay well below Nyquist).
    std::vector<int> nh(nc, 0);
    for (std::size_t c = 0; c < nc; ++c) {
        for (int h = 1; h <= det_harmonics; ++h) {
            if (h * (candidates[c] + 1.0) + 7.0 < 0.45 * fs) {
                nh[c] = h;
            }
        }
    }

    // Pass 1: harmonic line power per block on the drift grid.
    auto pidx = [&](std::size_t r, std::size_t c, int d, int h) {
        return ((r * nc + c) * kDriftSteps + static_cast<std::size_t>(d)) * kMaxDetHarmonics +
               static_cast<std::size_t>(h - 1);
    };
    std::vector<double> peak(k * nc * kDriftSteps * kMaxDetHarmonics, 0.0);
    for (std::size_t r = 0; r < k; ++r) {
        load_block(r);
        for (std::size_t c = 0; c < nc; ++c) {
            for (int d = 0; d < kDriftSteps; ++d) {
                const double f = candidates[c] + (d - kDriftSteps / 2) * kDriftStepHz;
                for (int h = 1; h <= nh[c]; ++h) {
                    peak[pidx(r, c, d, h)] = goertzel_power(buf, h * f, fs);
                }
            }
        }
    }
    // Refine the drift: maximise the level-normalised harmonic power.
    std::vector<int> best_d(nc, kDriftSteps / 2);
    for (std::size_t c = 0; c < nc; ++c) {
        double best_sum = -1.0;
        for (int d = 0; d < kDriftSteps; ++d) {
            double sum = 0.0;
            for (std::size_t r = 0; r < k; ++r) {
                for (int h = 1; h <= nh[c]; ++h) {
                    sum += peak[pidx(r, c, d, h)] / energies[r].first;
                }
            }
            // Prefer the nominal frequency on ties (e.g. no signal at all).
            if (sum > best_sum * (1.0 + 1e-9) ||
                (sum >= best_sum && std::abs(d - kDriftSteps / 2) < std::abs(best_d[c] - kDriftSteps / 2))) {
                best_sum = sum;
                best_d[c] = d;
            }
        }
    }

    // Pass 2: neighbouring spectrum around each refined harmonic. Each block
    // contributes its own line-to-neighbour ratio in dB (clamped), so loud
    // speech blocks that mask the hum cannot drown out quiet blocks where it is
    // exposed, while a chance noise peak in one block cannot fake a detection.
    std::vector<double> ratio_sum(nc * kMaxDetHarmonics, 0.0);
    std::vector<double> line_power(nc * kMaxDetHarmonics, 0.0);
    for (std::size_t r = 0; r < k; ++r) {
        load_block(r);
        for (std::size_t c = 0; c < nc; ++c) {
            const double f = candidates[c] + (best_d[c] - kDriftSteps / 2) * kDriftStepHz;
            for (int h = 1; h <= nh[c]; ++h) {
                double acc = 0.0;
                for (const double off : kNeighbourOffsets) {
                    acc += goertzel_power(buf, h * f + off, fs);
                }
                const double q = acc / static_cast<double>(kNumNeighbours);
                const double p = peak[pidx(r, c, best_d[c], h)];
                const std::size_t idx = c * kMaxDetHarmonics + static_cast<std::size_t>(h - 1);
                ratio_sum[idx] += std::clamp(10.0 * std::log10((p + 1e-30) / (q + 1e-30)), -20.0, 60.0);
                line_power[idx] += (std::max)(0.0, p - q);
            }
        }
    }

    // Hann-windowed Goertzel: a sine of amplitude A gives |X| = A * N / 4, so
    // its mean power A^2 / 2 is 8 |X|^2 / N^2.
    const double power_scale =
        8.0 / (static_cast<double>(block) * static_cast<double>(block) * static_cast<double>(k));
    double best_score = -1.0;
    for (std::size_t c = 0; c < nc; ++c) {
        double score = 0.0;
        double max_low_ratio = -1e9;
        double hum_power = 0.0;
        for (int h = 1; h <= nh[c]; ++h) {
            const std::size_t idx = c * kMaxDetHarmonics + static_cast<std::size_t>(h - 1);
            const double ratio_db = ratio_sum[idx] / static_cast<double>(k);
            score += std::clamp(ratio_db, 0.0, 60.0);
            if (h <= 3) {
                max_low_ratio = (std::max)(max_low_ratio, ratio_db);
            }
            if (ratio_db > 0.0) {
                hum_power += line_power[idx] * power_scale;
            }
        }
        const bool detected = nh[c] > 0 && max_low_ratio >= cfg.detect_threshold_db;
        if (detected && score > best_score) {
            best_score = score;
            best.detected = true;
            best.fundamental_hz = candidates[c] + (best_d[c] - kDriftSteps / 2) * kDriftStepHz;
            best.level_db = to_db_power(hum_power);
        }
    }
    return best;
}

}  // namespace

// ---------------------------------------------------------------------------
// Hum removal
// ---------------------------------------------------------------------------

HumResult remove_hum(const std::vector<float>& samples, int sample_rate, const HumConfig& config) {
    HumResult res;
    res.samples = samples;
    if (samples.empty() || sample_rate <= 0) {
        for (auto& v : res.samples) {
            v = to_out(sane(v));
        }
        return res;
    }
    const double fs = static_cast<double>(sample_rate);
    const bool forced_freq = std::isfinite(config.fundamental_hz) && config.fundamental_hz > 0.0;

    double notch_f0 = 0.0;
    if (config.auto_detect) {
        const std::vector<double> candidates =
            forced_freq ? std::vector<double>{config.fundamental_hz} : std::vector<double>{50.0, 60.0};
        const HumEstimate est = detect_hum(samples, fs, config, candidates);
        if (est.detected) {
            res.hum_detected = true;
            res.fundamental_hz = est.fundamental_hz;
            res.hum_level_db = est.level_db;
            notch_f0 = est.fundamental_hz;
        }
    } else if (forced_freq) {
        // Forced: notch exactly where asked; detection is informational only.
        const HumEstimate est = detect_hum(samples, fs, config, {config.fundamental_hz});
        res.hum_detected = est.detected;
        res.hum_level_db = est.level_db;
        res.fundamental_hz = config.fundamental_hz;
        notch_f0 = config.fundamental_hz;
    }

    BiquadCascade notches;
    if (notch_f0 > 0.0) {
        const double q = std::isfinite(config.q) ? std::clamp(config.q, 0.5, 1000.0) : 30.0;
        const int harmonics = std::clamp(config.harmonics, 1, 1000);
        for (int h = 1; h <= harmonics; ++h) {
            const double f = h * notch_f0;
            if (f >= 0.48 * fs) {
                break;
            }
            notches.add(design_biquad(BiquadType::Notch, fs, f, q));
        }
    }
    for (auto& v : res.samples) {
        v = to_out(notches.process(sane(v)));
    }
    return res;
}

// ---------------------------------------------------------------------------
// High-pass + plosive suppression
// ---------------------------------------------------------------------------

PlosiveResult apply_highpass_and_plosive(const std::vector<float>& samples, int sample_rate,
                                         const PlosiveConfig& config) {
    PlosiveResult res;
    res.samples.resize(samples.size());
    const std::size_t n = samples.size();
    if (n == 0) {
        return res;
    }
    if (sample_rate <= 0) {
        for (std::size_t i = 0; i < n; ++i) {
            res.samples[i] = to_out(sane(samples[i]));
        }
        return res;
    }
    const double fs = static_cast<double>(sample_rate);

    BiquadCascade hpf;
    if (std::isfinite(config.highpass_hz) && config.highpass_hz > 0.0) {
        const int order = config.highpass_order >= 3 ? 4 : 2;
        hpf = BiquadCascade(design_butterworth(BiquadType::Highpass, fs, std::min(config.highpass_hz, 0.45 * fs), order));
    }
    std::vector<float>& y = res.samples;
    for (std::size_t i = 0; i < n; ++i) {
        y[i] = to_out(hpf.process(sane(samples[i])));
    }

    if (!config.suppress_plosives || !std::isfinite(config.plosive_band_hz) || !(config.plosive_band_hz > 0.0)) {
        return res;
    }
    const double max_red = std::isfinite(config.max_reduction_db) ? std::clamp(config.max_reduction_db, 0.0, 120.0) : 0.0;
    if (max_red <= 0.0) {
        return res;
    }
    const double thr = std::isfinite(config.plosive_threshold_db) ? (std::max)(config.plosive_threshold_db, 0.0) : 6.0;
    const double band = std::min(config.plosive_band_hz, 0.45 * fs);

    constexpr double kAbsFloor = 1e-5;       // -50 dBFS LF power: quieter LF is never a pop
    constexpr double kBaselineFloor = 1e-7;  // -70 dBFS
    constexpr double kDominance = 0.5;       // LF >= 50 % of broadband power
    constexpr double kExitHysteresisDb = 3.0;

    const std::vector<BiquadCoeffs> lp4 = design_butterworth(BiquadType::Lowpass, fs, band, 4);
    BiquadCascade sc_lp(lp4);
    BiquadCascade split_hp(design_butterworth(BiquadType::Highpass, fs, band, 4));

    // Initial LF baseline: the quietest 10 ms sub-block within the first 300 ms,
    // so neither a leading pop nor steady LF content is mistaken for the baseline.
    double baseline = kBaselineFloor;
    {
        BiquadCascade pre(lp4);
        const std::size_t sub = std::max<std::size_t>(1, static_cast<std::size_t>(0.010 * fs));
        const std::size_t limit = std::min(n, static_cast<std::size_t>(0.300 * fs));
        double acc = 0.0;
        double min_pow = -1.0;
        for (std::size_t i = 0; i < limit; ++i) {
            const double v = pre.process(static_cast<double>(y[i]));
            acc += v * v;
            if ((i + 1) % sub == 0) {
                if (i + 1 > sub) {  // skip the filter warm-up block
                    const double p = acc / static_cast<double>(sub);
                    min_pow = min_pow < 0.0 ? p : std::min(min_pow, p);
                }
                acc = 0.0;
            }
        }
        if (min_pow > 0.0) {
            baseline = (std::max)(min_pow, kBaselineFloor);
        }
    }

    const double a_env = smoothing_coeff(0.005, fs);
    const double a_base = smoothing_coeff(0.400, fs);
    const double a_base_fast = smoothing_coeff(0.050, fs);
    const double a_att = smoothing_coeff(0.001, fs);
    const double a_rel = smoothing_coeff(0.030, fs);
    const std::size_t max_burst = static_cast<std::size_t>(0.150 * fs);
    const std::size_t exit_hold = std::max<std::size_t>(1, static_cast<std::size_t>(0.010 * fs));
    const std::size_t lookahead = static_cast<std::size_t>(std::llround(0.005 * fs));

    enum class State { Idle, Burst, Sustained };
    State state = State::Idle;
    double lf_env = 0.0;
    double bb_env = 0.0;
    double red_db = 0.0;
    std::size_t burst_len = 0;
    std::size_t below_len = 0;
    int count = 0;

    auto detect = [&](std::size_t j) {
        const double v = static_cast<double>(y[j]);
        const double lf = sc_lp.process(v);
        lf_env += a_env * (lf * lf - lf_env);
        bb_env += a_env * (v * v - bb_env);
        const double base = (std::max)(baseline, kBaselineFloor);
        const double excess = to_db_power(lf_env) - to_db_power(base);
        const bool below = excess < thr - kExitHysteresisDb;
        below_len = below ? below_len + 1 : 0;

        double target = 0.0;
        switch (state) {
            case State::Idle:
                baseline += a_base * (lf_env - baseline);
                if (lf_env > kAbsFloor && excess >= thr && lf_env >= kDominance * bb_env) {
                    state = State::Burst;
                    burst_len = 0;
                    target = std::clamp(excess, 0.0, max_red);
                }
                break;
            case State::Burst:
                ++burst_len;
                if (below_len >= exit_hold) {
                    state = State::Idle;
                    ++count;
                } else if (burst_len > max_burst) {
                    state = State::Sustained;  // long LF content, not a pop: release
                } else {
                    target = std::clamp(excess, 0.0, max_red);
                }
                break;
            case State::Sustained:
                baseline += a_base_fast * (lf_env - baseline);
                if (below_len >= exit_hold) {
                    state = State::Idle;
                }
                break;
        }
        red_db += (target > red_db ? a_att : a_rel) * (target - red_db);
        if (target <= 0.0 && red_db < 1e-3) {  // < 0.001 dB: snap back to exact pass-through
            red_db = 0.0;
        }
        return red_db > 0.0 ? std::pow(10.0, -red_db / 20.0) : 1.0;
    };
    auto apply = [&](std::size_t i, double g) {
        const double v = static_cast<double>(y[i]);
        const double high = split_hp.process(v);  // always run to keep state continuous
        if (g < 1.0) {
            y[i] = to_out(g * v + (1.0 - g) * high);
        }
    };
    run_with_lookahead(n, lookahead, detect, apply);
    if (state == State::Burst) {
        ++count;
    }
    res.plosives_suppressed = count;
    return res;
}

// ---------------------------------------------------------------------------
// De-esser
// ---------------------------------------------------------------------------

DeEssResult apply_deesser(const std::vector<float>& samples, int sample_rate, const DeEssConfig& config,
                          const std::vector<float>* sidechain) {
    DeEssResult res;
    const std::size_t n = samples.size();
    res.samples.resize(n);
    for (std::size_t i = 0; i < n; ++i) {
        res.samples[i] = to_out(sane(samples[i]));
    }
    if (n == 0 || sample_rate <= 0) {
        return res;
    }
    if (sidechain && sidechain->size() != n) {
        throw std::invalid_argument("apply_deesser: sidechain length differs from the audio");
    }
    const double fs = static_cast<double>(sample_rate);

    double hi = std::isfinite(config.high_hz) && config.high_hz > 0.0 ? config.high_hz : 0.45 * fs;
    hi = std::min(hi, 0.45 * fs);
    double lo = std::isfinite(config.low_hz) ? config.low_hz : 0.0;
    if (!(lo < hi)) {
        lo = hi / 1.5;
    }
    if (lo < 1500.0 || !(hi > lo)) {
        return res;  // no meaningful sibilant band at this sample rate / config
    }
    const double max_red = std::isfinite(config.max_reduction_db) ? std::clamp(config.max_reduction_db, 0.0, 120.0) : 0.0;
    if (max_red <= 0.0) {
        return res;
    }
    const double thr = std::isfinite(config.threshold_db) ? config.threshold_db : 6.0;
    const double attack_ms = std::isfinite(config.attack_ms) ? std::clamp(config.attack_ms, 0.0, 1000.0) : 1.0;
    const double release_ms = std::isfinite(config.release_ms) ? std::clamp(config.release_ms, 0.0, 10000.0) : 40.0;

    // Design the band-cut in the bilinear-prewarped domain so its -3 dB edges
    // land exactly on lo/hi even close to Nyquist (e.g. 5-7.2 kHz at 16 kHz).
    const double wl = std::tan(kPi * lo / fs);
    const double wh = std::tan(kPi * hi / fs);
    const double w0 = std::sqrt(wl * wh);
    const double fc = std::atan(w0) * fs / kPi;
    Biquad bp(design_biquad(BiquadType::Bandpass, fs, fc, w0 / (wh - wl)));
    BiquadCascade sc_band(design_butterworth(BiquadType::Highpass, fs, lo, 4));
    for (const auto& c : design_butterworth(BiquadType::Lowpass, fs, hi, 4)) {
        sc_band.add(c);
    }
    // Reference: the voice "body" half an octave below the sibilant band, so the
    // band's own filter skirts never count as non-sibilant energy.
    BiquadCascade sc_body(design_butterworth(BiquadType::Lowpass, fs, lo / std::sqrt(2.0), 4));

    constexpr double kBandFloor = 1e-7;  // -70 dBFS: ignore sibilance-band noise floor
    const double a_env = smoothing_coeff(0.003, fs);
    const double a_att = smoothing_coeff(attack_ms / 1000.0, fs);
    const double a_rel = smoothing_coeff(release_ms / 1000.0, fs);
    const std::size_t lookahead = static_cast<std::size_t>(std::llround(0.002 * fs));
    const std::size_t event_gap = std::max<std::size_t>(1, static_cast<std::size_t>(0.050 * fs));

    double band_env = 0.0;
    double body_env = 0.0;
    double red_db = 0.0;
    bool in_event = false;
    std::size_t quiet_len = 0;
    std::vector<float>& y = res.samples;

    auto detect = [&](std::size_t j) {
        const double v = sidechain ? sane((*sidechain)[j]) : static_cast<double>(y[j]);
        const double b = sc_band.process(v);
        band_env += a_env * (b * b - band_env);
        const double body = sc_body.process(v);
        body_env += a_env * (body * body - body_env);
        double target = 0.0;
        if (band_env > kBandFloor) {
            const double excess = to_db_power(band_env) - to_db_power((std::max)(body_env, 1e-12)) - thr;
            target = std::clamp(excess, 0.0, max_red);
        }
        red_db += (target > red_db ? a_att : a_rel) * (target - red_db);
        if (target <= 0.0 && red_db < 1e-3) {  // < 0.001 dB: snap back to exact pass-through
            red_db = 0.0;
        }
        if (target > 0.5) {
            if (!in_event) {
                in_event = true;
                ++res.events;
            }
            quiet_len = 0;
        } else if (in_event && target <= 0.0 && ++quiet_len >= event_gap) {
            in_event = false;
        }
        res.max_reduction_applied_db = (std::max)(res.max_reduction_applied_db, red_db);
        return red_db > 0.0 ? std::pow(10.0, -red_db / 20.0) : 1.0;
    };
    auto apply = [&](std::size_t i, double g) {
        const double v = static_cast<double>(y[i]);
        const double band = bp.process(v);  // always run to keep state continuous
        if (g < 1.0) {
            // (v - band) is exactly the complementary notch, so g == 1 is bit-exact.
            y[i] = to_out(v - (1.0 - g) * band);
        }
    };
    run_with_lookahead(n, lookahead, detect, apply);
    return res;
}

}  // namespace audio_core
