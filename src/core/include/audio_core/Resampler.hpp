#pragma once

#include <vector>

namespace audio_core {

struct ResamplerConfig {
    // Zero crossings of the sinc kernel on each side of the centre. With
    // beta 8.6 (~86 dB stop-band) 32 gives a transition band of ~8% of the
    // lower Nyquist, e.g. 6.7-8.0 kHz when going to 16 kHz.
    int zero_crossings = 32;
    // -6 dB cutoff as a fraction of the lower Nyquist frequency; 0.92 puts the
    // stop-band edge just below Nyquist so nothing aliases.
    double rolloff = 0.92;
    double kaiser_beta = 8.6;
    // Rational ratios with a reduced numerator above this use phase-quantized
    // coefficients (time error < 1/(2*max_phases) sample) instead of exact ones.
    int max_phases = 4096;
};

// Band-limited windowed-sinc (Kaiser) polyphase resampler for mono audio.
// Works for any rate pair; output length is round(n * out_rate / in_rate).
// Signal outside the input is treated as silence.
std::vector<float> resample(const std::vector<float>& input, int in_rate, int out_rate,
                            const ResamplerConfig& config = {});

}  // namespace audio_core
