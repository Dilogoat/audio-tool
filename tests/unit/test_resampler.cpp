#include "catch_common.hpp"

#include "audio_core/Resampler.hpp"

#include <cmath>
#include <vector>

namespace {

constexpr double kTwoPi = 6.283185307179586;

std::vector<float> sine(double freq, double amp, int sr, double seconds) {
    std::vector<float> x(static_cast<std::size_t>(std::llround(sr * seconds)));
    for (std::size_t i = 0; i < x.size(); ++i) {
        x[i] = static_cast<float>(amp * std::sin(kTwoPi * freq * static_cast<double>(i) / sr));
    }
    return x;
}

// Amplitude of the `freq` component over the interior (edges skipped).
double tone_amplitude(const std::vector<float>& y, double freq, int sr) {
    const std::size_t skip = y.size() / 10;
    double a = 0.0;
    double b = 0.0;
    std::size_t n = 0;
    for (std::size_t i = skip; i + skip < y.size(); ++i) {
        const double ph = kTwoPi * freq * static_cast<double>(i) / sr;
        a += y[i] * std::sin(ph);
        b += y[i] * std::cos(ph);
        ++n;
    }
    return 2.0 * std::sqrt(a * a + b * b) / static_cast<double>(n);
}

// Frequency from interpolated rising zero crossings over the interior.
double zero_cross_freq(const std::vector<float>& y, int sr) {
    const std::size_t skip = y.size() / 10;
    double first = -1.0;
    double last = -1.0;
    int count = 0;
    for (std::size_t i = skip + 1; i + skip < y.size(); ++i) {
        if (y[i - 1] < 0.0f && y[i] >= 0.0f) {
            const double t = (static_cast<double>(i) - 1.0 + y[i - 1] / (y[i - 1] - y[i])) / sr;
            if (first < 0.0) first = t;
            last = t;
            ++count;
        }
    }
    return count > 1 ? (count - 1) / (last - first) : 0.0;
}

double interior_rms(const std::vector<float>& y) {
    const std::size_t skip = y.size() / 10;
    double s = 0.0;
    std::size_t n = 0;
    for (std::size_t i = skip; i + skip < y.size(); ++i) {
        s += static_cast<double>(y[i]) * y[i];
        ++n;
    }
    return n ? std::sqrt(s / n) : 0.0;
}

}  // namespace

TEST_CASE("Resampler preserves tone frequency and amplitude down to 16 kHz", "[resampler]") {
    for (const int in_rate : {44100, 48000, 22050}) {
        for (const double freq : {440.0, 997.0, 3000.0, 6000.0}) {
            const auto x = sine(freq, 0.5, in_rate, 2.0);
            const auto y = audio_core::resample(x, in_rate, 16000);
            INFO("in_rate=" << in_rate << " freq=" << freq);
            REQUIRE(y.size() == static_cast<std::size_t>(std::llround(x.size() * 16000.0 / in_rate)));
            REQUIRE(zero_cross_freq(y, 16000) == Approx(freq).epsilon(0.001));
            REQUIRE(tone_amplitude(y, freq, 16000) == Approx(0.5).epsilon(0.01));
        }
    }
}

TEST_CASE("Resampler rejects content above the new Nyquist", "[resampler]") {
    // 12 kHz at 48 kHz would alias to 4 kHz at 16 kHz without filtering.
    const auto x = sine(12000.0, 0.5, 48000, 1.0);
    const auto y = audio_core::resample(x, 48000, 16000);
    REQUIRE(interior_rms(y) < 0.5 / std::sqrt(2.0) * 1e-3);  // > 60 dB down

    // 9 kHz at 44.1 kHz (above 8 kHz) is also suppressed.
    const auto y2 = audio_core::resample(sine(9000.0, 0.5, 44100, 1.0), 44100, 16000);
    REQUIRE(interior_rms(y2) < 0.5 / std::sqrt(2.0) * 1e-3);
}

TEST_CASE("Resampler upsamples and handles odd rate pairs", "[resampler]") {
    const auto x = sine(1000.0, 0.25, 16000, 1.0);
    const auto up = audio_core::resample(x, 16000, 44100);
    REQUIRE(up.size() == 44100);
    REQUIRE(zero_cross_freq(up, 44100) == Approx(1000.0).epsilon(0.001));
    REQUIRE(tone_amplitude(up, 1000.0, 44100) == Approx(0.25).epsilon(0.01));

    // 44100 -> 16001 reduces to a huge rational ratio (phase-quantized path).
    const auto odd = audio_core::resample(sine(1500.0, 0.5, 44100, 1.0), 44100, 16001);
    REQUIRE(odd.size() == 16001);
    REQUIRE(zero_cross_freq(odd, 16001) == Approx(1500.0).epsilon(0.001));
    REQUIRE(tone_amplitude(odd, 1500.0, 16001) == Approx(0.5).epsilon(0.01));
}

TEST_CASE("Resampler edge cases", "[resampler]") {
    const std::vector<float> x = {0.1f, 0.2f, 0.3f};
    REQUIRE(audio_core::resample(x, 16000, 16000) == x);
    REQUIRE(audio_core::resample({}, 44100, 16000).empty());
    REQUIRE_THROWS(audio_core::resample(x, 0, 16000));

    // DC passes at unity gain (away from the zero-padded edges).
    const std::vector<float> dc(48000, 0.3f);
    const auto y = audio_core::resample(dc, 48000, 16000);
    REQUIRE(y.size() == 16000);
    REQUIRE(y[8000] == Approx(0.3f).margin(1e-4));
}
