#include "audio_core/Fillers.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <limits>
#include <set>
#include <sstream>

namespace audio_core {

namespace {

constexpr double kInf = std::numeric_limits<double>::infinity();

// Whitespace counts too: raw whisper tokens carry a leading space (" um,").
bool is_ascii_punct(unsigned char c) { return c < 0x80 && !std::isalnum(c); }

// Collapses runs of the same character: "ummm" -> "um", "hmm" -> "hm".
std::string collapse_runs(const std::string& s) {
    std::string out;
    for (const char c : s) {
        if (out.empty() || out.back() != c) {
            out += c;
        }
    }
    return out;
}

// True when the raw word ends with punctuation that sets it off from the
// next word (comma, sentence end, dash, ellipsis).
bool has_break_after(const std::string& raw) {
    std::size_t i = raw.size();
    while (i > 0 && (std::isspace(static_cast<unsigned char>(raw[i - 1])) || raw[i - 1] == '"' || raw[i - 1] == '\'' || raw[i - 1] == ')')) {
        --i;
    }
    if (i == 0) {
        return false;
    }
    const char c = raw[i - 1];
    if (c == ',' || c == '.' || c == '?' || c == '!' || c == ';' || c == ':' || c == '-') {
        return true;
    }
    // U+2026 HORIZONTAL ELLIPSIS (E2 80 A6) and U+2014 EM DASH (E2 80 94).
    return i >= 3 && static_cast<unsigned char>(raw[i - 3]) == 0xE2 && static_cast<unsigned char>(raw[i - 2]) == 0x80 &&
           (static_cast<unsigned char>(raw[i - 1]) == 0xA6 || static_cast<unsigned char>(raw[i - 1]) == 0x94);
}

bool ends_sentence(const std::string& raw) {
    std::size_t i = raw.size();
    while (i > 0 && (std::isspace(static_cast<unsigned char>(raw[i - 1])) || raw[i - 1] == '"' || raw[i - 1] == '\'' || raw[i - 1] == ')')) {
        --i;
    }
    return i > 0 && (raw[i - 1] == '.' || raw[i - 1] == '?' || raw[i - 1] == '!');
}

std::vector<std::string> split_words(const std::string& s) {
    std::vector<std::string> out;
    std::istringstream iss(s);
    std::string w;
    while (iss >> w) {
        const auto n = normalize_word(w);
        if (!n.empty()) {
            out.push_back(n);
        }
    }
    return out;
}

struct Item {
    const Word* word = nullptr;
    std::string norm;
};

// Words that bind a following phrase grammatically ("what kind of", "a sort
// of", "do you know", "if I mean").
const std::set<std::string> kPhraseBlockPrev = {
    "a",     "an",   "the",   "what",  "this",   "that",  "these", "those", "some", "any",
    "every", "which", "no",   "same",  "other",  "another", "do",  "did",   "don't", "didn't",
    "if",    "as",   "would", "could", "can",    "will",  "how",   "whether", "you'll", "to",
    "one",   "my",   "your",  "his",   "her",    "our",   "their", "its",   "all"};
// Words that make "you know X" / "I mean X" a real clause.
const std::set<std::string> kPhraseBlockNext = {"that", "how", "why", "where", "who", "whether",
                                                "him",  "her", "them", "it",   "what", "to", "when"};
// "like" after these is a verb or comparison, never a filler.
const std::set<std::string> kLikeBlockPrev = {
    "would", "i'd",   "you'd",  "we'd",  "they'd", "he'd",  "she'd", "feel",     "feels",   "felt",
    "look",  "looks", "looked", "looking", "sound", "sounds", "sounded", "seem", "seems", "seemed",
    "something", "anything", "nothing", "more", "less", "much", "just", "don't", "didn't", "do",
    "did", "really", "i", "you", "we", "they"};

}  // namespace

std::string normalize_word(const std::string& word) {
    std::size_t b = 0;
    std::size_t e = word.size();
    while (b < e && is_ascii_punct(static_cast<unsigned char>(word[b]))) ++b;
    while (e > b && is_ascii_punct(static_cast<unsigned char>(word[e - 1]))) --e;
    // Also drop a trailing UTF-8 ellipsis / em dash.
    while (e >= b + 3 && static_cast<unsigned char>(word[e - 3]) == 0xE2 &&
           static_cast<unsigned char>(word[e - 2]) == 0x80 &&
           (static_cast<unsigned char>(word[e - 1]) == 0xA6 || static_cast<unsigned char>(word[e - 1]) == 0x94)) {
        e -= 3;
        while (e > b && is_ascii_punct(static_cast<unsigned char>(word[e - 1]))) --e;
    }
    std::string out = word.substr(b, e - b);
    for (auto& c : out) {
        const auto u = static_cast<unsigned char>(c);
        if (u < 0x80) {
            c = static_cast<char>(std::tolower(u));
        }
    }
    // Curly apostrophe (U+2019) -> ASCII so "don’t" matches "don't".
    std::string fixed;
    for (std::size_t i = 0; i < out.size(); ++i) {
        if (i + 2 < out.size() && static_cast<unsigned char>(out[i]) == 0xE2 &&
            static_cast<unsigned char>(out[i + 1]) == 0x80 && static_cast<unsigned char>(out[i + 2]) == 0x99) {
            fixed += '\'';
            i += 2;
        } else {
            fixed += out[i];
        }
    }
    return fixed;
}

std::vector<FillerHit> find_fillers(const Transcript& transcript, const FillerConfig& cfg) {
    std::vector<Item> items;
    for (const auto& seg : transcript.segments) {
        for (const auto& w : seg.words) {
            Item it;
            it.word = &w;
            it.norm = normalize_word(w.text);
            if (!it.norm.empty()) {
                items.push_back(std::move(it));
            }
        }
    }
    const std::size_t n = items.size();

    std::set<std::string> fillers;
    for (const auto& f : cfg.filler_words) {
        const auto norm = normalize_word(f);
        if (!norm.empty()) {
            fillers.insert(collapse_runs(norm));
        }
    }
    std::vector<std::vector<std::string>> phrases;
    if (cfg.detect_phrases) {
        for (const auto& p : cfg.phrases) {
            auto words = split_words(p);
            if (!words.empty()) {
                phrases.push_back(std::move(words));
            }
        }
        // Longest phrase first so "you know what i mean" beats "you know".
        std::stable_sort(phrases.begin(), phrases.end(),
                         [](const auto& a, const auto& b) { return a.size() > b.size(); });
    }
    std::set<std::string> repeat_ignore;
    for (const auto& w : cfg.repeat_ignore) {
        repeat_ignore.insert(normalize_word(w));
    }

    auto start_of = [&](std::size_t i) { return items[i].word->start_sec; };
    auto end_of = [&](std::size_t i) { return items[i].word->end_sec; };
    auto raw_of = [&](std::size_t i) -> const std::string& { return items[i].word->text; };
    auto prob_of = [&](std::size_t first, std::size_t last) {
        float p = 1.0f;
        for (std::size_t k = first; k <= last; ++k) {
            p = (std::min)(p, items[k].word->prob);
        }
        return static_cast<double>((std::max)(0.0f, (std::min)(1.0f, p)));
    };
    auto make_hit = [&](MarkerType type, const char* kind, std::size_t first, std::size_t last,
                        double base_score, std::size_t next_index) {
        FillerHit h;
        h.type = type;
        h.kind = kind;
        for (std::size_t k = first; k <= last; ++k) {
            h.text += (h.text.empty() ? "" : " ") + items[k].norm;
        }
        h.start_sec = start_of(first);
        h.end_sec = (std::max)(end_of(last), h.start_sec);
        h.score = base_score * (0.5 + 0.5 * prob_of(first, last));
        h.min_start_sec = first > 0 ? (std::min)(end_of(first - 1), h.start_sec) : 0.0;
        h.max_end_sec = next_index < n ? (std::max)(start_of(next_index), h.end_sec) : kInf;
        return h;
    };

    std::vector<FillerHit> hits;
    std::vector<bool> flagged(n, false);

    for (std::size_t i = 0; i < n; ++i) {
        // Single-word fillers.
        if (fillers.count(collapse_runs(items[i].norm)) > 0) {
            hits.push_back(make_hit(MarkerType::Filler, "filler", i, i, 0.9, i + 1));
            flagged[i] = true;
            continue;
        }

        // Filler phrases.
        bool matched = false;
        for (const auto& ph : phrases) {
            const std::size_t len = ph.size();
            if (i + len > n) {
                continue;
            }
            bool eq = true;
            for (std::size_t k = 0; k < len && eq; ++k) {
                eq = items[i + k].norm == ph[k];
                // A break inside the phrase ("you, know") means it is not one unit.
                if (eq && k + 1 < len && has_break_after(raw_of(i + k))) {
                    eq = false;
                }
            }
            if (!eq) {
                continue;
            }
            const std::size_t last = i + len - 1;
            const bool comma_before = i == 0 || has_break_after(raw_of(i - 1));
            const bool comma_after = has_break_after(raw_of(last));
            const bool blocked_prev = !comma_before && kPhraseBlockPrev.count(items[i - 1].norm) > 0;
            const bool blocked_next =
                !comma_after && last + 1 < n && kPhraseBlockNext.count(items[last + 1].norm) > 0;
            if (blocked_prev || blocked_next) {
                continue;
            }
            hits.push_back(make_hit(MarkerType::Filler, "phrase", i, last, comma_before && comma_after ? 0.7 : 0.55,
                                    last + 1));
            for (std::size_t k = i; k <= last; ++k) {
                flagged[k] = true;
            }
            i = last;
            matched = true;
            break;
        }
        if (matched) {
            continue;
        }

        // Discourse "like".
        if (cfg.detect_like && items[i].norm == "like") {
            const bool repeated = (i + 1 < n && items[i + 1].norm == "like") || (i > 0 && items[i - 1].norm == "like");
            const bool blocked = i > 0 && kLikeBlockPrev.count(items[i - 1].norm) > 0 && !has_break_after(raw_of(i - 1));
            const bool break_before =
                i == 0 || has_break_after(raw_of(i - 1)) || start_of(i) - end_of(i - 1) >= cfg.like_pause_sec;
            const bool break_after =
                i + 1 >= n || has_break_after(raw_of(i)) || start_of(i + 1) - end_of(i) >= cfg.like_pause_sec;
            if (!blocked && (repeated || (break_before && break_after))) {
                hits.push_back(make_hit(MarkerType::Filler, "like", i, i, 0.5, i + 1));
                flagged[i] = true;
            }
        }
    }

    // Repeats / stutters over words not already flagged as fillers.
    if (cfg.detect_repeats) {
        const std::size_t max_ngram = static_cast<std::size_t>((std::max)(1, cfg.repeat_max_ngram));
        for (std::size_t i = 0; i < n;) {
            bool found = false;
            for (std::size_t len = 1; len <= max_ngram && !found; ++len) {
                auto block_ok = [&](std::size_t at) {
                    if (at + len > n) return false;
                    for (std::size_t k = at; k < at + len; ++k) {
                        if (flagged[k]) return false;
                    }
                    return true;
                };
                if (!block_ok(i)) {
                    break;
                }
                if (len == 1 && (repeat_ignore.count(items[i].norm) > 0 || ends_sentence(raw_of(i)))) {
                    continue;  // a longer n-gram may still repeat
                }
                auto same_block = [&](std::size_t a, std::size_t b) {
                    for (std::size_t k = 0; k < len; ++k) {
                        if (items[a + k].norm != items[b + k].norm) return false;
                    }
                    return true;
                };
                std::size_t reps = 1;
                while (block_ok(i + reps * len) && same_block(i, i + reps * len) &&
                       start_of(i + reps * len) - end_of(i + reps * len - 1) <= cfg.repeat_max_gap_sec) {
                    ++reps;
                }
                if (reps < 2) {
                    continue;
                }
                // Mark every copy but the last; the final copy is the one kept.
                const std::size_t kept = i + (reps - 1) * len;
                FillerHit h = make_hit(MarkerType::Repeat, "repeat", i, kept - 1, 0.75, kept);
                // Label with every copy, including the kept one: "the the".
                for (std::size_t k = kept; k < kept + len; ++k) {
                    h.text += " " + items[k].norm;
                }
                hits.push_back(std::move(h));
                i = kept;
                found = true;
            }
            if (!found) {
                ++i;
            }
        }
    }

    std::stable_sort(hits.begin(), hits.end(),
                     [](const FillerHit& a, const FillerHit& b) { return a.start_sec < b.start_sec; });
    return hits;
}

void refine_filler_bounds(std::vector<FillerHit>& hits, const std::vector<float>& samples, int sample_rate,
                          const FillerConfig& cfg) {
    if (samples.empty() || sample_rate <= 0) {
        return;
    }
    const double duration = static_cast<double>(samples.size()) / sample_rate;

    // Prefix sum of squares -> O(1) short-time energy at any instant.
    std::vector<double> prefix(samples.size() + 1, 0.0);
    for (std::size_t i = 0; i < samples.size(); ++i) {
        prefix[i + 1] = prefix[i] + static_cast<double>(samples[i]) * samples[i];
    }
    const long long half_win =
        (std::max)(1LL, static_cast<long long>(cfg.energy_frame_sec * sample_rate * 0.5));
    const long long n = static_cast<long long>(samples.size());
    auto energy_at = [&](double t) {
        const long long c = static_cast<long long>(std::llround(t * sample_rate));
        const long long a = (std::max)(0LL, c - half_win);
        const long long b = (std::min)(n, c + half_win);
        return b > a ? (prefix[static_cast<std::size_t>(b)] - prefix[static_cast<std::size_t>(a)]) / (b - a) : 0.0;
    };
    // Silence threshold (mean square) from the recording's noise floor.
    double silence_ms = 0.0;
    {
        const long long frame = (std::max)(1LL, static_cast<long long>(cfg.energy_frame_sec * sample_rate));
        std::vector<double> frames;
        for (long long a = 0; a + frame <= n; a += frame) {
            frames.push_back((prefix[static_cast<std::size_t>(a + frame)] - prefix[static_cast<std::size_t>(a)]) /
                             frame);
        }
        double floor_ms = 0.0;
        if (!frames.empty()) {
            const auto k = frames.size() / 10;
            std::nth_element(frames.begin(), frames.begin() + static_cast<std::ptrdiff_t>(k), frames.end());
            floor_ms = frames[k];
        }
        auto from_db = [](double db) { return std::pow(10.0, db / 10.0); };
        silence_ms = floor_ms * from_db(cfg.silence_above_floor_db);
        silence_ms = (std::max)(silence_ms, from_db(cfg.silence_min_dbfs));
        silence_ms = (std::min)(silence_ms, from_db(cfg.silence_max_dbfs));
    }
    // First silent instant walking from `from` towards `limit` (either
    // direction); NaN when none is found.
    auto walk_to_silence = [&](double from, double limit) {
        const double step = from <= limit ? 0.001 : -0.001;
        for (double t = from; step > 0 ? t <= limit + 1e-12 : t >= limit - 1e-12; t += step) {
            if (energy_at(t) <= silence_ms) {
                return t;
            }
        }
        return std::numeric_limits<double>::quiet_NaN();
    };

    // Quietest instant in [lo, hi]; among near-minimal candidates the one
    // closest to `target` wins so flat silence does not drag edges around.
    auto snap = [&](double target, double lo, double hi) {
        if (hi <= lo) {
            return (std::max)(lo, (std::min)(target, hi));
        }
        const double step = 0.001;
        double emin = kInf;
        for (double t = lo; t <= hi + 1e-12; t += step) {
            emin = (std::min)(emin, energy_at(t));
        }
        const double accept = emin * 1.5 + 1e-12;
        double best = target;
        double best_dist = kInf;
        for (double t = lo; t <= hi + 1e-12; t += step) {
            if (energy_at(t) <= accept && std::fabs(t - target) < best_dist) {
                best_dist = std::fabs(t - target);
                best = t;
            }
        }
        return best;
    };

    const double w = (std::max)(0.0, cfg.snap_window_sec);
    const double min_len = (std::max)(0.001, cfg.min_region_sec);
    for (auto& h : hits) {
        const double lo = (std::max)(0.0, (std::min)(h.min_start_sec, h.start_sec));
        const double hi = (std::min)(duration, (std::max)(h.max_end_sec, h.end_sec));
        double start = (std::max)(0.0, (std::min)(h.start_sec, duration));
        double end = (std::max)(start, (std::min)(h.end_sec, duration));

        // Pad into the neighbouring silence, keeping at least half of each gap.
        const double s_pad = start - (std::min)(cfg.pad_sec, (start - lo) * 0.5);
        const double e_pad = end + (std::min)(cfg.pad_sec, (hi - end) * 0.5);

        double new_start = std::numeric_limits<double>::quiet_NaN();
        if (energy_at(s_pad) > silence_ms) {
            new_start = walk_to_silence(s_pad, (std::max)(lo, s_pad - cfg.max_extend_sec));
        }
        if (std::isnan(new_start)) {
            new_start =
                snap(s_pad, (std::max)(lo, s_pad - w), (std::max)(lo, (std::min)(s_pad + w, end - min_len)));
        }
        double new_end = std::numeric_limits<double>::quiet_NaN();
        if (energy_at(e_pad) > silence_ms) {
            new_end = walk_to_silence(e_pad, (std::min)(hi, e_pad + cfg.max_extend_sec));
        }
        if (std::isnan(new_end)) {
            new_end =
                snap(e_pad, (std::min)(hi, (std::max)(e_pad - w, new_start + min_len)), (std::min)(hi, e_pad + w));
        }
        if (new_end > new_start) {
            h.start_sec = new_start;
            h.end_sec = new_end;
        }
    }
}

std::vector<Marker> filler_markers(const std::vector<FillerHit>& hits) {
    std::vector<Marker> out;
    out.reserve(hits.size());
    for (const auto& h : hits) {
        Marker m;
        m.type = h.type;
        m.start_sec = h.start_sec;
        m.end_sec = h.end_sec;
        m.score = h.score;
        m.label = h.text;
        out.push_back(std::move(m));
    }
    return out;
}

std::vector<Marker> detect_fillers(const Transcript& transcript, const std::vector<float>& samples,
                                   int sample_rate, const FillerConfig& config) {
    auto hits = find_fillers(transcript, config);
    refine_filler_bounds(hits, samples, sample_rate, config);
    return filler_markers(hits);
}

}  // namespace audio_core
