#include "catch_common.hpp"

#include "audio_core/Editor.hpp"
#include "audio_core/Markers.hpp"

#include <vector>

TEST_CASE("apply_cuts removes a pause region", "[editor]") {
    const int sr = 44100;
    std::vector<float> samples(static_cast<std::size_t>(sr) * 3, 0.2f);

    std::vector<audio_core::Marker> markers;
    audio_core::Marker m;
    m.type = audio_core::MarkerType::Pause;
    m.start_sec = 1.0;
    m.end_sec = 2.0;
    markers.push_back(m);

    audio_core::EditConfig cfg;
    cfg.cut_pauses = true;
    cfg.crossfade_ms = 5.0;

    const auto result = audio_core::apply_cuts(samples, sr, markers, cfg);
    REQUIRE(result.regions_cut == 1);
    REQUIRE(result.removed_sec == Approx(1.0).margin(0.05));
    REQUIRE(result.edited_sec < result.original_sec);
    REQUIRE(result.samples.size() < samples.size());
}

TEST_CASE("apply_cuts is a no-op when nothing selected", "[editor]") {
    const int sr = 44100;
    std::vector<float> samples(static_cast<std::size_t>(sr), 0.2f);

    std::vector<audio_core::Marker> markers;
    audio_core::Marker m;
    m.type = audio_core::MarkerType::Pause;
    m.start_sec = 0.2;
    m.end_sec = 0.5;
    markers.push_back(m);

    audio_core::EditConfig cfg;
    cfg.cut_pauses = false;  // not selected

    const auto result = audio_core::apply_cuts(samples, sr, markers, cfg);
    REQUIRE(result.regions_cut == 0);
    REQUIRE(result.samples.size() == samples.size());
}

TEST_CASE("apply_cuts merges overlapping regions", "[editor]") {
    const int sr = 8000;
    std::vector<float> samples(static_cast<std::size_t>(sr) * 4, 0.1f);

    std::vector<audio_core::Marker> markers;
    audio_core::Marker a;
    a.type = audio_core::MarkerType::Breath;
    a.start_sec = 1.0;
    a.end_sec = 2.0;
    audio_core::Marker b;
    b.type = audio_core::MarkerType::Breath;
    b.start_sec = 1.5;
    b.end_sec = 2.5;
    markers.push_back(a);
    markers.push_back(b);

    audio_core::EditConfig cfg;
    cfg.cut_breaths = true;
    cfg.crossfade_ms = 0.0;

    const auto result = audio_core::apply_cuts(samples, sr, markers, cfg);
    REQUIRE(result.regions_cut == 1);
    REQUIRE(result.removed_sec == Approx(1.5).margin(0.05));
}

TEST_CASE("apply_cuts reports the merged regions it removed", "[editor]") {
    std::vector<float> x(10000, 0.1f);
    audio_core::Marker a{audio_core::MarkerType::Pause, 0.10, 0.20};
    audio_core::Marker b{audio_core::MarkerType::Pause, 0.15, 0.30};
    audio_core::Marker c{audio_core::MarkerType::Pause, 0.50, 0.60};
    audio_core::EditConfig cfg;
    cfg.crossfade_ms = 0.0;
    const auto r = audio_core::apply_cuts(x, 10000, {a, b, c}, cfg);
    REQUIRE(r.removed.size() == 2);
    REQUIRE(r.removed[0].first == Approx(0.10));
    REQUIRE(r.removed[0].second == Approx(0.30));
    REQUIRE(r.removed[1].second == Approx(0.60));
}

TEST_CASE("apply_cuts removes forced markers whatever their type", "[editor]") {
    std::vector<float> x(10000, 0.1f);
    audio_core::Marker breath{audio_core::MarkerType::Breath, 0.10, 0.20};
    audio_core::Marker kept{audio_core::MarkerType::Breath, 0.40, 0.50};
    audio_core::Marker pause{audio_core::MarkerType::Pause, 0.60, 0.90};
    audio_core::EditConfig cfg;
    cfg.cut_pauses = false;
    cfg.crossfade_ms = 0.0;
    cfg.pause_keep_sec = 0.1;
    cfg.forced = {breath, pause};
    const auto r = audio_core::apply_cuts(x, 10000, {breath, kept, pause}, cfg);
    REQUIRE(r.removed.size() == 2);
    REQUIRE(r.removed[0].first == Approx(0.10));
    REQUIRE(r.removed[0].second == Approx(0.20));
    // The forced pause is shortened to 0.1 s, half kept at each edge.
    REQUIRE(r.removed_sec == Approx(0.1 + 0.2).margin(0.001));
    REQUIRE(r.removed[1].first == Approx(0.65));
    REQUIRE(r.removed[1].second == Approx(0.85));
}

TEST_CASE("pause_keep leaves that much of a pause, not that much cut", "[editor]") {
    std::vector<float> x(20000, 0.1f);
    audio_core::Marker pause{audio_core::MarkerType::Pause, 0.50, 1.50};
    audio_core::Marker shortPause{audio_core::MarkerType::Pause, 1.70, 1.80};
    audio_core::EditConfig cfg;
    cfg.crossfade_ms = 0.0;
    cfg.pause_keep_sec = 0.4;
    const auto r = audio_core::apply_cuts(x, 10000, {pause, shortPause}, cfg);
    // One second shortened to 0.4 s; a pause already shorter is left alone.
    REQUIRE(r.removed.size() == 1);
    REQUIRE(r.removed_sec == Approx(0.6).margin(0.001));
    REQUIRE(r.edited_sec == Approx(2.0 - 0.6).margin(0.001));
}
