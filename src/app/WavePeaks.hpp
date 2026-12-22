#pragma once

#include <imgui.h>

#include <cstddef>
#include <memory>
#include <vector>

// Min/max envelope pyramid for drawing long recordings as a filled waveform
// at any zoom without touching every sample each frame.
class WavePeaks {
public:
    static std::shared_ptr<const WavePeaks> build(std::shared_ptr<const std::vector<float>> samples, int sample_rate);

    int sample_rate() const { return sample_rate_; }
    double duration() const;

    // Min/max per pixel column for display times [t0, t1) mapped to source
    // time tau = offset + rate * t (rate 1, offset 0 = identity).
    void columns(double t0, double t1, int cols, std::vector<float>& mn, std::vector<float>& mx, double offset = 0.0,
                 double rate = 1.0) const;

    // Draws the envelope into [x0, x1] x [y_top, y_bottom] (screen pixels).
    void draw(ImDrawList* dl, double t0, double t1, float x0, float x1, float y_top, float y_bottom, ImU32 color,
              float gain = 1.0f, double offset = 0.0, double rate = 1.0) const;

private:
    struct Level {
        std::size_t bin = 1;
        std::vector<float> mn;
        std::vector<float> mx;
    };
    std::shared_ptr<const std::vector<float>> samples_;
    int sample_rate_ = 0;
    std::vector<Level> levels_;
};
