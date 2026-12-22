#include "audio_core/AudioFile.hpp"

#include <sndfile.h>

#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>
#include <utility>

namespace audio_core {

namespace {

struct Decoded {
    std::vector<std::vector<float>> channels;
    int sample_rate = 0;
    int source_channels = 1;
};

Decoded decode(const std::string& path, bool keep_stereo, double max_seconds) {
    SF_INFO info{};
    SNDFILE* file = sf_open(path.c_str(), SFM_READ, &info);
    if (!file) {
        throw std::runtime_error(std::string("Failed to open audio file: ") + sf_strerror(nullptr));
    }

    const int source = (std::max)(1, info.channels);
    Decoded out;
    out.sample_rate = info.samplerate;
    out.source_channels = info.channels;
    out.channels.resize(keep_stereo && source == 2 ? 2 : 1);

    // Decode in chunks and de-interleave or mix down as we go, so a long stereo
    // file never needs a full interleaved copy alongside the result. info.frames
    // is only a hint for compressed formats, so read until the decoder stops.
    const sf_count_t max_frames =
        max_seconds > 0.0 ? static_cast<sf_count_t>(max_seconds * info.samplerate) : std::numeric_limits<sf_count_t>::max();
    const auto refuse_if_longer = [&](sf_count_t frames) {
        if (frames > max_frames) {
            sf_close(file);
            throw std::runtime_error("Recording is longer than the limit of " +
                                     std::to_string(std::llround(max_seconds / 60.0)) + " minutes");
        }
    };
    refuse_if_longer(info.frames);
    if (info.frames > 0) {
        for (auto& c : out.channels) {
            c.reserve(static_cast<std::size_t>(info.frames));
        }
    }
    constexpr sf_count_t kChunkFrames = 65536;
    std::vector<float> chunk(static_cast<std::size_t>(kChunkFrames) * source);
    sf_count_t total = 0;
    for (;;) {
        const sf_count_t got = sf_readf_float(file, chunk.data(), kChunkFrames);
        if (got <= 0) {
            break;
        }
        total += got;
        refuse_if_longer(total);
        if (source == 1) {
            out.channels[0].insert(out.channels[0].end(), chunk.begin(), chunk.begin() + got);
            continue;
        }
        if (out.channels.size() == 2) {
            for (sf_count_t i = 0; i < got; ++i) {
                out.channels[0].push_back(chunk[static_cast<std::size_t>(i) * 2]);
                out.channels[1].push_back(chunk[static_cast<std::size_t>(i) * 2 + 1]);
            }
            continue;
        }
        for (sf_count_t i = 0; i < got; ++i) {
            float sum = 0.0f;
            for (int ch = 0; ch < source; ++ch) {
                sum += chunk[static_cast<std::size_t>(i) * source + ch];
            }
            out.channels[0].push_back(sum / static_cast<float>(source));
        }
    }
    const int err = sf_error(file);
    sf_close(file);
    if (err != SF_ERR_NO_ERROR) {
        // Don't hand back silently truncated audio from a corrupt file.
        throw std::runtime_error(std::string("Failed to read audio samples: ") + sf_error_number(err));
    }
    for (auto& c : out.channels) {
        c.shrink_to_fit();
    }
    return out;
}

}  // namespace

AudioData AudioFile::load(const std::string& path, double max_seconds) {
    auto decoded = decode(path, false, max_seconds);
    AudioData data;
    data.samples = std::move(decoded.channels.front());
    data.sample_rate = decoded.sample_rate;
    data.source_channels = decoded.source_channels;
    // Analysis works on a mono mixdown, so `channels` describes the samples
    // actually held here, not the source file.
    data.channels = 1;
    return data;
}

AudioChannels AudioFile::load_channels(const std::string& path, double max_seconds) {
    auto decoded = decode(path, true, max_seconds);
    return {std::move(decoded.channels), decoded.sample_rate};
}

namespace {

void write_wav(const std::string& path, const float* samples, std::size_t count, int channels, int sample_rate) {
    if (channels <= 0 || count % static_cast<std::size_t>(channels) != 0) {
        throw std::runtime_error("Sample count is not a multiple of the channel count");
    }
    SF_INFO info{};
    info.samplerate = sample_rate;
    info.channels = channels;
    info.format = SF_FORMAT_WAV | SF_FORMAT_PCM_16;

    SNDFILE* file = sf_open(path.c_str(), SFM_WRITE, &info);
    if (!file) {
        throw std::runtime_error(std::string("Failed to create audio file: ") + sf_strerror(nullptr));
    }

    // Without this, float samples outside [-1, 1] wrap around when converted to
    // 16-bit PCM instead of clipping.
    sf_command(file, SFC_SET_CLIPPING, nullptr, SF_TRUE);

    const sf_count_t frames = static_cast<sf_count_t>(count / static_cast<std::size_t>(channels));
    const sf_count_t written = sf_writef_float(file, samples, frames);
    sf_close(file);

    if (written != frames) {
        throw std::runtime_error("Failed to write audio samples");
    }
}

}  // namespace

void AudioFile::save(const std::string& path, const AudioData& data) {
    write_wav(path, data.samples.data(), data.samples.size(), data.channels, data.sample_rate);
}

void AudioFile::save_mono(const std::string& path, const std::vector<float>& samples, int sample_rate) {
    // Writes straight from the caller's buffer; copying a long recording into
    // an AudioData first doubled peak memory during export.
    write_wav(path, samples.data(), samples.size(), 1, sample_rate);
}

void AudioFile::save_channels(const std::string& path, const std::vector<std::vector<float>>& channels,
                              int sample_rate) {
    const auto& ch = channels;
    if (ch.empty()) {
        throw std::runtime_error("No channels to write");
    }
    if (ch.size() == 1) {
        write_wav(path, ch[0].data(), ch[0].size(), 1, sample_rate);
        return;
    }
    const std::size_t frames = ch[0].size();
    for (const auto& c : ch) {
        if (c.size() != frames) {
            throw std::runtime_error("Channel lengths differ");
        }
    }
    SF_INFO info{};
    info.samplerate = sample_rate;
    info.channels = static_cast<int>(ch.size());
    info.format = SF_FORMAT_WAV | SF_FORMAT_PCM_16;
    SNDFILE* file = sf_open(path.c_str(), SFM_WRITE, &info);
    if (!file) {
        throw std::runtime_error(std::string("Failed to create audio file: ") + sf_strerror(nullptr));
    }
    sf_command(file, SFC_SET_CLIPPING, nullptr, SF_TRUE);

    constexpr std::size_t kChunkFrames = 65536;
    std::vector<float> chunk;
    bool ok = true;
    for (std::size_t at = 0; ok && at < frames; at += kChunkFrames) {
        const std::size_t n = (std::min)(kChunkFrames, frames - at);
        chunk.resize(n * ch.size());
        for (std::size_t c = 0; c < ch.size(); ++c) {
            for (std::size_t i = 0; i < n; ++i) {
                chunk[i * ch.size() + c] = ch[c][at + i];
            }
        }
        ok = sf_writef_float(file, chunk.data(), static_cast<sf_count_t>(n)) == static_cast<sf_count_t>(n);
    }
    if (sf_close(file) != 0 || !ok) {
        throw std::runtime_error("Failed to write audio samples");
    }
}

}  // namespace audio_core
