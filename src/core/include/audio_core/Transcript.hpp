#pragma once

#include <nlohmann/json.hpp>

#include <string>
#include <utility>
#include <vector>

namespace audio_core {

// Word-level speech-to-text result. Times are seconds in the source audio.
// `text` keeps the recognizer's spelling and attached punctuation ("Um,").
struct Word {
    std::string text;
    double start_sec = 0.0;
    double end_sec = 0.0;
    float prob = 0.0f;
};

struct Segment {
    double start_sec = 0.0;
    double end_sec = 0.0;
    std::string text;
    std::vector<Word> words;
};

struct Transcript {
    std::string language;
    std::vector<Segment> segments;
};

constexpr int kTranscriptVersion = 1;

// One decoder token as produced by an ASR engine (whisper emits sub-word BPE
// pieces; a leading space marks the start of a new word).
struct TokenPiece {
    std::string text;
    double start_sec = 0.0;
    double end_sec = 0.0;
    float prob = 0.0f;
    // Control tokens ([_BEG_], timestamps, <|endoftext|>) are skipped.
    bool special = false;
};

// Merges sub-word tokens into words: a piece starting with whitespace opens a
// new word, anything else (", " "'t" "ing", split UTF-8 bytes) is appended to
// the current one. Punctuation-only pieces never start a word. Word time spans
// the first..last piece; prob is the lowest piece probability. Times are made
// monotonic (no word starts before the previous one ends).
std::vector<Word> merge_tokens_to_words(const std::vector<TokenPiece>& pieces);

// Total number of words across all segments.
std::size_t word_count(const Transcript& transcript);

// JSON (<name>.transcript.json).
nlohmann::json transcript_to_json(const Transcript& transcript);
Transcript transcript_from_json(const nlohmann::json& root);
void save_transcript_json(const std::string& path, const Transcript& transcript);
Transcript load_transcript_json(const std::string& path);

// Caption layout limits (defaults follow common broadcast/Netflix-style rules).
struct CaptionConfig {
    int max_chars_per_line = 42;
    int max_lines = 2;
    double max_cue_sec = 7.0;
    // A silence at least this long between words always starts a new cue.
    double max_gap_sec = 1.5;
    // Shortest cue duration; short cues are extended into following silence.
    double min_cue_sec = 0.7;
};

struct Cue {
    double start_sec = 0.0;
    double end_sec = 0.0;
    std::vector<std::string> lines;
};

// Splits the transcript into caption cues on word timings. Cues never cross a
// segment boundary (whisper segments roughly follow sentences); a cue closes
// when the next word would overflow the line/line-count limit or the cue
// duration, after a sentence end once the cue is half full, or at a long gap.
// Lines within a cue are balanced. Segments without word timings are split
// with times interpolated across the segment.
std::vector<Cue> build_cues(const Transcript& transcript, const CaptionConfig& config = {});

// "HH:MM:SS,mmm" (SRT) / "HH:MM:SS.mmm" (WebVTT), rounded once to whole ms.
std::string format_caption_time(double sec, char ms_separator);

std::string format_srt(const std::vector<Cue>& cues);
std::string format_vtt(const std::vector<Cue>& cues);
// One segment per line, text trimmed.
std::string format_plain_text(const Transcript& transcript);

// The transcript of an edited recording: words whose middle falls in a removed
// region (seconds of the original, sorted, not overlapping) are dropped, later
// times move earlier by the removed time before them, and segments are rebuilt
// from their remaining words (empty ones are dropped).
Transcript remap_transcript(const Transcript& transcript, const std::vector<std::pair<double, double>>& removed);

void save_srt(const std::string& path, const Transcript& transcript, const CaptionConfig& config = {});
void save_vtt(const std::string& path, const Transcript& transcript, const CaptionConfig& config = {});
void save_plain_text(const std::string& path, const Transcript& transcript);

}  // namespace audio_core
