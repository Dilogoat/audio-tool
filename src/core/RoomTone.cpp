#include "audio_core/RoomTone.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace audio_core {

namespace {

constexpr double kEdgeTrimSec = 0.05;
constexpr double kMinToneSec = 0.05;
constexpr double kScanBlockSec = 0.010;   // auto-search level blocks
constexpr double kClickBlockSec = 0.005;  // transient scan blocks
constexpr int kClickGuardBlocks = 2;
constexpr double kSilenceMeanSquare = 1e-12;
// A block is a transient if its peak exceeds this multiple of the stretch's
// median block RMS (~18 dB crest; Gaussian noise peaks rarely pass 5x) ...
constexpr double kPeakFactor = 8.0;
// ... or if its RMS is more than 6 dB above the median block RMS.
constexpr double kRmsFactor = 2.0;

struct Span {
    std::size_t begin = 0;
    std::size_t end = 0;
    std::size_t size() const { return end - begin; }
};

inline double finite_or_zero(float v) {
    return std::isfinite(v) ? static_cast<double>(v) : 0.0;
}

double mean_square(const std::vector<float>& x, std::size_t begin, std::size_t end) {
    if (end <= begin) {
        return 0.0;
    }
    double sum = 0.0;
    for (std::size_t i = begin; i < end; ++i) {
        const double v = finite_or_zero(x[i]);
        sum += v * v;
    }
    return sum / static_cast<double>(end - begin);
}

double median_of(std::vector<double> v) {
    if (v.empty()) {
        return 0.0;
    }
    const auto mid = v.begin() + static_cast<std::ptrdiff_t>(v.size() / 2);
    std::nth_element(v.begin(), mid, v.end());
    return *mid;
}

Span trim_edges(std::size_t begin, std::size_t end, std::size_t trim) {
    if (end <= begin || end - begin <= 2 * trim) {
        return {};
    }
    return {begin + trim, end - trim};
}

// Splits `span` into pieces free of clicks / transients.
void split_clean(const std::vector<float>& x, Span span, std::size_t block, std::size_t min_len,
                 std::vector<Span>& out) {
    if (block == 0 || span.size() < min_len) {
        return;
    }
    const std::size_t blocks = span.size() / block;
    if (blocks == 0) {
        return;
    }
    std::vector<double> rms(blocks);
    std::vector<double> peak(blocks);
    for (std::size_t b = 0; b < blocks; ++b) {
        const std::size_t a = span.begin + b * block;
        double sum = 0.0;
        double pk = 0.0;
        for (std::size_t i = a; i < a + block; ++i) {
            const double v = finite_or_zero(x[i]);
            sum += v * v;
            pk = std::max(pk, std::abs(v));
        }
        rms[b] = std::sqrt(sum / static_cast<double>(block));
        peak[b] = pk;
    }
    const double med = median_of(rms);
    if (!(med * med > kSilenceMeanSquare)) {
        return;  // digital silence is not room tone
    }
    std::vector<char> bad(blocks, 0);
    for (std::size_t b = 0; b < blocks; ++b) {
        if (peak[b] > kPeakFactor * med || rms[b] > kRmsFactor * med) {
            const std::size_t lo = b >= kClickGuardBlocks ? b - kClickGuardBlocks : 0;
            const std::size_t hi = std::min(blocks, b + kClickGuardBlocks + 1);
            std::fill(bad.begin() + static_cast<std::ptrdiff_t>(lo), bad.begin() + static_cast<std::ptrdiff_t>(hi), 1);
        }
    }
    std::size_t b = 0;
    while (b < blocks) {
        if (bad[b]) {
            ++b;
            continue;
        }
        std::size_t e = b;
        while (e < blocks && !bad[e]) {
            ++e;
        }
        const Span piece{span.begin + b * block, span.begin + e * block};
        if (piece.size() >= min_len) {
            out.push_back(piece);
        }
        b = e;
    }
}

std::vector<Span> spans_from_markers(const std::vector<float>& x, int sample_rate,
                                     const std::vector<Marker>& regions, std::size_t trim) {
    std::vector<Span> spans;
    const double len = static_cast<double>(x.size());
    for (const auto& m : regions) {
        if (!std::isfinite(m.start_sec) || !std::isfinite(m.end_sec)) {
            continue;
        }
        const auto a = static_cast<std::size_t>(std::ceil(std::clamp(m.start_sec * sample_rate, 0.0, len)));
        const auto b = static_cast<std::size_t>(std::floor(std::clamp(m.end_sec * sample_rate, 0.0, len)));
        const Span s = trim_edges(a, b, trim);
        if (s.size() > 0) {
            spans.push_back(s);
        }
    }
    return spans;
}

// Runs of 10 ms blocks within 6 dB of the 10th-percentile non-silent level.
std::vector<Span> spans_auto(const std::vector<float>& x, int sample_rate, std::size_t trim) {
    std::vector<Span> spans;
    const auto block = std::max<std::size_t>(1, static_cast<std::size_t>(kScanBlockSec * sample_rate));
    const std::size_t blocks = x.size() / block;
    if (blocks == 0) {
        return spans;
    }
    std::vector<float> level(blocks);
    std::vector<double> candidates;
    for (std::size_t b = 0; b < blocks; ++b) {
        level[b] = static_cast<float>(mean_square(x, b * block, (b + 1) * block));
        if (level[b] > kSilenceMeanSquare) {
            candidates.push_back(level[b]);
        }
    }
    if (candidates.empty()) {
        return spans;
    }
    const auto k = candidates.size() / 10;
    std::nth_element(candidates.begin(), candidates.begin() + static_cast<std::ptrdiff_t>(k), candidates.end());
    const double threshold = candidates[k] * 4.0;  // +6 dB in power
    std::size_t b = 0;
    while (b < blocks) {
        const auto quiet = [&](std::size_t i) { return level[i] > kSilenceMeanSquare && level[i] <= threshold; };
        if (!quiet(b)) {
            ++b;
            continue;
        }
        std::size_t e = b;
        while (e < blocks && quiet(e)) {
            ++e;
        }
        const Span s = trim_edges(b * block, e * block, trim);
        if (s.size() > 0) {
            spans.push_back(s);
        }
        b = e;
    }
    return spans;
}

std::vector<Span> clean_pieces(const std::vector<float>& x, const std::vector<Span>& spans, std::size_t click_block,
                               std::size_t min_len) {
    std::vector<Span> pieces;
    for (const auto& s : spans) {
        split_clean(x, s, click_block, min_len, pieces);
    }
    return pieces;
}

// SplitMix64: tiny, portable and fully deterministic.
class Rng {
public:
    explicit Rng(std::uint64_t seed) : state_(seed) {}
    std::uint64_t next() {
        std::uint64_t z = (state_ += 0x9E3779B97F4A7C15ull);
        z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
        z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
        return z ^ (z >> 31);
    }
    // Uniform in [0, bound] inclusive.
    std::size_t upto(std::size_t bound) { return static_cast<std::size_t>(next() % (static_cast<std::uint64_t>(bound) + 1)); }

private:
    std::uint64_t state_;
};

}  // namespace

RoomToneSpan locate_room_tone(const std::vector<float>& samples, int sample_rate,
                              const std::vector<Marker>& quiet_regions, double max_sec) {
    if (samples.empty() || sample_rate <= 0 || !(max_sec > 0.0) || !std::isfinite(max_sec)) {
        return {};
    }
    const auto trim = static_cast<std::size_t>(kEdgeTrimSec * sample_rate);
    const auto min_len = std::max<std::size_t>(1, static_cast<std::size_t>(kMinToneSec * sample_rate));
    const auto click_block = std::max<std::size_t>(1, static_cast<std::size_t>(kClickBlockSec * sample_rate));
    const double cap_d = std::min(max_sec * sample_rate, static_cast<double>(samples.size()));
    const auto cap = static_cast<std::size_t>(cap_d);
    if (cap == 0) {
        return {};
    }

    std::vector<Span> pieces;
    if (!quiet_regions.empty()) {
        pieces = clean_pieces(samples, spans_from_markers(samples, sample_rate, quiet_regions, trim), click_block,
                              min_len);
    }
    if (pieces.empty()) {
        pieces = clean_pieces(samples, spans_auto(samples, sample_rate, trim), click_block, min_len);
    }
    if (pieces.empty()) {
        return {};
    }

    // Window each piece to at most `cap` samples, centred.
    std::size_t best_len = 0;
    for (auto& p : pieces) {
        if (p.size() > cap) {
            const std::size_t off = (p.size() - cap) / 2;
            p.begin += off;
            p.end = p.begin + cap;
        }
        best_len = std::max(best_len, p.size());
    }
    // Among pieces at least half as long as the longest, take the quietest.
    const Span* best = nullptr;
    double best_level = 0.0;
    for (const auto& p : pieces) {
        if (p.size() * 2 < best_len) {
            continue;
        }
        const double level = mean_square(samples, p.begin, p.end);
        if (!best || level < best_level) {
            best = &p;
            best_level = level;
        }
    }

    return {best->begin, best->size()};
}

std::vector<float> copy_room_tone(const std::vector<float>& samples, const RoomToneSpan& span) {
    const std::size_t begin = std::min(span.begin, samples.size());
    std::vector<float> tone(std::min(span.length, samples.size() - begin));
    for (std::size_t i = 0; i < tone.size(); ++i) {
        tone[i] = static_cast<float>(finite_or_zero(samples[begin + i]));
    }
    return tone;
}

std::vector<float> extract_room_tone(const std::vector<float>& samples, int sample_rate,
                                     const std::vector<Marker>& quiet_regions, double max_sec) {
    return copy_room_tone(samples, locate_room_tone(samples, sample_rate, quiet_regions, max_sec));
}

std::vector<float> synthesize_room_tone(const std::vector<float>& tone, std::size_t count, std::uint32_t seed) {
    std::vector<float> out(count, 0.0f);
    if (tone.empty() || count == 0) {
        return out;
    }
    const std::size_t source = tone.size();
    const std::size_t seg = std::max(source / 2, std::min<std::size_t>(source, 2));
    const std::size_t fade = std::min<std::size_t>(seg / 3, 4096);
    const std::size_t step = seg - fade;  // >= 1
    const std::size_t max_off = source - seg;
    const double half_pi = 0.5 * std::acos(-1.0);

    Rng rng(seed);
    std::size_t prev_off = 0;
    bool have_prev = false;
    for (std::size_t pos = 0; pos < count; pos += step) {
        std::size_t off = rng.upto(max_off);
        if (have_prev && fade > 0) {
            // Avoid continuing the previous chunk (or nearly so): the overlap
            // would then be correlated and the equal-power fade would bump.
            const std::size_t cont = prev_off + step;
            for (int tries = 0; tries < 8; ++tries) {
                const std::size_t dist = off > cont ? off - cont : cont - off;
                if (dist >= fade) {
                    break;
                }
                off = rng.upto(max_off);
            }
        }
        for (std::size_t i = 0; i < seg && pos + i < count; ++i) {
            const double v = tone[off + i];
            float& dst = out[pos + i];
            if (have_prev && i < fade) {
                const double theta = (static_cast<double>(i) + 0.5) / static_cast<double>(fade) * half_pi;
                dst = static_cast<float>(static_cast<double>(dst) * std::cos(theta) + v * std::sin(theta));
            } else {
                dst = static_cast<float>(v);
            }
        }
        prev_off = off;
        have_prev = true;
    }
    for (float& v : out) {
        if (!std::isfinite(v)) {
            v = 0.0f;
        }
    }
    return out;
}

}  // namespace audio_core
