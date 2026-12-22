#pragma once

#include "audio_core/Transcript.hpp"

#include <functional>
#include <string>
#include <vector>

// In-process speech-to-text with whisper.cpp. Implemented in the separate
// `audio_asr` library (src/asr/) so that audio_core, and the GUI linking it,
// do not depend on whisper/ggml.

namespace audio_core {

struct TranscribeConfig {
    // ggml whisper model, e.g. ggml-base.en.bin from
    // https://huggingface.co/ggerganov/whisper.cpp
    std::string model_path;
    // ISO code ("en", "de", ...), or "auto" / "" to detect. English-only
    // (*.en) models always transcribe English.
    std::string language = "en";
    int threads = 0;  // 0 = auto (hardware threads, capped at 8)
    bool translate = false;
    // Whisper writes a "clean" transcript (drops uh, stutters) unless the
    // decoder is primed with verbatim text; this prompt is prepended to every
    // 30 s decode window. The common "Umm, let me think like, hmm..." prompt
    // keeps um/hmm; adding "uh" and a stutter ("I I", "the the") also keeps
    // "uh" and repeated words (measured with tiny.en/base.en: 5 fillers + 1
    // repeat found vs 3 + 0). Set empty for whisper's clean transcript.
    std::string initial_prompt = "Umm, so, uh, I I think the the, like, hmm... Okay, here's what I'm, like, thinking.";
    // Word start times from cross-attention DTW alignment (more accurate than
    // whisper's timestamp-token heuristic). Needs a recognised model name
    // (tiny/base/small/medium/large-v1..v3/large-v3-turbo, optional .en);
    // otherwise falls back to token timestamps.
    bool dtw_timestamps = true;
    // 0 = greedy decoding (best_of 5); > 0 = beam search with this width.
    int beam_size = 0;
};

// Transcribes mono `samples` (any rate; resampled to 16 kHz internally).
// `progress` receives 0..1. Throws std::runtime_error if the model file is
// missing or cannot be loaded, or decoding fails.
Transcript transcribe(const std::vector<float>& samples, int sample_rate, const TranscribeConfig& config,
                      std::function<void(float)> progress = {});

// "whisper.cpp <version>" plus the CPU features ggml was built with.
std::string asr_backend_info();

}  // namespace audio_core
