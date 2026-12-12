#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace audio_core {

struct AudioData {
    std::vector<float> samples;
    int sample_rate = 44100;
    // Channel layout of `samples` (load() always returns a mono mixdown).
    int channels = 1;
    // Channel count of the file this was loaded from, before the mixdown.
    int source_channels = 1;
};

// Planar audio: one equally long vector per channel.
struct AudioChannels {
    std::vector<std::vector<float>> channels;
    int sample_rate = 44100;
};

class AudioFile {
public:
    // `max_seconds` > 0 refuses longer recordings (std::runtime_error) without
    // decoding them in full: a small compressed file can hold days of audio.
    static AudioData load(const std::string& path, double max_seconds = 0.0);
    // Keeps mono and stereo files as they are; anything with more channels is
    // mixed down to mono.
    static AudioChannels load_channels(const std::string& path, double max_seconds = 0.0);
    static void save(const std::string& path, const AudioData& data);
    static void save_mono(const std::string& path, const std::vector<float>& samples, int sample_rate);
    static void save_channels(const std::string& path, const std::vector<std::vector<float>>& channels,
                              int sample_rate);
};

}  // namespace audio_core
