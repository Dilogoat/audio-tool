// Stands in for Transcriber.cpp in builds without whisper.cpp (AUDIO_TOOL_ASR=OFF).
#include "audio_core/Transcriber.hpp"

#include <stdexcept>

namespace audio_core {

std::string asr_backend_info() { return "none (built without speech-to-text)"; }

Transcript transcribe(const std::vector<float>&, int, const TranscribeConfig&, std::function<void(float)>) {
    throw std::runtime_error("this build has no speech-to-text support");
}

}  // namespace audio_core
