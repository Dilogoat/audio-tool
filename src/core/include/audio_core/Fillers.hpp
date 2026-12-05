#pragma once

#include "audio_core/Markers.hpp"
#include "audio_core/Transcript.hpp"

#include <string>
#include <vector>

namespace audio_core {

// Disfluency detection on word timings. Produces MarkerType::Filler for
// filler words / phrases / discourse "like" and MarkerType::Repeat for
// repeated words and stutters, so they flow through the normal marker review
// workflow (session accept/reject, exports, --cut fillers,repeats).
struct FillerConfig {
    // Single-word fillers. Matching is case-insensitive, ignores attached
    // punctuation ("Um," "uh...") and collapses letter runs, so "umm",
    // "uhhh" and "hmmm" match "um", "uh" and "hmm".
    std::vector<std::string> filler_words = {"um", "uh", "er", "erm", "ah", "hmm", "mm", "uhm"};

    // Multi-word filler phrases. Only flagged when not grammatically bound:
    // "what kind of", "do you know", "you know that" are skipped unless the
    // phrase is set off by commas ("..., you know, ...").
    bool detect_phrases = true;
    std::vector<std::string> phrases = {"you know", "i mean", "sort of", "kind of"};

    // Discourse "like". Off by default: only flagged when set off on both
    // sides (comma/sentence boundary or a pause >= like_pause_sec) or
    // immediately repeated ("like, like"), never after verbs such as
    // "would/feel/look/sound/seem" ("I'd like", "looks like").
    bool detect_like = false;
    double like_pause_sec = 0.25;

    // Repeated words / stutters: "I I think", "the the", "I think I think".
    // Repeats of up to repeat_max_ngram words separated by gaps no longer
    // than repeat_max_gap_sec. Words in repeat_ignore are emphasis or
    // grammatical when doubled ("very very", "no no", "that that").
    bool detect_repeats = true;
    int repeat_max_ngram = 2;
    double repeat_max_gap_sec = 1.0;
    std::vector<std::string> repeat_ignore = {"that", "had",   "very", "no",  "yeah", "yes", "so",   "really",
                                              "bye",  "ha",    "oh",   "okay", "ok",  "well", "now", "go",
                                              "knock", "there", "many", "much", "far", "long", "more"};

    // Boundary refinement against the audio (refine_filler_bounds): each edge
    // is first padded into the adjacent silence by min(pad_sec, half the gap
    // to the neighbouring word). If the padded edge is still in sound (ASR
    // word times are often 50-300 ms off, and an "ummm" tail is easily
    // missed) it walks outward up to max_extend_sec until the level falls to
    // silence; otherwise it snaps to the quietest point within
    // snap_window_sec. Edges never cross into a neighbouring word.
    double pad_sec = 0.06;
    double snap_window_sec = 0.05;
    double max_extend_sec = 0.3;
    // "Silence" = short-time level at most this far above the recording's
    // noise floor (10th percentile of 10 ms frames), and never above
    // silence_max_dbfs.
    double silence_above_floor_db = 10.0;
    double silence_max_dbfs = -40.0;
    double silence_min_dbfs = -60.0;
    double energy_frame_sec = 0.010;
    // Regions never shrink below this length while snapping.
    double min_region_sec = 0.03;
};

struct FillerHit {
    MarkerType type = MarkerType::Filler;
    // "filler", "phrase", "like" or "repeat".
    std::string kind;
    // Normalized text, e.g. "um", "you know", "the the".
    std::string text;
    double start_sec = 0.0;
    double end_sec = 0.0;
    double score = 0.0;
    // Region bounds may not cross these: end of the previous word / start of
    // the next word (or 0 / +inf at the transcript edges).
    double min_start_sec = 0.0;
    double max_end_sec = 0.0;
};

// Lowercases ASCII and strips leading/trailing punctuation ("Um," -> "um",
// "\"Okay.\"" -> "okay"); inner apostrophes and hyphens are kept.
std::string normalize_word(const std::string& word);

// Finds fillers, phrases, discourse "like" and repeats, in time order.
std::vector<FillerHit> find_fillers(const Transcript& transcript, const FillerConfig& config = {});

// Pads and snaps hit boundaries to low-energy points in `samples` (mono).
void refine_filler_bounds(std::vector<FillerHit>& hits, const std::vector<float>& samples, int sample_rate,
                          const FillerConfig& config = {});

// Hits as markers (label = hit text).
std::vector<Marker> filler_markers(const std::vector<FillerHit>& hits);

// find_fillers + refine_filler_bounds (skipped when samples is empty) + filler_markers.
std::vector<Marker> detect_fillers(const Transcript& transcript, const std::vector<float>& samples,
                                   int sample_rate, const FillerConfig& config = {});

}  // namespace audio_core
