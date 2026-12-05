#include "WavePeaks.hpp"

#include <algorithm>
#include <cmath>

std::shared_ptr<const WavePeaks> WavePeaks::build(std::shared_ptr<const std::vector<float>> samples,
                                                  int sample_rate) {
    auto p = std::make_shared<WavePeaks>();
    p->samples_ = std::move(samples);
    p->sample_rate_ = sample_rate;
    if (!p->samples_ || p->samples_->empty() || sample_rate <= 0) {
        return p;
    }
    const auto& s = *p->samples_;
    // Level 0 from the samples, each further level 16x coarser from the last.
    Level base;
    base.bin = 64;
    const std::size_t n0 = (s.size() + base.bin - 1) / base.bin;
    base.mn.resize(n0);
    base.mx.resize(n0);
    for (std::size_t i = 0; i < n0; ++i) {
        const std::size_t a = i * base.bin;
        const std::size_t b = std::min(s.size(), a + base.bin);
        float lo = s[a], hi = s[a];
        for (std::size_t k = a + 1; k < b; ++k) {
            lo = std::min(lo, s[k]);
            hi = std::max(hi, s[k]);
        }
        base.mn[i] = lo;
        base.mx[i] = hi;
    }
    p->levels_.push_back(std::move(base));
    while (p->levels_.back().mn.size() > 256) {
        const Level& prev = p->levels_.back();
        Level next;
        next.bin = prev.bin * 16;
        const std::size_t n = (prev.mn.size() + 15) / 16;
        next.mn.resize(n);
        next.mx.resize(n);
        for (std::size_t i = 0; i < n; ++i) {
            const std::size_t a = i * 16;
            const std::size_t b = std::min(prev.mn.size(), a + 16);
            float lo = prev.mn[a], hi = prev.mx[a];
            for (std::size_t k = a + 1; k < b; ++k) {
                lo = std::min(lo, prev.mn[k]);
                hi = std::max(hi, prev.mx[k]);
            }
            next.mn[i] = lo;
            next.mx[i] = hi;
        }
        p->levels_.push_back(std::move(next));
    }
    return p;
}

double WavePeaks::duration() const {
    return samples_ && sample_rate_ > 0 ? static_cast<double>(samples_->size()) / sample_rate_ : 0.0;
}

void WavePeaks::columns(double t0, double t1, int cols, std::vector<float>& mn, std::vector<float>& mx,
                        double offset, double rate) const {
    mn.assign(static_cast<std::size_t>(std::max(0, cols)), 0.0f);
    mx.assign(static_cast<std::size_t>(std::max(0, cols)), 0.0f);
    if (!samples_ || samples_->empty() || cols <= 0 || t1 <= t0) {
        return;
    }
    const auto& s = *samples_;
    const double total = static_cast<double>(s.size());
    const double per_col = (t1 - t0) / cols * rate * sample_rate_;
    // Coarsest level whose bins still fit inside one column.
    const Level* level = nullptr;
    for (const auto& l : levels_) {
        if (static_cast<double>(l.bin) <= per_col) {
            level = &l;
        }
    }
    for (int c = 0; c < cols; ++c) {
        double a = (offset + rate * (t0 + (t1 - t0) * c / cols)) * sample_rate_;
        double b = (offset + rate * (t0 + (t1 - t0) * (c + 1) / cols)) * sample_rate_;
        if (b <= 0.0 || a >= total) {
            continue;
        }
        a = std::max(0.0, a);
        b = std::min(total, std::max(b, a + 1.0));
        float lo = 0.0f, hi = 0.0f;
        bool first = true;
        if (level) {
            const std::size_t i0 = static_cast<std::size_t>(a) / level->bin;
            const std::size_t i1 = std::min(level->mn.size(), (static_cast<std::size_t>(b) + level->bin - 1) / level->bin);
            for (std::size_t i = i0; i < i1; ++i) {
                if (first) {
                    lo = level->mn[i];
                    hi = level->mx[i];
                    first = false;
                } else {
                    lo = std::min(lo, level->mn[i]);
                    hi = std::max(hi, level->mx[i]);
                }
            }
        } else {
            const std::size_t i0 = static_cast<std::size_t>(a);
            const std::size_t i1 = std::min(s.size(), static_cast<std::size_t>(std::ceil(b)));
            for (std::size_t i = i0; i < i1; ++i) {
                if (first) {
                    lo = hi = s[i];
                    first = false;
                } else {
                    lo = std::min(lo, s[i]);
                    hi = std::max(hi, s[i]);
                }
            }
        }
        mn[static_cast<std::size_t>(c)] = lo;
        mx[static_cast<std::size_t>(c)] = hi;
    }
}

void WavePeaks::draw(ImDrawList* dl, double t0, double t1, float x0, float x1, float y_top, float y_bottom,
                     ImU32 color, float gain, double offset, double rate) const {
    const int cols = std::max(1, static_cast<int>(x1 - x0));
    std::vector<float> mn, mx;
    columns(t0, t1, cols, mn, mx, offset, rate);
    const float mid = (y_top + y_bottom) * 0.5f;
    const float half = (y_bottom - y_top) * 0.5f;
    for (int c = 0; c < cols; ++c) {
        const float lo = std::clamp(mn[static_cast<std::size_t>(c)] * gain, -1.0f, 1.0f);
        const float hi = std::clamp(mx[static_cast<std::size_t>(c)] * gain, -1.0f, 1.0f);
        if (lo == 0.0f && hi == 0.0f) {
            continue;
        }
        const float ya = mid - hi * half;
        const float yb = std::max(ya + 1.0f, mid - lo * half);
        dl->AddRectFilled(ImVec2(x0 + c, ya), ImVec2(x0 + c + 1.0f, yb), color);
    }
}
