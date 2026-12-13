#include "catch_common.hpp"

#include "audio_core/Transcript.hpp"

#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <tuple>
#include <vector>

using audio_core::Segment;
using audio_core::TokenPiece;
using audio_core::Transcript;
using audio_core::Word;

namespace {

TokenPiece tok(const std::string& text, double t0, double t1, float p = 0.9f) {
    TokenPiece piece;
    piece.text = text;
    piece.start_sec = t0;
    piece.end_sec = t1;
    piece.prob = p;
    return piece;
}

TokenPiece special(const std::string& text, double t) {
    TokenPiece piece = tok(text, t, t);
    piece.special = true;
    return piece;
}

// One segment whose words are given as "text" with consecutive timings.
Segment segment_of(const std::vector<std::string>& words, double start, double word_sec, double gap_sec = 0.0) {
    Segment seg;
    double t = start;
    for (const auto& w : words) {
        seg.words.push_back({w, t, t + word_sec, 0.9f});
        seg.text += (seg.text.empty() ? "" : " ") + w;
        t += word_sec + gap_sec;
    }
    seg.start_sec = start;
    seg.end_sec = seg.words.empty() ? start : seg.words.back().end_sec;
    return seg;
}

std::string read_all(const std::filesystem::path& p) {
    std::ifstream in(p, std::ios::binary);
    std::ostringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

struct TempDir {
    std::filesystem::path path;
    explicit TempDir(const std::string& name) : path(std::filesystem::temp_directory_path() / name) {
        std::filesystem::create_directories(path);
    }
    ~TempDir() {
        std::error_code ec;
        std::filesystem::remove_all(path, ec);
    }
};

std::size_t utf8_len(const std::string& s) {
    std::size_t n = 0;
    for (const char c : s) {
        if ((static_cast<unsigned char>(c) & 0xC0) != 0x80) ++n;
    }
    return n;
}

}  // namespace

TEST_CASE("Sub-word tokens merge into words with punctuation attached", "[transcript][words]") {
    const std::vector<TokenPiece> pieces = {
        special("[_BEG_]", 0.0),
        tok(" Hello", 0.00, 0.40, 0.95f),
        tok(",", 0.40, 0.90, 0.99f),  // punctuation timing never stretches a word
        tok(" wor", 0.50, 0.70, 0.80f),
        tok("ld", 0.70, 0.90, 0.60f),
        tok(".", 0.90, 1.50),
        special("[_TT_75]", 1.5),
        tok(" I", 1.60, 1.70),
        tok(" don", 1.80, 1.95),
        tok("'t", 1.95, 2.05),
        tok(" know", 2.10, 2.40),
        special("<|endoftext|>", 2.4),
    };
    const auto words = audio_core::merge_tokens_to_words(pieces);
    REQUIRE(words.size() == 5);
    CHECK(words[0].text == "Hello,");
    CHECK(words[0].start_sec == Approx(0.0));
    CHECK(words[0].end_sec == Approx(0.40));
    CHECK(words[1].text == "world.");
    CHECK(words[1].start_sec == Approx(0.50));
    CHECK(words[1].end_sec == Approx(0.90));
    CHECK(words[1].prob == Approx(0.60f));  // weakest piece
    CHECK(words[2].text == "I");
    CHECK(words[3].text == "don't");
    CHECK(words[3].end_sec == Approx(2.05));
    CHECK(words[4].text == "know");
}

TEST_CASE("Token merging handles bare spaces, split UTF-8, quotes and overlaps", "[transcript][words]") {
    const std::vector<TokenPiece> pieces = {
        tok("\"", 0.0, 0.0),
        tok("Um", 0.1, 0.3),
        tok(" ", 0.3, 0.3),
        tok("caf", 0.4, 0.5),
        tok("\xC3", 0.5, 0.55),  // 'é' split across two byte tokens
        tok("\xA9", 0.55, 0.6),
        tok(" -", 0.6, 0.6),  // lone dash attaches to the previous word
        tok(" next", 0.5, 0.9),  // starts before the previous word ended
    };
    const auto words = audio_core::merge_tokens_to_words(pieces);
    REQUIRE(words.size() == 3);
    CHECK(words[0].text == "\"Um");
    CHECK(words[0].start_sec == Approx(0.1));
    CHECK(words[1].text == "caf\xC3\xA9-");
    CHECK(words[1].end_sec == Approx(0.6));
    CHECK(words[2].text == "next");
    CHECK(words[2].start_sec == Approx(0.6));  // clamped to stay monotonic
    CHECK(words[2].end_sec == Approx(0.9));
}

TEST_CASE("Transcript JSON round trip", "[transcript][json]") {
    Transcript t;
    t.language = "en";
    t.segments.push_back(segment_of({"Um,", "hello", "caf\xC3\xA9."}, 0.5, 0.3, 0.1));
    Segment no_words;
    no_words.start_sec = 3.0;
    no_words.end_sec = 4.0;
    no_words.text = "No words here.";
    t.segments.push_back(no_words);

    TempDir dir("audio_tool_transcript_json");
    const auto path = (dir.path / "ep.transcript.json").string();
    audio_core::save_transcript_json(path, t);
    const auto back = audio_core::load_transcript_json(path);

    REQUIRE(back.language == "en");
    REQUIRE(back.segments.size() == 2);
    REQUIRE(back.segments[0].words.size() == 3);
    CHECK(back.segments[0].words[2].text == "caf\xC3\xA9.");
    CHECK(back.segments[0].words[1].start_sec == Approx(t.segments[0].words[1].start_sec));
    CHECK(back.segments[0].words[1].end_sec == Approx(t.segments[0].words[1].end_sec));
    CHECK(back.segments[0].words[1].prob == Approx(0.9f));
    CHECK(back.segments[1].text == "No words here.");
    CHECK(back.segments[1].words.empty());
    CHECK(audio_core::word_count(back) == 3);

    // Newer schema versions are rejected loudly.
    auto j = audio_core::transcript_to_json(t);
    j["version"] = audio_core::kTranscriptVersion + 1;
    REQUIRE_THROWS(audio_core::transcript_from_json(j));
}

TEST_CASE("Caption timestamps round once to whole milliseconds", "[transcript][captions]") {
    CHECK(audio_core::format_caption_time(0.0, ',') == "00:00:00,000");
    CHECK(audio_core::format_caption_time(3661.5, ',') == "01:01:01,500");
    CHECK(audio_core::format_caption_time(59.9996, ',') == "00:01:00,000");
    CHECK(audio_core::format_caption_time(7.25, '.') == "00:00:07.250");
    CHECK(audio_core::format_caption_time(-1.0, '.') == "00:00:00.000");
}

TEST_CASE("SRT and WebVTT formatting", "[transcript][captions]") {
    Transcript t;
    t.segments.push_back(segment_of({"Hello", "world."}, 1.0, 0.5));
    t.segments.push_back(segment_of({"Fish", "&", "chips", "<3"}, 3.0, 0.4));

    const auto cues = audio_core::build_cues(t);
    REQUIRE(cues.size() == 2);
    const auto srt = audio_core::format_srt(cues);
    CHECK(srt ==
          "1\n00:00:01,000 --> 00:00:02,000\nHello world.\n\n"
          "2\n00:00:03,000 --> 00:00:04,600\nFish & chips <3\n\n");

    const auto vtt = audio_core::format_vtt(cues);
    CHECK(vtt ==
          "WEBVTT\n\n"
          "00:00:01.000 --> 00:00:02.000\nHello world.\n\n"
          "00:00:03.000 --> 00:00:04.600\nFish &amp; chips &lt;3\n\n");

    TempDir dir("audio_tool_captions");
    audio_core::save_srt((dir.path / "ep.srt").string(), t);
    audio_core::save_vtt((dir.path / "ep.vtt").string(), t);
    audio_core::save_plain_text((dir.path / "ep.txt").string(), t);
    CHECK(read_all(dir.path / "ep.srt") == srt);
    CHECK(read_all(dir.path / "ep.vtt") == vtt);
    CHECK(read_all(dir.path / "ep.txt") == "Hello world.\nFish & chips <3\n");
}

TEST_CASE("Cues respect line length, line count and duration limits", "[transcript][captions]") {
    // 60 words of varying length, 0.25 s each, in one long segment.
    std::vector<std::string> words;
    const char* vocab[] = {"we", "talked", "about", "the", "podcast", "workflow", "and", "editing", "it"};
    for (int i = 0; i < 60; ++i) {
        words.push_back(vocab[i % 9]);
    }
    words.back() += ".";
    Transcript t;
    t.segments.push_back(segment_of(words, 0.0, 0.25, 0.05));

    audio_core::CaptionConfig cfg;
    const auto cues = audio_core::build_cues(t, cfg);
    REQUIRE(cues.size() > 3);
    std::size_t words_seen = 0;
    for (std::size_t i = 0; i < cues.size(); ++i) {
        const auto& c = cues[i];
        INFO("cue " << i);
        REQUIRE(!c.lines.empty());
        REQUIRE(c.lines.size() <= 2);
        for (const auto& line : c.lines) {
            REQUIRE(utf8_len(line) <= 42);
            std::istringstream iss(line);
            std::string w;
            while (iss >> w) ++words_seen;
        }
        REQUIRE(c.end_sec - c.start_sec <= cfg.max_cue_sec + 1e-9);
        REQUIRE(c.end_sec > c.start_sec);
        if (i + 1 < cues.size()) {
            REQUIRE(c.end_sec <= cues[i + 1].start_sec + 1e-9);
        }
        if (c.lines.size() == 2) {
            // Balanced: lines differ by less than the longest word + space.
            const auto a = static_cast<long>(utf8_len(c.lines[0]));
            const auto b = static_cast<long>(utf8_len(c.lines[1]));
            REQUIRE(std::labs(a - b) <= 9);
        }
    }
    REQUIRE(words_seen == words.size());  // nothing dropped or duplicated
}

TEST_CASE("Cues split at long pauses and sentence ends, and synthesize timing without words",
          "[transcript][captions]") {
    Transcript t;
    Segment seg = segment_of({"First", "part"}, 0.0, 0.3);
    seg.words.push_back({"after", 5.0, 5.3, 0.9f});  // 4.4 s silence
    seg.words.push_back({"gap.", 5.3, 5.6, 0.9f});
    seg.end_sec = 5.6;
    t.segments.push_back(seg);

    Segment textonly;
    textonly.start_sec = 10.0;
    textonly.end_sec = 12.0;
    textonly.text = " Only text here";
    t.segments.push_back(textonly);

    const auto cues = audio_core::build_cues(t);
    REQUIRE(cues.size() == 3);
    CHECK(cues[0].lines == std::vector<std::string>{"First part"});
    CHECK(cues[1].lines == std::vector<std::string>{"after gap."});
    CHECK(cues[1].start_sec == Approx(5.0));
    CHECK(cues[2].lines == std::vector<std::string>{"Only text here"});
    CHECK(cues[2].start_sec == Approx(10.0));
    CHECK(cues[2].end_sec == Approx(12.0));

    // Very short cue is extended to the minimum display time.
    Transcript blip;
    blip.segments.push_back(segment_of({"Hi."}, 1.0, 0.1));
    const auto c2 = audio_core::build_cues(blip);
    REQUIRE(c2.size() == 1);
    CHECK(c2[0].end_sec - c2[0].start_sec == Approx(0.7));
}

TEST_CASE("Remapping a transcript after cuts drops cut words and shifts the rest", "[transcript][edit]") {
    audio_core::Transcript t;
    audio_core::Segment seg;
    for (const auto& [text, a, b] : std::vector<std::tuple<const char*, double, double>>{
             {" So", 0.0, 0.4}, {" um", 1.0, 1.3}, {" we", 2.0, 2.2}, {" start", 2.2, 2.6}}) {
        seg.words.push_back({text, a, b, 0.9f});
    }
    seg.start_sec = 0.0;
    seg.end_sec = 2.6;
    seg.text = " So um we start";
    t.segments.push_back(seg);
    audio_core::Segment gone;
    gone.words.push_back({" cut", 5.0, 5.5, 0.9f});
    gone.start_sec = 5.0;
    gone.end_sec = 5.5;
    t.segments.push_back(gone);

    const auto r = audio_core::remap_transcript(t, {{0.9, 1.5}, {4.0, 6.0}});
    REQUIRE(r.segments.size() == 1);
    REQUIRE(r.segments[0].text == "So we start");
    REQUIRE(r.segments[0].words.size() == 3);
    REQUIRE(r.segments[0].words[1].start_sec == Approx(1.4));
    REQUIRE(r.segments[0].end_sec == Approx(2.0));
    REQUIRE(audio_core::remap_transcript(t, {}).segments.size() == 2);

    // Words stored without their leading space still read as words.
    for (auto& w : t.segments[0].words) {
        w.text = w.text.substr(1);
    }
    REQUIRE(audio_core::remap_transcript(t, {{0.9, 1.5}}).segments[0].text == "So we start");
}
