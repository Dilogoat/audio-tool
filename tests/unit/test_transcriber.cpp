#include "catch_common.hpp"

#include "audio_core/AudioFile.hpp"
#include "audio_core/Fillers.hpp"
#include "audio_core/Transcriber.hpp"

#include <catch2/catch_message.hpp>

#include <cstdlib>
#include <filesystem>
#include <random>
#include <sstream>
#include <string>
#include <vector>

// Model-dependent tests. They are skipped (not failed) unless
// AUDIO_TOOL_WHISPER_MODEL points at a ggml whisper model, e.g.
//   $env:AUDIO_TOOL_WHISPER_MODEL = "C:\models\ggml-tiny.en.bin"
// Optional: AUDIO_TOOL_WHISPER_SAMPLE = a speech recording, and
// AUDIO_TOOL_WHISPER_EXPECT = comma-separated words that must be recognised.

namespace {

std::string env(const char* name) {
#ifdef _MSC_VER
    char* value = nullptr;
    std::size_t len = 0;
    if (_dupenv_s(&value, &len, name) != 0 || value == nullptr) {
        return {};
    }
    std::string out(value);
    std::free(value);
    return out;
#else
    const char* value = std::getenv(name);
    return value ? std::string(value) : std::string();
#endif
}

void check_well_formed(const audio_core::Transcript& t, double duration) {
    double prev_start = 0.0;
    for (const auto& seg : t.segments) {
        REQUIRE(seg.end_sec >= seg.start_sec);
        for (const auto& w : seg.words) {
            REQUIRE_FALSE(w.text.empty());
            REQUIRE(w.start_sec >= prev_start - 1e-6);
            REQUIRE(w.end_sec >= w.start_sec);
            REQUIRE(w.end_sec <= duration + 0.05);
            REQUIRE(w.prob >= 0.0f);
            REQUIRE(w.prob <= 1.0f);
            prev_start = w.start_sec;
        }
    }
}

}  // namespace

TEST_CASE("transcribe reports a missing model clearly", "[asr]") {
    audio_core::TranscribeConfig cfg;
    cfg.model_path = (std::filesystem::temp_directory_path() / "no-such-dir" / "ggml-missing.bin").string();
    const std::vector<float> audio(16000, 0.0f);
    try {
        (void)audio_core::transcribe(audio, 16000, cfg);
        FAIL("expected an exception");
    } catch (const std::runtime_error& ex) {
        const std::string msg = ex.what();
        CHECK(msg.find("not found") != std::string::npos);
        CHECK(msg.find("ggml-missing.bin") != std::string::npos);
        CHECK(msg.find("huggingface.co") != std::string::npos);
    }

    cfg.model_path.clear();
    REQUIRE_THROWS_AS(audio_core::transcribe(audio, 16000, cfg), std::runtime_error);
}

TEST_CASE("whisper model integration", "[asr][model]") {
    const std::string model = env("AUDIO_TOOL_WHISPER_MODEL");
    if (model.empty() || !std::filesystem::exists(model)) {
        SKIP("set AUDIO_TOOL_WHISPER_MODEL to a ggml whisper model to run");
    }
    INFO(audio_core::asr_backend_info());

    audio_core::TranscribeConfig cfg;
    cfg.model_path = model;

    const std::string sample = env("AUDIO_TOOL_WHISPER_SAMPLE");
    if (sample.empty()) {
        // No speech sample: decoding faint noise must still succeed and
        // produce well-formed (probably empty) output.
        std::vector<float> noise(44100 * 3);
        std::mt19937 rng(1);
        std::uniform_real_distribution<float> d(-0.001f, 0.001f);
        for (auto& s : noise) s = d(rng);
        float last_progress = -1.0f;
        const auto t = audio_core::transcribe(noise, 44100, cfg, [&](float p) { last_progress = p; });
        check_well_formed(t, 3.0);
        CHECK(last_progress == Approx(1.0f));
        return;
    }

    const auto audio = audio_core::AudioFile::load(sample);
    const double duration = static_cast<double>(audio.samples.size()) / audio.sample_rate;
    const auto t = audio_core::transcribe(audio.samples, audio.sample_rate, cfg);
    REQUIRE(audio_core::word_count(t) > 0);
    check_well_formed(t, duration);

    std::string all;
    for (const auto& seg : t.segments) {
        for (const auto& w : seg.words) all += " " + audio_core::normalize_word(w.text);
    }
    all += " ";
    INFO("transcript:" << all);
    std::istringstream expect(env("AUDIO_TOOL_WHISPER_EXPECT"));
    std::string word;
    while (std::getline(expect, word, ',')) {
        if (!word.empty()) {
            CHECK(all.find(" " + audio_core::normalize_word(word) + " ") != std::string::npos);
        }
    }
}
