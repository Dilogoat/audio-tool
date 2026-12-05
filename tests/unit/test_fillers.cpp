#include "catch_common.hpp"

#include "audio_core/Editor.hpp"
#include "audio_core/Fillers.hpp"
#include "audio_core/MarkerExports.hpp"
#include "audio_core/Markers.hpp"
#include "audio_core/Pipeline.hpp"
#include "audio_core/Session.hpp"

#include <cmath>
#include <filesystem>
#include <fstream>
#include <random>
#include <sstream>
#include <string>
#include <vector>

using audio_core::FillerConfig;
using audio_core::FillerHit;
using audio_core::MarkerType;
using audio_core::Transcript;

namespace {

struct W {
    std::string text;
    double start;
    double end;
};

Transcript make(const std::vector<W>& words) {
    Transcript t;
    t.language = "en";
    audio_core::Segment seg;
    for (const auto& w : words) {
        seg.words.push_back({w.text, w.start, w.end, 0.9f});
        seg.text += (seg.text.empty() ? "" : " ") + w.text;
    }
    if (!words.empty()) {
        seg.start_sec = words.front().start;
        seg.end_sec = words.back().end;
    }
    t.segments.push_back(seg);
    return t;
}

// Words spaced evenly: 0.3 s each with a 0.05 s gap.
Transcript sentence(const std::vector<std::string>& words, double gap = 0.05) {
    std::vector<W> ws;
    double t = 0.0;
    for (const auto& w : words) {
        ws.push_back({w, t, t + 0.3});
        t += 0.3 + gap;
    }
    return make(ws);
}

std::vector<std::string> texts_of(const std::vector<FillerHit>& hits, MarkerType type) {
    std::vector<std::string> out;
    for (const auto& h : hits) {
        if (h.type == type) out.push_back(h.text);
    }
    return out;
}

std::vector<std::string> fillers_in(const std::vector<std::string>& words, const FillerConfig& cfg = {}) {
    return texts_of(audio_core::find_fillers(sentence(words), cfg), MarkerType::Filler);
}

std::string read_all(const std::filesystem::path& p) {
    std::ifstream in(p, std::ios::binary);
    std::ostringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

using Strings = std::vector<std::string>;

}  // namespace

TEST_CASE("normalize_word strips punctuation and case", "[fillers]") {
    CHECK(audio_core::normalize_word("Um,") == "um");
    CHECK(audio_core::normalize_word("\"Okay.\"") == "okay");
    CHECK(audio_core::normalize_word("UH...") == "uh");
    CHECK(audio_core::normalize_word("don't") == "don't");
    CHECK(audio_core::normalize_word("don\xE2\x80\x99t") == "don't");
    CHECK(audio_core::normalize_word("well\xE2\x80\xA6") == "well");
    CHECK(audio_core::normalize_word("--") == "");
}

TEST_CASE("Single-word fillers incl. case, punctuation and elongated variants", "[fillers]") {
    CHECK(fillers_in({"Um,", "I", "think", "uh", "we", "should", "go."}) == Strings{"um", "uh"});
    CHECK(fillers_in({"Umm", "UHH...", "hmmm,", "Mm.", "Er", "erm", "ahh", "uhm"}) ==
          Strings{"umm", "uhh", "hmmm", "mm", "er", "erm", "ahh", "uhm"});
    // Words that merely contain or resemble fillers are left alone.
    CHECK(fillers_in({"An", "umbrella", "huh", "uh-huh", "hummus", "summer", "aha"}).empty());

    // The list is configurable.
    FillerConfig cfg;
    cfg.filler_words = {"eh"};
    CHECK(fillers_in({"um", "eh,", "ok"}, cfg) == Strings{"eh"});
}

TEST_CASE("Filler hit timing, bounds and score", "[fillers]") {
    const auto t = make({{"So", 0.0, 0.2}, {"um,", 0.5, 0.8}, {"yes", 1.2, 1.5}});
    const auto hits = audio_core::find_fillers(t);
    REQUIRE(hits.size() == 1);
    CHECK(hits[0].kind == "filler");
    CHECK(hits[0].start_sec == Approx(0.5));
    CHECK(hits[0].end_sec == Approx(0.8));
    CHECK(hits[0].min_start_sec == Approx(0.2));
    CHECK(hits[0].max_end_sec == Approx(1.2));
    CHECK(hits[0].score > 0.8);
    CHECK(hits[0].score <= 1.0);
}

TEST_CASE("Filler phrases only when not grammatically bound", "[fillers][phrases]") {
    CHECK(fillers_in({"You", "know,", "it", "was", "fine."}) == Strings{"you know"});
    CHECK(fillers_in({"It", "was,", "I", "mean,", "fine."}) == Strings{"i mean"});
    CHECK(fillers_in({"it", "was", "kind", "of", "weird"}) == Strings{"kind of"});
    CHECK(fillers_in({"we", "sort", "of", "agreed"}) == Strings{"sort of"});

    CHECK(fillers_in({"Do", "you", "know", "the", "way?"}).empty());
    CHECK(fillers_in({"what", "kind", "of", "car"}).empty());
    CHECK(fillers_in({"a", "sort", "of", "map"}).empty());
    CHECK(fillers_in({"I", "mean", "it."}).empty());
    CHECK(fillers_in({"you", "know", "that", "song"}).empty());
    // ...unless set off by commas.
    CHECK(fillers_in({"And,", "you", "know,", "that", "was", "it"}) == Strings{"you know"});
    // A comma inside breaks the phrase.
    CHECK(fillers_in({"you,", "know", "it"}).empty());

    FillerConfig off;
    off.detect_phrases = false;
    CHECK(fillers_in({"You", "know,", "it", "was", "kind", "of", "fine."}, off).empty());

    FillerConfig custom;
    custom.phrases = {"or whatever"};
    CHECK(fillers_in({"chips", "or", "whatever.", "you", "know,"}, custom) == Strings{"or whatever"});
}

TEST_CASE("Discourse 'like' is conservative and off by default", "[fillers][like]") {
    const Strings set_off = {"It", "was,", "like,", "really", "big."};
    CHECK(fillers_in(set_off).empty());  // default off

    FillerConfig cfg;
    cfg.detect_like = true;
    CHECK(fillers_in(set_off, cfg) == Strings{"like"});
    CHECK(fillers_in({"Like,", "I", "said"}, cfg) == Strings{"like"});
    CHECK(fillers_in({"and", "like", "like", "we", "went"}, cfg) == Strings{"like", "like"});

    // Verb / comparison uses are never flagged.
    CHECK(fillers_in({"I", "like", "pizza."}, cfg).empty());
    CHECK(fillers_in({"It", "looks", "like", "rain."}, cfg).empty());
    CHECK(fillers_in({"I'd", "like,", "a", "coffee"}, cfg).empty());
    // Set off on one side only is not enough.
    CHECK(fillers_in({"things", "like", "this,", "ok"}, cfg).empty());
    CHECK(fillers_in({"we", "were,", "like", "this"}, cfg).empty());

    // Pauses count as boundaries when there are no commas.
    const auto paused = make({{"it", 0.0, 0.3}, {"was", 0.35, 0.6}, {"like", 1.0, 1.2}, {"huge", 1.6, 2.0}});
    CHECK(texts_of(audio_core::find_fillers(paused, cfg), MarkerType::Filler) == Strings{"like"});
    const auto tight = make({{"it", 0.0, 0.3}, {"was", 0.35, 0.6}, {"like", 0.65, 0.8}, {"huge", 0.85, 1.2}});
    CHECK(texts_of(audio_core::find_fillers(tight, cfg), MarkerType::Filler).empty());
}

TEST_CASE("Repeated words and stutters become Repeat markers", "[fillers][repeats]") {
    auto repeats = [](const Strings& words, const FillerConfig& cfg = {}) {
        return texts_of(audio_core::find_fillers(sentence(words), cfg), MarkerType::Repeat);
    };
    CHECK(repeats({"I", "I", "think", "so"}) == Strings{"i i"});
    CHECK(repeats({"over", "the", "The", "fence"}) == Strings{"the the"});
    CHECK(repeats({"the", "the", "the", "end"}) == Strings{"the the the"});
    CHECK(repeats({"I", "think", "I", "think", "we", "won"}) == Strings{"i think i think"});
    // Emphasis / grammatical doubles and sentence-final repeats are kept.
    CHECK(repeats({"very", "very", "good"}).empty());
    CHECK(repeats({"No.", "No", "way"}).empty());
    CHECK(repeats({"I", "know", "that", "that", "works"}).empty());
    // Fillers are not double-counted as repeats.
    CHECK(repeats({"um", "um", "yes"}).empty());
    CHECK(fillers_in({"um", "um", "yes"}) == Strings{"um", "um"});

    // Region covers all but the last copy, bounded by the kept copy.
    const auto t = make({{"I", 1.0, 1.1}, {"I", 1.3, 1.4}, {"I", 1.6, 1.7}, {"think", 1.8, 2.1}});
    const auto hits = audio_core::find_fillers(t);
    REQUIRE(hits.size() == 1);
    CHECK(hits[0].type == MarkerType::Repeat);
    CHECK(hits[0].text == "i i i");
    CHECK(hits[0].start_sec == Approx(1.0));
    CHECK(hits[0].end_sec == Approx(1.4));
    CHECK(hits[0].max_end_sec == Approx(1.6));

    // Copies far apart are not a stutter.
    const auto far = make({{"the", 0.0, 0.2}, {"the", 2.0, 2.2}, {"end", 2.3, 2.5}});
    CHECK(texts_of(audio_core::find_fillers(far), MarkerType::Repeat).empty());

    FillerConfig off;
    off.detect_repeats = false;
    CHECK(repeats({"I", "I", "think"}, off).empty());
}

TEST_CASE("Fillers are found across segment boundaries and returned in time order", "[fillers]") {
    Transcript t = sentence({"So", "the"});
    audio_core::Segment second;
    second.words.push_back({"the", 0.8, 1.0, 0.9f});
    second.words.push_back({"uh", 1.1, 1.3, 0.9f});
    second.words.push_back({"plan.", 1.4, 1.7, 0.9f});
    t.segments.push_back(second);
    const auto hits = audio_core::find_fillers(t);
    REQUIRE(hits.size() == 2);
    CHECK(hits[0].type == MarkerType::Repeat);
    CHECK(hits[1].type == MarkerType::Filler);
    CHECK(hits[0].start_sec < hits[1].start_sec);
}

TEST_CASE("Filler boundaries are padded into silence and snapped to quiet points", "[fillers][refine]") {
    // Noise bursts as "words" separated by silence. The transcript's filler
    // timing is deliberately 40 ms early/late versus the real burst.
    const int sr = 16000;
    std::vector<float> audio(static_cast<std::size_t>(sr * 3), 0.0f);
    std::mt19937 rng(7);
    std::uniform_real_distribution<float> noise(-0.5f, 0.5f);
    auto burst = [&](double a, double b) {
        for (auto i = static_cast<std::size_t>(a * sr); i < static_cast<std::size_t>(b * sr); ++i) audio[i] = noise(rng);
    };
    burst(0.20, 0.60);  // "so"
    burst(1.00, 1.30);  // "um" (real)
    burst(1.80, 2.30);  // "yes"
    for (auto& s : audio) s += 0.0005f * noise(rng);  // faint floor

    const auto t = make({{"So", 0.2, 0.6}, {"um,", 0.96, 1.34}, {"yes", 1.8, 2.3}});
    auto hits = audio_core::find_fillers(t);
    REQUIRE(hits.size() == 1);
    audio_core::refine_filler_bounds(hits, audio, sr);
    const auto& h = hits[0];
    // Whole burst covered, edges in silence, neighbours untouched.
    CHECK(h.start_sec < 1.0);
    CHECK(h.end_sec > 1.3);
    CHECK(h.start_sec >= 0.6);
    CHECK(h.end_sec <= 1.8);
    // Padding keeps at least half of each gap.
    CHECK(h.start_sec >= 0.6 + (0.96 - 0.6) * 0.5 - 0.05 - 1e-6);
    CHECK(h.end_sec <= 1.34 + (1.8 - 1.34) * 0.5 + 0.05 + 1e-6);

    // Word timing that misses most of the sound (late start, early end):
    // edges walk outward through the burst until it falls silent.
    const auto late = make({{"So", 0.2, 0.6}, {"um,", 1.15, 1.20}, {"yes", 1.8, 2.3}});
    auto late_hits = audio_core::find_fillers(late);
    audio_core::refine_filler_bounds(late_hits, audio, sr);
    REQUIRE(late_hits.size() == 1);
    CHECK(late_hits[0].start_sec <= 1.0);
    CHECK(late_hits[0].start_sec >= 0.9);
    CHECK(late_hits[0].end_sec >= 1.3);
    CHECK(late_hits[0].end_sec <= 1.4);

    // Without audio nothing changes; markers carry the label.
    const auto markers = audio_core::detect_fillers(t, {}, 0);
    REQUIRE(markers.size() == 1);
    CHECK(markers[0].type == MarkerType::Filler);
    CHECK(markers[0].label == "um");
    CHECK(markers[0].start_sec == Approx(0.96));
    CHECK(markers[0].end_sec == Approx(1.34));
}

TEST_CASE("Filler/Repeat marker types round trip through strings, JSON and sessions", "[fillers][markers]") {
    CHECK(audio_core::marker_type_to_string(MarkerType::Filler) == "filler");
    CHECK(audio_core::marker_type_to_string(MarkerType::Repeat) == "repeat");
    CHECK(audio_core::marker_type_from_string("filler") == MarkerType::Filler);
    CHECK(audio_core::marker_type_from_string("repeat") == MarkerType::Repeat);
    CHECK(audio_core::is_known_marker_type("filler"));
    CHECK_FALSE(audio_core::is_known_marker_type("fillers"));

    const auto dir = std::filesystem::temp_directory_path() / "audio_tool_filler_markers";
    std::filesystem::create_directories(dir);

    audio_core::Marker f{MarkerType::Filler, 1.0, 1.4, 0.9, "um"};
    audio_core::Marker r{MarkerType::Repeat, 2.0, 2.3, 0.7, "the the"};
    audio_core::Markers ms;
    ms.add(f);
    ms.add(r);
    const auto json_path = (dir / "m.markers.json").string();
    ms.save_json(json_path);
    const auto loaded = audio_core::Markers::load_json(json_path);
    REQUIRE(loaded.size() == 2);
    CHECK(loaded[0].type == MarkerType::Filler);
    CHECK(loaded[0].label == "um");
    CHECK(loaded[1].type == MarkerType::Repeat);
    CHECK(loaded[1].label == "the the");

    // Session: save/load keeps type, label and decision; re-runs carry
    // decisions over to the same filler.
    audio_core::PipelineResult result;
    result.duration_sec = 5.0;
    result.markers.add(f);
    result.markers.add(r);
    auto session = audio_core::make_session("ep.wav", result, 16000, {});
    session.markers[0].decision = audio_core::ReviewDecision::Rejected;
    const auto session_path = (dir / "ep.audiotool.json").string();
    audio_core::save_session_json(session_path, session);
    const auto back = audio_core::load_session_json(session_path);
    REQUIRE(back.markers.size() == 2);
    CHECK(back.markers[0].marker.type == MarkerType::Filler);
    CHECK(back.markers[0].marker.label == "um");
    CHECK(back.markers[0].decision == audio_core::ReviewDecision::Rejected);

    audio_core::PipelineResult rerun;
    rerun.markers.add({MarkerType::Filler, 1.02, 1.42, 0.9, "um"});
    rerun.markers.add({MarkerType::Pause, 1.0, 1.4, 0.5, ""});  // same span, other type
    auto fresh = audio_core::make_session("ep.wav", rerun, 16000, {});
    CHECK(audio_core::merge_decisions(fresh, back) == 1);
    CHECK(fresh.markers[0].decision == audio_core::ReviewDecision::Rejected);
    CHECK(fresh.markers[1].decision == audio_core::ReviewDecision::Pending);
    CHECK(audio_core::exportable_markers(fresh).size() == 1);

    // Counts.
    audio_core::update_marker_counts(result);
    CHECK(result.filler_count == 1);
    CHECK(result.repeat_count == 1);

    // Exports label them.
    audio_core::export_markers(audio_core::MarkerExportFormat::Csv, (dir / "ep").string(), loaded, 5.0);
    audio_core::export_markers(audio_core::MarkerExportFormat::Edl, (dir / "ep").string(), loaded, 5.0);
    const auto csv = read_all(dir / "ep.markers.csv");
    CHECK(csv.find(",filler,filler_1: um,") != std::string::npos);
    CHECK(csv.find(",repeat,repeat_2: the the,") != std::string::npos);
    const auto edl = read_all(dir / "ep.markers.edl");
    CHECK(edl.find("|C:ResolveColorPurple |M:filler_1: um") != std::string::npos);

    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
}

TEST_CASE("apply_cuts removes fillers and repeats only when selected", "[fillers][editor]") {
    const int sr = 16000;
    const std::vector<float> samples(static_cast<std::size_t>(sr) * 4, 0.1f);
    const std::vector<audio_core::Marker> markers = {
        {MarkerType::Filler, 1.0, 1.5, 0.9, "um"},
        {MarkerType::Repeat, 2.0, 2.25, 0.7, "i i"},
        {MarkerType::Pause, 3.0, 3.5, 0.5, ""},
    };

    audio_core::EditConfig none;
    none.cut_pauses = false;
    CHECK(audio_core::apply_cuts(samples, sr, markers, none).regions_cut == 0);

    audio_core::EditConfig fillers;
    fillers.cut_pauses = false;
    fillers.cut_fillers = true;
    const auto r1 = audio_core::apply_cuts(samples, sr, markers, fillers);
    CHECK(r1.regions_cut == 1);
    CHECK(r1.removed_sec == Approx(0.5).margin(1e-3));

    fillers.cut_repeats = true;
    const auto r2 = audio_core::apply_cuts(samples, sr, markers, fillers);
    CHECK(r2.regions_cut == 2);
    CHECK(r2.removed_sec == Approx(0.75).margin(1e-3));
    CHECK(r2.edited_sec == Approx(3.25).margin(0.02));  // crossfades overlap joins
}

TEST_CASE("Fillers: raw whisper tokens with leading spaces still match", "[fillers]") {
    const auto t = make({{" So", 0.0, 0.2}, {" the,", 0.2, 0.4}, {" um,", 0.5, 0.8}, {" the", 0.9, 1.0},
                         {" thing", 1.0, 1.3}});
    const auto hits = audio_core::find_fillers(t, FillerConfig{});
    REQUIRE(hits.size() == 1);
    CHECK(hits[0].type == MarkerType::Filler);
    CHECK(hits[0].text == "um");
    CHECK(audio_core::normalize_word("  Um,  ") == "um");
}
