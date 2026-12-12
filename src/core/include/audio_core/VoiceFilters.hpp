#pragma once

#include <vector>

namespace audio_core {

// Voice repair filters. All functions take mono samples in [-1, 1] at any
// sample rate (8k-192k), return a buffer of the same length, run in O(N) time
// with small fixed extra memory (apart from the output; hum detection holds
// two one-second buffers), and never emit NaN/inf
// (non-finite input samples are treated as 0).

// ---------------------------------------------------------------------------
// Mains hum removal
// ---------------------------------------------------------------------------
struct HumConfig {
    // Search for hum. With fundamental_hz == 0 the 50 Hz and 60 Hz families are
    // compared; with fundamental_hz > 0 only that family is checked.
    bool auto_detect = true;
    // 0 = auto. With auto_detect == false and fundamental_hz > 0 the notches are
    // forced at exactly this frequency (detection still runs, but only to fill
    // hum_detected / hum_level_db). With auto_detect == false and
    // fundamental_hz == 0 nothing is done.
    double fundamental_hz = 0.0;
    // Number of harmonics (including the fundamental) to notch; those at or above
    // 0.48 * sample_rate are skipped.
    int harmonics = 8;
    // Notch Q (constant across harmonics, so higher notches are wider in Hz).
    double q = 30.0;
    // A hum line must stand this far above the neighbouring spectrum
    // (+-3.5..6.5 Hz), averaged in dB over the analysed blocks, at the
    // fundamental, 2nd or 3rd harmonic to count as detected.
    double detect_threshold_db = 10.0;
};

struct HumResult {
    std::vector<float> samples;
    bool hum_detected = false;
    // Refined fundamental (within +-1 Hz of 50/60 or the requested value), 0 if none.
    double fundamental_hz = 0.0;
    // RMS level of the detected hum lines (dBFS, sine of amplitude 1 == -3 dB)
    // measured in the quietest one-second blocks; -200 when nothing was measured.
    double hum_level_db = -200.0;
};

// Detection runs Hann-windowed Goertzel filters (first 6 harmonics) on the
// quietest 25 % of one-second blocks (50 % overlap; at least 4, at most 16
// blocks, i.e. speech pauses where hum is exposed), searches +-1 Hz of drift in
// 0.05 Hz steps, and averages each block's line-to-neighbour ratio in dB. It
// then notches the fundamental and its harmonics with a cascade of RBJ notch
// biquads. Input shorter than 0.5 s is never auto-detected. Not detected and
// not forced -> input returned unchanged with hum_detected == false.
HumResult remove_hum(const std::vector<float>& samples, int sample_rate, const HumConfig& config = {});

// ---------------------------------------------------------------------------
// High-pass + plosive (pop) suppression
// ---------------------------------------------------------------------------
struct PlosiveConfig {
    double highpass_hz = 80.0;   // <= 0 disables the high-pass
    int highpass_order = 2;      // 2 or 4 (Butterworth); >= 3 selects 4
    bool suppress_plosives = true;
    double plosive_band_hz = 150.0;     // low band that is analysed and attenuated
    double plosive_threshold_db = 6.0;  // LF burst must exceed the recent LF baseline by this
    double max_reduction_db = 18.0;
};

struct PlosiveResult {
    std::vector<float> samples;
    int plosives_suppressed = 0;
};

// The high-pass runs first. A plosive is a sudden low-band (< plosive_band_hz)
// burst at least plosive_threshold_db above the slowly tracked LF baseline that
// also dominates the broadband energy (LF >= 50 % of total power). Bursts longer
// than 150 ms are treated as sustained LF content (not plosives) and released.
// During a burst only the low band is attenuated:
//   out = g * x + (1 - g) * HP4(x)
// (HP4 = 4th-order Butterworth high-pass at plosive_band_hz), which is exactly x
// when g == 1. The gain is smoothed in dB (attack 1 ms, release 30 ms) and
// applied with 5 ms look-ahead so the onset of the pop is caught.
PlosiveResult apply_highpass_and_plosive(const std::vector<float>& samples, int sample_rate,
                                         const PlosiveConfig& config = {});

// ---------------------------------------------------------------------------
// De-esser
// ---------------------------------------------------------------------------
struct DeEssConfig {
    double low_hz = 5000.0;
    double high_hz = 9000.0;
    // Trigger when sibilant-band power exceeds the voice-body power (below
    // low_hz / sqrt(2)) by more than this; reduction = excess (capped at
    // max_reduction_db).
    double threshold_db = 6.0;
    double max_reduction_db = 10.0;
    double attack_ms = 1.0;
    double release_ms = 40.0;
};

struct DeEssResult {
    std::vector<float> samples;
    int events = 0;
    double max_reduction_applied_db = 0.0;
};

// Split-band, phase-coherent "dynamic band-cut" de-esser:
//   out = (x - BP(x)) + g * BP(x)
// where BP is the constant-0 dB-peak RBJ band-pass whose -3 dB edges are at
// low/high (designed in the prewarped domain, so it holds near Nyquist too).
// Because x - BP(x) is exactly the matching notch, the two bands sum back to x
// bit-for-bit when g == 1: only the sibilant band is ever reduced, there is no crossover phase smear on non-sibilant speech, and
// nothing changes outside detected events. Detection uses a steeper 4th-order
// Butterworth band (HP4 at low, LP4 at high) compared with the voice body
// (LP4 at low / sqrt(2)), so it is level-independent and ignores vowels and
// broadband hiss. A sibilant band quieter than -70 dBFS never triggers.
// Band edges are clamped to 0.45 * sample_rate (low is moved to high / 1.5 if
// needed); if the resulting low edge is below 1.5 kHz the input is returned
// unchanged.
//
// With a `sidechain` (same length), the gain is derived from it instead of from
// `samples`, so both channels of a stereo file can be reduced by the same amount.
DeEssResult apply_deesser(const std::vector<float>& samples, int sample_rate, const DeEssConfig& config = {},
                          const std::vector<float>* sidechain = nullptr);

}  // namespace audio_core
