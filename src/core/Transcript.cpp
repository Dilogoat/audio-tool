#include "audio_core/Transcript.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <stdexcept>

namespace audio_core {

namespace {

bool is_space(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; }

std::string trim(const std::string& s) {
    std::size_t b = 0;
    std::size_t e = s.size();
    while (b < e && is_space(s[b])) ++b;
    while (e > b && is_space(s[e - 1])) --e;
    return s.substr(b, e - b);
}

// True when every byte is ASCII punctuation/symbol (no letters, digits or
// non-ASCII bytes). Such pieces attach to the previous word.
bool is_punct_only(const std::string& s) {
    if (s.empty()) {
        return false;
    }
    for (const char ch : s) {
        const auto c = static_cast<unsigned char>(ch);
        if (c >= 0x80 || std::isalnum(c) || is_space(ch)) {
            return false;
        }
    }
    return true;
}

bool ends_sentence(const std::string& word) {
    if (word.empty()) {
        return false;
    }
    std::size_t i = word.size();
    // Look through closing quotes/brackets: `done."` ends a sentence.
    while (i > 0 && (word[i - 1] == '"' || word[i - 1] == '\'' || word[i - 1] == ')')) {
        --i;
    }
    return i > 0 && (word[i - 1] == '.' || word[i - 1] == '?' || word[i - 1] == '!');
}

void write_text_file(const std::string& path, const std::string& body, const char* what) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) {
        throw std::runtime_error(std::string("Failed to write ") + what + ": " + path);
    }
    out << body;
    if (!out) {
        throw std::runtime_error(std::string("Failed while writing ") + what + ": " + path);
    }
}

// Words of a segment; synthesized from its text (times spread by character
// count) when the engine gave no word timings.
std::vector<Word> segment_words(const Segment& seg) {
    if (!seg.words.empty()) {
        return seg.words;
    }
    std::vector<Word> words;
    std::istringstream iss(seg.text);
    std::string tok;
    std::size_t total_chars = 0;
    while (iss >> tok) {
        words.push_back({tok, 0.0, 0.0, 0.0f});
        total_chars += tok.size();
    }
    const double dur = (std::max)(0.0, seg.end_sec - seg.start_sec);
    double t = seg.start_sec;
    for (auto& w : words) {
        const double share = total_chars > 0 ? dur * static_cast<double>(w.text.size()) / total_chars : 0.0;
        w.start_sec = t;
        w.end_sec = t + share;
        t += share;
    }
    return words;
}

std::size_t utf8_length(const std::string& s) {
    std::size_t n = 0;
    for (const char ch : s) {
        if ((static_cast<unsigned char>(ch) & 0xC0) != 0x80) {
            ++n;
        }
    }
    return n;
}

// Greedy line layout; returns the lines.
std::vector<std::string> greedy_lines(const std::vector<std::string>& words, int max_chars) {
    std::vector<std::string> lines;
    std::string cur;
    for (const auto& w : words) {
        if (cur.empty()) {
            cur = w;
        } else if (static_cast<int>(utf8_length(cur) + 1 + utf8_length(w)) <= max_chars) {
            cur += ' ';
            cur += w;
        } else {
            lines.push_back(cur);
            cur = w;
        }
    }
    if (!cur.empty()) {
        lines.push_back(cur);
    }
    return lines;
}

std::string join_words(const std::vector<std::string>& words, std::size_t from, std::size_t to) {
    std::string s;
    for (std::size_t i = from; i < to; ++i) {
        if (!s.empty()) s += ' ';
        s += words[i];
    }
    return s;
}

// Lays the words out in the fewest lines, balancing two-line cues so the
// lines are as even as possible (a short orphan second line reads badly).
std::vector<std::string> balanced_lines(const std::vector<std::string>& words, const CaptionConfig& cfg) {
    auto lines = greedy_lines(words, cfg.max_chars_per_line);
    if (lines.size() != 2) {
        return lines;
    }
    std::size_t best_k = 0;
    long best_diff = -1;
    for (std::size_t k = 1; k < words.size(); ++k) {
        const auto l1 = static_cast<long>(utf8_length(join_words(words, 0, k)));
        const auto l2 = static_cast<long>(utf8_length(join_words(words, k, words.size())));
        if (l1 > cfg.max_chars_per_line || l2 > cfg.max_chars_per_line) {
            continue;
        }
        const long diff = std::labs(l1 - l2);
        if (best_diff < 0 || diff < best_diff) {
            best_diff = diff;
            best_k = k;
        }
    }
    if (best_diff < 0) {
        return lines;
    }
    return {join_words(words, 0, best_k), join_words(words, best_k, words.size())};
}

std::string vtt_escape(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (const char c : s) {
        switch (c) {
            case '&':
                out += "&amp;";
                break;
            case '<':
                out += "&lt;";
                break;
            case '>':
                out += "&gt;";
                break;
            default:
                out += c;
        }
    }
    return out;
}

}  // namespace

std::vector<Word> merge_tokens_to_words(const std::vector<TokenPiece>& pieces) {
    std::vector<Word> words;
    bool have_timed_piece = false;  // current word has a non-punctuation piece
    bool pending_break = false;     // a bare-space piece was seen

    for (const auto& piece : pieces) {
        if (piece.special || piece.text.empty()) {
            continue;
        }
        const bool leading_space = is_space(piece.text.front());
        const std::string body = leading_space ? trim(piece.text) : piece.text;
        if (body.empty()) {
            pending_break = pending_break || leading_space;
            continue;
        }
        const bool punct = is_punct_only(body);
        const bool new_word = words.empty() || ((leading_space || pending_break) && !punct);
        pending_break = false;

        if (new_word) {
            Word w;
            w.text = body;
            w.start_sec = piece.start_sec;
            w.end_sec = piece.end_sec;
            w.prob = piece.prob;
            words.push_back(std::move(w));
            have_timed_piece = !punct;
            continue;
        }

        Word& w = words.back();
        w.text += body;
        if (punct) {
            // Punctuation timing is unreliable (often placed in the following
            // silence); it never stretches the word.
            continue;
        }
        if (!have_timed_piece) {
            // The word so far was only punctuation (e.g. an opening quote).
            w.start_sec = piece.start_sec;
            w.end_sec = piece.end_sec;
            w.prob = piece.prob;
            have_timed_piece = true;
            continue;
        }
        w.end_sec = (std::max)(w.end_sec, piece.end_sec);
        w.prob = (std::min)(w.prob, piece.prob);
    }

    // Drop words that are pure punctuation (e.g. a lone "-") and enforce
    // monotonic, non-negative spans.
    std::vector<Word> out;
    out.reserve(words.size());
    double prev_end = 0.0;
    std::string prefix;  // leading punctuation (opening quote) before the first word
    for (auto& w : words) {
        if (is_punct_only(w.text)) {
            if (!out.empty()) {
                out.back().text += w.text;
            } else {
                prefix += w.text;
            }
            continue;
        }
        if (!prefix.empty()) {
            w.text = prefix + w.text;
            prefix.clear();
        }
        w.start_sec = (std::max)({w.start_sec, prev_end, 0.0});
        w.end_sec = (std::max)(w.end_sec, w.start_sec);
        prev_end = w.end_sec;
        out.push_back(std::move(w));
    }
    return out;
}

std::size_t word_count(const Transcript& transcript) {
    std::size_t n = 0;
    for (const auto& seg : transcript.segments) {
        n += seg.words.size();
    }
    return n;
}

nlohmann::json transcript_to_json(const Transcript& transcript) {
    nlohmann::json root;
    root["version"] = kTranscriptVersion;
    root["language"] = transcript.language;
    root["segments"] = nlohmann::json::array();
    for (const auto& seg : transcript.segments) {
        nlohmann::json words = nlohmann::json::array();
        for (const auto& w : seg.words) {
            words.push_back({
                {"text", w.text},
                {"start_sec", w.start_sec},
                {"end_sec", w.end_sec},
                {"prob", w.prob},
            });
        }
        root["segments"].push_back({
            {"start_sec", seg.start_sec},
            {"end_sec", seg.end_sec},
            {"text", seg.text},
            {"words", std::move(words)},
        });
    }
    return root;
}

Transcript transcript_from_json(const nlohmann::json& root) {
    const int version = root.value("version", 0);
    if (version <= 0) {
        throw std::runtime_error("Transcript JSON missing or invalid version field");
    }
    if (version > kTranscriptVersion) {
        throw std::runtime_error("Transcript JSON version " + std::to_string(version) +
                                 " is newer than supported version " + std::to_string(kTranscriptVersion));
    }
    Transcript t;
    t.language = root.value("language", "");
    for (const auto& s : root.at("segments")) {
        Segment seg;
        seg.start_sec = s.at("start_sec").get<double>();
        seg.end_sec = s.at("end_sec").get<double>();
        seg.text = s.value("text", "");
        if (s.contains("words")) {
            for (const auto& w : s.at("words")) {
                Word word;
                word.text = w.at("text").get<std::string>();
                word.start_sec = w.at("start_sec").get<double>();
                word.end_sec = w.at("end_sec").get<double>();
                word.prob = w.value("prob", 0.0f);
                seg.words.push_back(std::move(word));
            }
        }
        t.segments.push_back(std::move(seg));
    }
    return t;
}

void save_transcript_json(const std::string& path, const Transcript& transcript) {
    // Replace (rather than throw on) any invalid UTF-8 a decoder produced.
    write_text_file(path,
                    transcript_to_json(transcript).dump(2, ' ', false, nlohmann::json::error_handler_t::replace),
                    "transcript JSON");
}

Transcript load_transcript_json(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        throw std::runtime_error("Failed to read transcript JSON: " + path);
    }
    return transcript_from_json(nlohmann::json::parse(in));
}

std::vector<Cue> build_cues(const Transcript& transcript, const CaptionConfig& cfg) {
    std::vector<Cue> cues;
    const int capacity = cfg.max_chars_per_line * (std::max)(1, cfg.max_lines);

    for (const auto& seg : transcript.segments) {
        const auto words = segment_words(seg);
        std::vector<std::string> texts;
        double cue_start = 0.0;
        double cue_end = 0.0;

        auto flush = [&]() {
            if (texts.empty()) {
                return;
            }
            Cue c;
            c.start_sec = cue_start;
            c.end_sec = cue_end;
            c.lines = balanced_lines(texts, cfg);
            cues.push_back(std::move(c));
            texts.clear();
        };

        for (const auto& w : words) {
            const std::string text = trim(w.text);
            if (text.empty()) {
                continue;
            }
            if (!texts.empty()) {
                auto candidate = texts;
                candidate.push_back(text);
                const bool too_long = static_cast<int>(greedy_lines(candidate, cfg.max_chars_per_line).size()) >
                                      (std::max)(1, cfg.max_lines);
                const bool too_slow = w.end_sec - cue_start > cfg.max_cue_sec;
                const bool gap = w.start_sec - cue_end > cfg.max_gap_sec;
                if (too_long || too_slow || gap) {
                    flush();
                }
            }
            if (texts.empty()) {
                cue_start = w.start_sec;
            }
            texts.push_back(text);
            cue_end = (std::max)(cue_end, w.end_sec);
            if (ends_sentence(text) &&
                static_cast<int>(utf8_length(join_words(texts, 0, texts.size()))) * 2 >= capacity) {
                flush();
            }
        }
        flush();
    }

    std::stable_sort(cues.begin(), cues.end(),
                     [](const Cue& a, const Cue& b) { return a.start_sec < b.start_sec; });
    for (std::size_t i = 0; i < cues.size(); ++i) {
        Cue& c = cues[i];
        const double next = i + 1 < cues.size() ? cues[i + 1].start_sec : 1e300;
        if (c.end_sec - c.start_sec < cfg.min_cue_sec) {
            c.end_sec = c.start_sec + cfg.min_cue_sec;
        }
        c.end_sec = (std::min)(c.end_sec, next);
        if (c.end_sec <= c.start_sec) {
            c.end_sec = c.start_sec + 0.001;
        }
    }
    return cues;
}

std::string format_caption_time(double sec, char ms_separator) {
    long long total_ms = std::llround((std::max)(0.0, sec) * 1000.0);
    const long long ms = total_ms % 1000;
    total_ms /= 1000;
    const long long s = total_ms % 60;
    total_ms /= 60;
    const long long m = total_ms % 60;
    const long long h = total_ms / 60;
    char buf[48];
    std::snprintf(buf, sizeof(buf), "%02lld:%02lld:%02lld%c%03lld", h, m, s, ms_separator, ms);
    return buf;
}

std::string format_srt(const std::vector<Cue>& cues) {
    std::ostringstream out;
    for (std::size_t i = 0; i < cues.size(); ++i) {
        const auto& c = cues[i];
        out << (i + 1) << '\n'
            << format_caption_time(c.start_sec, ',') << " --> " << format_caption_time(c.end_sec, ',') << '\n';
        for (const auto& line : c.lines) {
            out << line << '\n';
        }
        out << '\n';
    }
    return out.str();
}

std::string format_vtt(const std::vector<Cue>& cues) {
    std::ostringstream out;
    out << "WEBVTT\n\n";
    for (const auto& c : cues) {
        out << format_caption_time(c.start_sec, '.') << " --> " << format_caption_time(c.end_sec, '.') << '\n';
        for (const auto& line : c.lines) {
            out << vtt_escape(line) << '\n';
        }
        out << '\n';
    }
    return out.str();
}

std::string format_plain_text(const Transcript& transcript) {
    std::string out;
    for (const auto& seg : transcript.segments) {
        const std::string t = trim(seg.text);
        if (!t.empty()) {
            out += t;
            out += '\n';
        }
    }
    return out;
}

Transcript remap_transcript(const Transcript& transcript, const std::vector<std::pair<double, double>>& removed) {
    // Removed time before `t`; -1 when `t` is inside a removed region.
    const auto shift = [&](double t, bool* inside) {
        double before = 0.0;
        for (const auto& [a, b] : removed) {
            if (t >= b) {
                before += b - a;
            } else {
                if (inside != nullptr) {
                    *inside = t >= a;
                }
                if (t > a) {
                    return t - before - (t - a);  // clamp into the join
                }
                break;
            }
        }
        return t - before;
    };
    Transcript out;
    out.language = transcript.language;
    for (const auto& seg : transcript.segments) {
        Segment kept;
        for (const auto& w : seg.words) {
            bool inside = false;
            shift(0.5 * (w.start_sec + w.end_sec), &inside);
            if (inside) {
                continue;
            }
            Word moved = w;
            moved.start_sec = shift(w.start_sec, nullptr);
            moved.end_sec = (std::max)(moved.start_sec, shift(w.end_sec, nullptr));
            kept.words.push_back(std::move(moved));
        }
        if (seg.words.empty()) {
            // Segment without word timings: keep it whole unless its middle was cut.
            bool inside = false;
            shift(0.5 * (seg.start_sec + seg.end_sec), &inside);
            if (!inside) {
                Segment moved = seg;
                moved.start_sec = shift(seg.start_sec, nullptr);
                moved.end_sec = (std::max)(moved.start_sec, shift(seg.end_sec, nullptr));
                out.segments.push_back(std::move(moved));
            }
            continue;
        }
        if (kept.words.empty()) {
            continue;
        }
        kept.start_sec = kept.words.front().start_sec;
        kept.end_sec = kept.words.back().end_sec;
        // Whisper words may or may not carry their leading space.
        for (const auto& w : kept.words) {
            const std::string piece = trim(w.text);
            if (!piece.empty()) {
                kept.text += (kept.text.empty() ? "" : " ") + piece;
            }
        }
        out.segments.push_back(std::move(kept));
    }
    return out;
}

void save_srt(const std::string& path, const Transcript& transcript, const CaptionConfig& config) {
    write_text_file(path, format_srt(build_cues(transcript, config)), "SRT captions");
}

void save_vtt(const std::string& path, const Transcript& transcript, const CaptionConfig& config) {
    write_text_file(path, format_vtt(build_cues(transcript, config)), "WebVTT captions");
}

void save_plain_text(const std::string& path, const Transcript& transcript) {
    write_text_file(path, format_plain_text(transcript), "transcript text");
}

}  // namespace audio_core
