#pragma once

#include <string>
#include <vector>

namespace audio_core {

// One chapter mark. Times are seconds from the start of the episode.
struct Chapter {
    double start_sec = 0;
    double end_sec = 0;  // <= 0: until the next chapter starts (or the end of the audio)
    std::string title;   // UTF-8
    std::string url;     // optional link shown by podcast apps
};

// Episode metadata written as an ID3v2.3 tag. All strings are UTF-8; empty
// fields are omitted from the tag.
struct PodcastMetadata {
    std::string title;
    std::string artist;
    std::string album;
    std::string genre = "Podcast";
    std::string year;     // "2026" (only the leading 4-digit year is kept for TYER)
    std::string comment;
    std::string track;    // "12" or "12/40"
    std::string cover_image_path;  // optional JPEG or PNG
    std::vector<Chapter> chapters;
};

struct Mp3Config {
    // Constant bitrate, 32-320 kbps. Snapped to the nearest bitrate the MPEG
    // version for the sample rate allows (MPEG-2 at 16-24 kHz tops out at
    // 160 kbps, MPEG-2.5 at 8-12 kHz at 64 kbps).
    int bitrate_kbps = 96;
};

// Encodes mono `samples` to a CBR MP3 and writes it to `path` with a single
// ID3v2.3 tag (text frames, cover art, CTOC/CHAP chapters) at the front.
// Supported sample rates: 8000, 11025, 12000, 16000, 22050, 24000, 32000,
// 44100, 48000; anything else throws (no resampling is done). The file is
// written to a sibling temp file and renamed into place. Throws
// std::runtime_error on any failure.
void export_mp3(const std::string& path, const std::vector<float>& samples, int sample_rate,
                const PodcastMetadata& meta, const Mp3Config& config = {});

// Same for one (mono) or two (joint stereo) planar channels of equal length.
void export_mp3_channels(const std::string& path, const std::vector<std::vector<float>>& channels, int sample_rate,
                const PodcastMetadata& meta, const Mp3Config& config = {});

// Loads chapters from a Podlove Simple Chapters JSON file (".json") or a plain
// text file (anything else) with lines like "HH:MM:SS(.mmm) Title" or
// "MM:SS Title", optionally ending in "<url>". Blank lines and lines starting
// with '#' are ignored. The result is sorted by start time. Throws
// std::runtime_error (naming the line / entry) on malformed input.
std::vector<Chapter> load_chapters(const std::string& path);

// Writes chapters as "HH:MM:SS.mmm Title <url>" lines, readable by load_chapters.
void save_chapters_txt(const std::string& path, const std::vector<Chapter>& chapters);

}  // namespace audio_core
