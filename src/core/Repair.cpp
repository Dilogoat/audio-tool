#include "audio_core/Repair.hpp"

#include <Eigen/Dense>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>

namespace audio_core {

namespace {

using Index = long long;

constexpr int kMinOrder = 2;
constexpr int kMaxOrder = 64;
constexpr int kDeclipMaxOrder = 32;
// Reconstructions louder than this multiple of the window's clean peak are
// treated as a blown-up solve and replaced by the fallback.
constexpr double kBlowUpFactor = 8.0;
// Clipped runs closer than this are reported as one region.
constexpr double kRegionMergeSec = 0.010;

// Default AR order: roughly one coefficient per kHz plus a floor.
// 8 kHz -> 24, 16 kHz -> 32, 44.1/48 kHz -> 60/64.
int default_order(int sample_rate) {
    return std::clamp(sample_rate / 1000 + 16, 16, kMaxOrder);
}

bool all_finite(const std::vector<double>& v) {
    return std::all_of(v.begin(), v.end(), [](double d) { return std::isfinite(d); });
}

// Number of rows x[n-p..n] lying entirely in known samples.
int count_known_rows(const std::vector<std::uint8_t>& unknown, int p) {
    int run = 0;
    int rows = 0;
    for (const auto u : unknown) {
        run = u ? 0 : run + 1;
        if (run >= p + 1) {
            ++rows;
        }
    }
    return rows;
}

// Fits an order-p AR model with the forward-backward covariance method and
// returns the prediction-error filter b = [1, -a1, ..., -ap]. When known_only is
// set, only rows made entirely of known samples are used; otherwise every row
// is used with the current values of the unknown samples (Janssen re-estimate).
bool estimate_ar(const std::vector<double>& x, const std::vector<std::uint8_t>& unknown, int p,
                 bool known_only, std::vector<double>& b) {
    const int n = static_cast<int>(x.size());
    if (p < 1 || n < 2 * p + 1) {
        return false;
    }
    Eigen::MatrixXd r_mat = Eigen::MatrixXd::Zero(p, p);
    Eigen::VectorXd r_vec = Eigen::VectorXd::Zero(p);
    Eigen::MatrixXd fwd(p, p);
    Eigen::MatrixXd bwd(p, p);
    auto xs = [&x](int i) { return x[static_cast<std::size_t>(i)]; };
    // Rows n (forward: predict x[n] from x[n-1..n-p]; backward: predict x[n-p]
    // from x[n-p+1..n]) come in contiguous intervals [a, z]. Per interval the
    // covariance is built in O(L p + p^2): first row directly, the rest via the
    // shift recursion F(i+1,j+1) = F(i,j) + x[a-2-i]x[a-2-j] - x[z-1-i]x[z-1-j]
    // (and the mirror image for the backward matrix).
    auto add_interval = [&](int a, int z) {
        for (int j = 0; j < p; ++j) {
            double f0 = 0.0;
            double b0 = 0.0;
            double rv = 0.0;
            for (int t = a; t <= z; ++t) {
                f0 += xs(t - 1) * xs(t - 1 - j);
                b0 += xs(t - p + 1) * xs(t - p + 1 + j);
                rv += xs(t) * xs(t - 1 - j) + xs(t - p) * xs(t - p + 1 + j);
            }
            fwd(0, j) = f0;
            bwd(0, j) = b0;
            r_vec(j) += rv;
        }
        for (int i = 0; i + 1 < p; ++i) {
            for (int j = i; j + 1 < p; ++j) {
                fwd(i + 1, j + 1) = fwd(i, j) + xs(a - 2 - i) * xs(a - 2 - j) - xs(z - 1 - i) * xs(z - 1 - j);
                bwd(i + 1, j + 1) =
                    bwd(i, j) - xs(a - p + 1 + i) * xs(a - p + 1 + j) + xs(z - p + 2 + i) * xs(z - p + 2 + j);
            }
        }
        for (int i = 0; i < p; ++i) {
            for (int j = i; j < p; ++j) {
                r_mat(i, j) += fwd(i, j) + bwd(i, j);
            }
        }
    };
    int rows = 0;
    int run = 0;
    int start = -1;
    for (int t = 0; t < n; ++t) {
        run = unknown[static_cast<std::size_t>(t)] ? 0 : run + 1;
        const bool valid = t >= p && (!known_only || run >= p + 1);
        if (valid) {
            if (start < 0) {
                start = t;
            }
            ++rows;
        } else if (start >= 0) {
            add_interval(start, t - 1);
            start = -1;
        }
    }
    if (start >= 0) {
        add_interval(start, n - 1);
    }
    if (rows < p) {
        return false;
    }
    const double trace = r_mat.trace();
    if (!(trace > 1e-18) || !std::isfinite(trace)) {
        return false;  // silence or garbage: nothing to model
    }
    for (int r = 0; r < p; ++r) {
        for (int c = r + 1; c < p; ++c) {
            r_mat(c, r) = r_mat(r, c);
        }
        r_mat(r, r) += 1e-6 * trace / p;  // light ridge for tonal/low-rank context
    }
    const Eigen::LDLT<Eigen::MatrixXd> ldlt(r_mat);
    if (ldlt.info() != Eigen::Success) {
        return false;
    }
    const Eigen::VectorXd a = ldlt.solve(r_vec);
    b.assign(static_cast<std::size_t>(p) + 1, 1.0);
    for (int k = 0; k < p; ++k) {
        b[static_cast<std::size_t>(k) + 1] = -a(k);
    }
    return all_finite(b);
}

// LSAR solve: sets the unknown samples of x to the values minimising the sum of
// squared forward and backward prediction errors of filter b. The normal
// equations are banded (bandwidth p) in the unknowns, so a banded Cholesky is
// used: O(m p^2) for m unknowns. Returns false (x untouched) if ill-conditioned.
bool solve_lsar(std::vector<double>& x, const std::vector<std::uint8_t>& unknown,
                const std::vector<double>& b) {
    const int n = static_cast<int>(x.size());
    const int p = static_cast<int>(b.size()) - 1;
    if (p < 1 || n < p + 1) {
        return false;
    }
    std::vector<int> idx(static_cast<std::size_t>(n), -1);
    std::vector<int> prefix(static_cast<std::size_t>(n) + 1, 0);
    std::vector<int> pos;
    for (int i = 0; i < n; ++i) {
        prefix[static_cast<std::size_t>(i) + 1] = prefix[static_cast<std::size_t>(i)];
        if (unknown[static_cast<std::size_t>(i)]) {
            idx[static_cast<std::size_t>(i)] = static_cast<int>(pos.size());
            pos.push_back(i);
            ++prefix[static_cast<std::size_t>(i) + 1];
        }
    }
    const int m = static_cast<int>(pos.size());
    if (m == 0) {
        return true;
    }
    const std::size_t bw = static_cast<std::size_t>(p) + 1;
    // band[k * bw + d] holds A(k, k - d).
    std::vector<double> band(static_cast<std::size_t>(m) * bw, 0.0);
    std::vector<double> rhs(static_cast<std::size_t>(m), 0.0);
    std::vector<int> ks(bw);
    std::vector<double> cs(bw);

    auto add_row = [&](int s, bool forward) {
        int cnt = 0;
        double known = 0.0;
        for (int q = s; q <= s + p; ++q) {
            const double coef = forward ? b[static_cast<std::size_t>(s + p - q)]
                                        : b[static_cast<std::size_t>(q - s)];
            const int k = idx[static_cast<std::size_t>(q)];
            if (k >= 0) {
                ks[static_cast<std::size_t>(cnt)] = k;
                cs[static_cast<std::size_t>(cnt)] = coef;
                ++cnt;
            } else {
                known += coef * x[static_cast<std::size_t>(q)];
            }
        }
        for (int a = 0; a < cnt; ++a) {
            const int ka = ks[static_cast<std::size_t>(a)];
            const double ca = cs[static_cast<std::size_t>(a)];
            rhs[static_cast<std::size_t>(ka)] -= ca * known;
            for (int c = 0; c <= a; ++c) {
                const int kc = ks[static_cast<std::size_t>(c)];
                band[static_cast<std::size_t>(ka) * bw + static_cast<std::size_t>(ka - kc)] +=
                    ca * cs[static_cast<std::size_t>(c)];
            }
        }
    };
    for (int s = 0; s + p < n; ++s) {
        if (prefix[static_cast<std::size_t>(s + p) + 1] == prefix[static_cast<std::size_t>(s)]) {
            continue;
        }
        add_row(s, true);
        add_row(s, false);
    }

    double max_diag = 0.0;
    for (int k = 0; k < m; ++k) {
        max_diag = (std::max)(max_diag, band[static_cast<std::size_t>(k) * bw]);
    }
    if (!(max_diag > 0.0) || !std::isfinite(max_diag)) {
        return false;
    }
    for (int k = 0; k < m; ++k) {
        band[static_cast<std::size_t>(k) * bw] += 1e-9 * max_diag;
    }

    // In-place banded Cholesky: band becomes L with the same layout.
    auto at = [&](int i, int j) -> double& {
        return band[static_cast<std::size_t>(i) * bw + static_cast<std::size_t>(i - j)];
    };
    const double tiny = 1e-13 * max_diag;
    for (int i = 0; i < m; ++i) {
        const int j0 = (std::max)(0, i - p);
        for (int j = j0; j <= i; ++j) {
            double sum = at(i, j);
            for (int l = j0; l < j; ++l) {
                sum -= at(i, l) * at(j, l);
            }
            if (i == j) {
                if (!(sum > tiny)) {
                    return false;
                }
                at(i, i) = std::sqrt(sum);
            } else {
                at(i, j) = sum / at(j, j);
            }
        }
    }
    for (int i = 0; i < m; ++i) {  // L y = rhs
        double sum = rhs[static_cast<std::size_t>(i)];
        for (int l = (std::max)(0, i - p); l < i; ++l) {
            sum -= at(i, l) * rhs[static_cast<std::size_t>(l)];
        }
        rhs[static_cast<std::size_t>(i)] = sum / at(i, i);
    }
    for (int i = m - 1; i >= 0; --i) {  // L^T z = y
        double sum = rhs[static_cast<std::size_t>(i)];
        for (int k = i + 1; k <= (std::min)(m - 1, i + p); ++k) {
            sum -= at(k, i) * rhs[static_cast<std::size_t>(k)];
        }
        rhs[static_cast<std::size_t>(i)] = sum / at(i, i);
    }
    if (!all_finite(rhs)) {
        return false;
    }
    for (int k = 0; k < m; ++k) {
        x[static_cast<std::size_t>(pos[static_cast<std::size_t>(k)])] = rhs[static_cast<std::size_t>(k)];
    }
    return true;
}

// First-pass model: from clean rows only, shrinking the order until enough
// clean rows exist; if there are none, from all rows with the current fill.
bool fit_initial_model(const std::vector<double>& x, const std::vector<std::uint8_t>& unknown,
                       int max_order, std::vector<double>& b) {
    const int n = static_cast<int>(x.size());
    int p = (std::min)(max_order, n / 4);
    while (p >= kMinOrder && count_known_rows(unknown, p) < 2 * p) {
        p = (std::min)(p - 1, p * 3 / 4);
    }
    if (p >= kMinOrder && estimate_ar(x, unknown, p, true, b)) {
        return true;
    }
    p = (std::min)(max_order, n / 4);
    return p >= kMinOrder && estimate_ar(x, unknown, p, false, b);
}

// Rejects reconstructions that blew up relative to the clean audio around them.
bool plausible(const std::vector<double>& x, const std::vector<std::uint8_t>& unknown,
               double floor_peak) {
    double known_peak = floor_peak;
    double unknown_peak = 0.0;
    for (std::size_t i = 0; i < x.size(); ++i) {
        const double a = std::fabs(x[i]);
        if (!std::isfinite(a)) {
            return false;
        }
        if (unknown[i]) {
            unknown_peak = (std::max)(unknown_peak, a);
        } else {
            known_peak = (std::max)(known_peak, a);
        }
    }
    return unknown_peak <= kBlowUpFactor * known_peak + 1e-9;
}

// Two-pass (Janssen) LSAR fill of all unknown samples of a window.
bool lsar_fill(std::vector<double>& x, const std::vector<std::uint8_t>& unknown, int max_order) {
    std::vector<double> b;
    if (!fit_initial_model(x, unknown, max_order, b)) {
        return false;
    }
    std::vector<double> trial = x;
    if (!solve_lsar(trial, unknown, b) || !plausible(trial, unknown, 0.0)) {
        return false;
    }
    // Second pass: re-fit on the whole window including the first reconstruction.
    std::vector<double> refined = trial;
    const int p = static_cast<int>(b.size()) - 1;
    if (estimate_ar(trial, unknown, (std::min)(max_order, (std::max)(p, static_cast<int>(x.size()) / 4)),
                    false, b) &&
        solve_lsar(refined, unknown, b) && plausible(refined, unknown, 0.0)) {
        x.swap(refined);
    } else {
        x.swap(trial);
    }
    return true;
}

// One constrained LSAR pass: active-set approximation of "keep the sign and stay
// at or beyond the clip level". level[i] is the signed clip level of unknown
// sample i (0 = unconstrained).
bool constrained_solve(std::vector<double>& x, const std::vector<std::uint8_t>& unknown,
                       const std::vector<double>& level, const std::vector<double>& b) {
    std::vector<std::uint8_t> free_mask = unknown;
    constexpr int kMaxActiveSetIterations = 12;
    for (int it = 0; it < kMaxActiveSetIterations; ++it) {
        if (!solve_lsar(x, free_mask, b)) {
            return false;
        }
        bool violated = false;
        for (std::size_t i = 0; i < x.size(); ++i) {
            const double lv = level[i];
            if (!free_mask[i] || lv == 0.0) {
                continue;
            }
            if ((lv > 0.0 && x[i] < lv) || (lv < 0.0 && x[i] > lv)) {
                x[i] = lv;
                free_mask[i] = 0;
                violated = true;
            }
        }
        if (!violated) {
            break;
        }
    }
    for (std::size_t i = 0; i < x.size(); ++i) {  // in case the iteration cap was hit
        const double lv = level[i];
        if (unknown[i] && ((lv > 0.0 && x[i] < lv) || (lv < 0.0 && x[i] > lv))) {
            x[i] = lv;
        }
    }
    return true;
}

bool constrained_fill(std::vector<double>& x, const std::vector<std::uint8_t>& unknown,
                      const std::vector<double>& level, int max_order, double clip_peak) {
    std::vector<double> b;
    if (!fit_initial_model(x, unknown, max_order, b)) {
        return false;
    }
    std::vector<double> trial = x;
    if (!constrained_solve(trial, unknown, level, b) || !plausible(trial, unknown, clip_peak)) {
        return false;
    }
    std::vector<double> refined = x;
    const int p = static_cast<int>(b.size()) - 1;
    if (estimate_ar(trial, unknown, (std::min)(max_order, (std::max)(p, static_cast<int>(x.size()) / 4)),
                    false, b) &&
        constrained_solve(refined, unknown, level, b) && plausible(refined, unknown, clip_peak)) {
        x.swap(refined);
    } else {
        x.swap(trial);
    }
    return true;
}

// Cubic Hermite bridge across [s, e) using the slopes at the gap edges; holds
// the available edge value when only one side exists, zero if neither does.
void fallback_fill(std::vector<float>& x, Index s, Index e) {
    const Index n = static_cast<Index>(x.size());
    const bool has_l = s > 0;
    const bool has_r = e < n;
    if (!has_l && !has_r) {
        std::fill(x.begin() + s, x.begin() + e, 0.0f);
        return;
    }
    if (!has_l || !has_r) {
        const float v = has_l ? x[static_cast<std::size_t>(s - 1)] : x[static_cast<std::size_t>(e)];
        std::fill(x.begin() + s, x.begin() + e, v);
        return;
    }
    const double y0 = x[static_cast<std::size_t>(s - 1)];
    const double y1 = x[static_cast<std::size_t>(e)];
    const double span = static_cast<double>(e - s + 1);
    const double m0 = (s >= 2 ? y0 - x[static_cast<std::size_t>(s - 2)] : y1 - y0) * span;
    const double m1 = (e + 1 < n ? x[static_cast<std::size_t>(e + 1)] - y1 : y1 - y0) * span;
    for (Index i = s; i < e; ++i) {
        const double t = static_cast<double>(i - s + 1) / span;
        const double t2 = t * t;
        const double t3 = t2 * t;
        const double v = (2 * t3 - 3 * t2 + 1) * y0 + (t3 - 2 * t2 + t) * m0 + (-2 * t3 + 3 * t2) * y1 +
                         (t3 - t2) * m1;
        x[static_cast<std::size_t>(i)] = static_cast<float>(std::clamp(v, -1.0, 1.0));
    }
}

struct Span {
    Index start = 0;
    Index end = 0;
};

// Repairs x[s, e) from a window [s - ctx, e + ctx). `others` are additional
// corrupt spans treated as unknown inside the window but not written back.
bool repair_span(std::vector<float>& x, Index s, Index e, Index ctx, int max_order,
                 const std::vector<Span>& others) {
    const Index n = static_cast<Index>(x.size());
    const Index w0 = (std::max)(Index{0}, s - ctx);
    const Index w1 = (std::min)(n, e + ctx);
    const std::size_t len = static_cast<std::size_t>(w1 - w0);
    std::vector<double> w(len);
    std::vector<std::uint8_t> unknown(len, 0);
    for (std::size_t i = 0; i < len; ++i) {
        w[i] = x[static_cast<std::size_t>(w0) + i];
    }
    for (const auto& o : others) {
        const Index a = (std::max)(o.start, w0);
        const Index z = (std::min)(o.end, w1);
        for (Index i = a; i < z; ++i) {
            unknown[static_cast<std::size_t>(i - w0)] = 1;
        }
    }
    for (Index i = s; i < e; ++i) {
        unknown[static_cast<std::size_t>(i - w0)] = 1;
    }
    // Seed unknowns with a smooth bridge rather than click garbage, in case the
    // model has to be fitted on all rows.
    {
        std::vector<float> seed(x.begin() + w0, x.begin() + w1);
        Index i = 0;
        const Index wl = static_cast<Index>(len);
        while (i < wl) {
            if (!unknown[static_cast<std::size_t>(i)]) {
                ++i;
                continue;
            }
            Index j = i;
            while (j < wl && unknown[static_cast<std::size_t>(j)]) {
                ++j;
            }
            fallback_fill(seed, i, j);
            for (Index k = i; k < j; ++k) {
                w[static_cast<std::size_t>(k)] = seed[static_cast<std::size_t>(k)];
            }
            i = j;
        }
    }
    if (!lsar_fill(w, unknown, max_order)) {
        return false;
    }
    for (Index i = s; i < e; ++i) {
        x[static_cast<std::size_t>(i)] =
            static_cast<float>(std::clamp(w[static_cast<std::size_t>(i - w0)], -1.0, 1.0));
    }
    return true;
}

struct ClipRun {
    Index start = 0;
    Index end = 0;
    double level = 0.0;  // signed clip level (the run's smallest magnitude)
};

struct RunDetection {
    std::vector<ClipRun> runs;
    float clip_level = 0.0f;
};

RunDetection find_clip_runs(const std::vector<float>& x, int min_run, double level_fraction) {
    RunDetection out;
    const Index n = static_cast<Index>(x.size());
    if (n == 0) {
        return out;
    }
    const Index min_len = (std::max)(2, min_run);
    const double frac = std::clamp(level_fraction, 0.5, 1.0);
    float pos_peak = 0.0f;
    float neg_peak = 0.0f;
    for (const float v : x) {
        if (std::isfinite(v)) {
            pos_peak = (std::max)(pos_peak, v);
            neg_peak = (std::max)(neg_peak, -v);
        }
    }
    float found_level = 0.0f;
    for (const int sign : {1, -1}) {
        const double peak = sign > 0 ? pos_peak : neg_peak;
        if (!(peak > 0.0)) {
            continue;
        }
        const double thr = frac * peak;
        auto mag = [&](Index i) { return sign * static_cast<double>(x[static_cast<std::size_t>(i)]); };
        Index i = 0;
        while (i < n) {
            if (!(mag(i) >= thr)) {
                ++i;
                continue;
            }
            Index j = i;
            double lo = mag(i);
            double hi = lo;
            while (j < n && mag(j) >= thr) {
                lo = (std::min)(lo, mag(j));
                hi = (std::max)(hi, mag(j));
                ++j;
            }
            if (j - i >= min_len && (i > 0 || j < n)) {
                // A clipped run is flat compared to the slope entering/leaving
                // it; a rounded natural peak is not (ratio <= 3 for a parabola).
                const double spread = hi - lo;
                double step = std::numeric_limits<double>::infinity();
                if (i > 0) {
                    step = (std::min)(step, lo - mag(i - 1));
                }
                if (j < n) {
                    step = (std::min)(step, lo - mag(j));
                }
                if (step > 4.0 * spread) {
                    out.runs.push_back({i, j, sign * lo});
                    found_level = (std::max)(found_level, static_cast<float>(lo));
                }
            }
            i = j;
        }
    }
    std::sort(out.runs.begin(), out.runs.end(),
              [](const ClipRun& a, const ClipRun& b) { return a.start < b.start; });
    out.clip_level = found_level > 0.0f ? found_level : (std::max)(pos_peak, neg_peak);
    return out;
}

}  // namespace

bool ar_interpolate(std::vector<float>& samples, std::size_t gap_start, std::size_t gap_len, int context,
                    int max_order) {
    const Index n = static_cast<Index>(samples.size());
    const Index s = (std::min)(static_cast<Index>(gap_start), n);
    const Index e = (std::min)(n, s + static_cast<Index>((std::min)(gap_len, samples.size())));
    if (e <= s) {
        return true;
    }
    const int order = std::clamp(max_order, kMinOrder, kMaxOrder);
    const Index ctx = context > 0 ? Index{context} : (std::max)({Index{4} * order, e - s, Index{64}});
    if (repair_span(samples, s, e, ctx, order, {})) {
        return true;
    }
    fallback_fill(samples, s, e);
    return false;
}

ClickRepairResult repair_clicks(const std::vector<float>& samples, int sample_rate,
                                const std::vector<Marker>& markers, const ClickRepairConfig& config) {
    ClickRepairResult result;
    result.samples = samples;
    if (samples.empty() || sample_rate <= 0) {
        return result;
    }
    const Index n = static_cast<Index>(samples.size());
    const double sr = static_cast<double>(sample_rate);

    std::vector<Span> spans;
    for (const auto& m : markers) {
        if (m.type != MarkerType::Click || !std::isfinite(m.start_sec) || !std::isfinite(m.end_sec)) {
            continue;
        }
        const double lo = (std::min)(m.start_sec, m.end_sec);
        const double hi = (std::max)(m.start_sec, m.end_sec);
        const Index s = static_cast<Index>(std::clamp(std::floor(lo * sr), 0.0, static_cast<double>(n)));
        const Index e = static_cast<Index>(std::clamp(std::ceil(hi * sr), 0.0, static_cast<double>(n)));
        if (e > s) {
            spans.push_back({s, e});
        } else if (e == s && s < n && hi * sr >= 0.0) {
            spans.push_back({s, s + 1});  // zero-length marker: treat as one sample
        }
    }
    if (spans.empty()) {
        return result;
    }
    std::sort(spans.begin(), spans.end(), [](const Span& a, const Span& b) { return a.start < b.start; });
    std::vector<Span> merged;
    for (const auto& sp : spans) {
        if (!merged.empty() && sp.start <= merged.back().end) {
            merged.back().end = (std::max)(merged.back().end, sp.end);
        } else {
            merged.push_back(sp);
        }
    }

    const Index max_gap = static_cast<Index>(std::llround((std::max)(0.0, config.max_gap_ms) * sr / 1000.0));
    const Index pad = static_cast<Index>(std::llround((std::max)(0.0, config.pad_ms) * sr / 1000.0));
    const int order = default_order(sample_rate);
    const Index base_ctx = static_cast<Index>(std::llround((std::max)(0.0, config.context_ms) * sr / 1000.0));

    // Padded spans of every click (repairable or not) are corrupt context for
    // their neighbours.
    std::vector<Span> padded;
    padded.reserve(merged.size());
    for (const auto& sp : merged) {
        padded.push_back({(std::max)(Index{0}, sp.start - pad), (std::min)(n, sp.end + pad)});
    }

    std::vector<Span> others;
    for (std::size_t k = 0; k < merged.size(); ++k) {
        if (merged[k].end - merged[k].start > max_gap) {
            ++result.skipped;
            continue;
        }
        const Index s = padded[k].start;
        const Index e = padded[k].end;
        const Index ctx = (std::max)({base_ctx, Index{3} * order, e - s});
        others.clear();
        for (std::size_t o = 0; o < padded.size(); ++o) {
            if (o != k && padded[o].end > s - ctx && padded[o].start < e + ctx) {
                // Already repaired neighbours to the left are now clean context.
                const bool repaired_before = o < k && merged[o].end - merged[o].start <= max_gap;
                if (!repaired_before) {
                    others.push_back(padded[o]);
                }
            }
        }
        if (!repair_span(result.samples, s, e, ctx, order, others)) {
            fallback_fill(result.samples, s, e);
        }
        ++result.repaired;
    }
    return result;
}

ClipAnalysis detect_clipping(const std::vector<float>& samples, int sample_rate, int min_run,
                             double level_fraction) {
    ClipAnalysis analysis;
    if (samples.empty() || sample_rate <= 0) {
        return analysis;
    }
    const RunDetection det = find_clip_runs(samples, min_run, level_fraction);
    analysis.clip_level = det.clip_level;
    const double sr = static_cast<double>(sample_rate);
    const Index merge_gap = static_cast<Index>(std::llround(kRegionMergeSec * sr));
    Index clipped = 0;
    Index cur_s = -1;
    Index cur_e = -1;
    for (const auto& r : det.runs) {
        clipped += r.end - r.start;
        if (cur_s >= 0 && r.start - cur_e <= merge_gap) {
            cur_e = (std::max)(cur_e, r.end);
            continue;
        }
        if (cur_s >= 0) {
            analysis.regions.push_back({cur_s / sr, cur_e / sr});
        }
        cur_s = r.start;
        cur_e = r.end;
    }
    if (cur_s >= 0) {
        analysis.regions.push_back({cur_s / sr, cur_e / sr});
    }
    analysis.clipped_percent = 100.0 * static_cast<double>(clipped) / static_cast<double>(samples.size());
    return analysis;
}

namespace {

// Repairs clipped runs of one channel in place; peaks may exceed +-1 after.
int declip_in_place(std::vector<float>& out, int sample_rate, const DeclipConfig& config) {
    int regions_repaired = 0;
    const Index n = static_cast<Index>(out.size());
    const double sr = static_cast<double>(sample_rate);

    const RunDetection det = find_clip_runs(out, config.min_run, config.level_fraction);
    const Index max_run = static_cast<Index>(std::llround((std::max)(0.0, config.max_run_ms) * sr / 1000.0));
    std::vector<ClipRun> runs;
    for (const auto& r : det.runs) {
        if (r.end - r.start <= max_run) {
            runs.push_back(r);
        }
    }

    // Clipped runs are short and their context is interleaved with other runs, so
    // a lower order suffices and keeps the many joint solves cheap.
    const int order = (std::min)(default_order(sample_rate), kDeclipMaxOrder);
    const Index ctx = (std::max)(static_cast<Index>(std::llround(0.010 * sr)), Index{3} * order);
    // Caps the extent of one jointly solved block so the solve stays local even
    // when a long passage is clipped on every cycle.
    const Index block_cap = (std::max)(static_cast<Index>(std::llround(0.050 * sr)), Index{4} * ctx);
    const double clip_peak = det.clip_level;

    std::size_t i = 0;
    while (i < runs.size()) {
        const Index block_start = runs[i].start;
        Index block_end = runs[i].end;
        std::size_t j = i;
        while (j + 1 < runs.size() && runs[j + 1].start - block_end < ctx &&
               runs[j + 1].end - block_start <= block_cap) {
            ++j;
            block_end = (std::max)(block_end, runs[j].end);
        }
        const Index w0 = (std::max)(Index{0}, block_start - ctx);
        const Index w1 = (std::min)(n, block_end + ctx);
        const std::size_t len = static_cast<std::size_t>(w1 - w0);
        std::vector<double> w(len);
        std::vector<std::uint8_t> unknown(len, 0);
        std::vector<double> level(len, 0.0);
        for (std::size_t k = 0; k < len; ++k) {
            w[k] = out[static_cast<std::size_t>(w0) + k];
        }
        // Runs of this block, plus not-yet-repaired runs in the right context.
        for (std::size_t k = i; k < runs.size() && runs[k].start < w1; ++k) {
            for (Index t = runs[k].start; t < (std::min)(runs[k].end, w1); ++t) {
                unknown[static_cast<std::size_t>(t - w0)] = 1;
                level[static_cast<std::size_t>(t - w0)] = runs[k].level;
            }
        }
        if (constrained_fill(w, unknown, level, order, clip_peak)) {
            for (std::size_t k = i; k <= j; ++k) {
                for (Index t = runs[k].start; t < runs[k].end; ++t) {
                    out[static_cast<std::size_t>(t)] = static_cast<float>(w[static_cast<std::size_t>(t - w0)]);
                }
            }
            regions_repaired += static_cast<int>(j - i + 1);
        }
        i = j + 1;
    }
    return regions_repaired;
}

}  // namespace

DeclipResult declip(const std::vector<float>& samples, int sample_rate, const DeclipConfig& config) {
    std::vector<std::vector<float>> channels{samples};
    DeclipResult result = declip_channels(channels, sample_rate, config);
    result.samples = std::move(channels.front());
    return result;
}

DeclipResult declip_channels(std::vector<std::vector<float>>& channels, int sample_rate,
                             const DeclipConfig& config) {
    DeclipResult result;
    if (channels.empty() || channels.front().empty() || sample_rate <= 0) {
        return result;
    }
    float peak = 0.0f;
    for (auto& out : channels) {
        result.regions_repaired += declip_in_place(out, sample_rate, config);
        for (const float v : out) {
            peak = (std::max)(peak, std::fabs(v));
        }
    }
    if (peak > 1.0f) {
        if (config.apply_headroom) {
            const double gain = 0.98 / static_cast<double>(peak);
            for (auto& out : channels) {
                for (auto& v : out) {
                    v = static_cast<float>(v * gain);
                }
            }
            result.headroom_gain_db = 20.0 * std::log10(gain);
        } else {
            for (auto& out : channels) {
                for (auto& v : out) {
                    v = std::clamp(v, -1.0f, 1.0f);
                }
            }
        }
    }
    return result;
}

}  // namespace audio_core
