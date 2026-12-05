#include "audio_core/Transcriber.hpp"

#include "audio_core/Logger.hpp"
#include "audio_core/Resampler.hpp"

#include <whisper.h>

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>

namespace audio_core {

namespace {

constexpr int kWhisperRate = 16000;  // WHISPER_SAMPLE_RATE

// Routes whisper/ggml logging into our Logger at debug level (whisper prints
// a lot of model-loading detail to stderr otherwise). Warnings/errors stay
// visible at their own level.
void whisper_log(enum ggml_log_level level, const char* text, void* /*user*/) {
    if (!text) {
        return;
    }
    std::string msg(text);
    while (!msg.empty() && (msg.back() == '\n' || msg.back() == '\r')) {
        msg.pop_back();
    }
    if (msg.empty()) {
        return;
    }
    auto& log = Logger::instance();
    switch (level) {
        case GGML_LOG_LEVEL_ERROR:
            log.error("whisper: " + msg);
            break;
        case GGML_LOG_LEVEL_WARN:
            log.warn("whisper: " + msg);
            break;
        default:
            log.debug("whisper: " + msg);
            break;
    }
}

// Alignment-head preset for DTW timestamps, derived from the model filename
// (ggml-base.en.bin, ggml-small-q5_1.bin, ggml-large-v3-turbo-q8_0.bin, ...).
whisper_alignment_heads_preset dtw_preset_for(const std::string& model_path) {
    std::string name = std::filesystem::path(model_path).filename().string();
    std::transform(name.begin(), name.end(), name.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    auto has = [&](const char* s) { return name.find(s) != std::string::npos; };
    if (has("large-v3-turbo")) return WHISPER_AHEADS_LARGE_V3_TURBO;
    if (has("large-v3")) return WHISPER_AHEADS_LARGE_V3;
    if (has("large-v2")) return WHISPER_AHEADS_LARGE_V2;
    if (has("large-v1")) return WHISPER_AHEADS_LARGE_V1;
    if (has("medium.en")) return WHISPER_AHEADS_MEDIUM_EN;
    if (has("medium")) return WHISPER_AHEADS_MEDIUM;
    if (has("small.en")) return WHISPER_AHEADS_SMALL_EN;
    if (has("small")) return WHISPER_AHEADS_SMALL;
    if (has("base.en")) return WHISPER_AHEADS_BASE_EN;
    if (has("base")) return WHISPER_AHEADS_BASE;
    if (has("tiny.en")) return WHISPER_AHEADS_TINY_EN;
    if (has("tiny")) return WHISPER_AHEADS_TINY;
    return WHISPER_AHEADS_NONE;
}

struct ContextDeleter {
    void operator()(whisper_context* ctx) const { whisper_free(ctx); }
};

struct ProgressState {
    std::function<void(float)>* callback = nullptr;
};

void on_progress(whisper_context* /*ctx*/, whisper_state* /*state*/, int progress, void* user) {
    auto* st = static_cast<ProgressState*>(user);
    if (st && st->callback && *st->callback) {
        (*st->callback)(static_cast<float>(std::clamp(progress, 0, 100)) / 100.0f);
    }
}

}  // namespace

std::string asr_backend_info() {
    return std::string("whisper.cpp ") + whisper_version() + " | " + whisper_print_system_info();
}

Transcript transcribe(const std::vector<float>& samples, int sample_rate, const TranscribeConfig& config,
                      std::function<void(float)> progress) {
    namespace fs = std::filesystem;
    if (config.model_path.empty()) {
        throw std::runtime_error(
            "no whisper model given (download a ggml model such as ggml-base.en.bin from "
            "https://huggingface.co/ggerganov/whisper.cpp)");
    }
    std::error_code ec;
    if (!fs::is_regular_file(fs::u8path(config.model_path), ec)) {
        throw std::runtime_error("whisper model not found: " + config.model_path +
                                 " (download e.g. ggml-base.en.bin from "
                                 "https://huggingface.co/ggerganov/whisper.cpp/tree/main)");
    }
    if (sample_rate <= 0) {
        throw std::runtime_error("transcribe: invalid sample rate");
    }

    whisper_log_set(whisper_log, nullptr);

    whisper_context_params cparams = whisper_context_default_params();
    cparams.use_gpu = false;
    const auto preset = config.dtw_timestamps ? dtw_preset_for(config.model_path) : WHISPER_AHEADS_NONE;
    const bool use_dtw = preset != WHISPER_AHEADS_NONE;
    if (use_dtw) {
        // DTW needs the cross-attention weights, which flash attention skips.
        cparams.flash_attn = false;
        cparams.dtw_token_timestamps = true;
        cparams.dtw_aheads_preset = preset;
    }

    std::unique_ptr<whisper_context, ContextDeleter> ctx(
        whisper_init_from_file_with_params(config.model_path.c_str(), cparams));
    if (!ctx) {
        throw std::runtime_error("failed to load whisper model: " + config.model_path +
                                 " (not a ggml whisper model, or out of memory)");
    }

    std::string language = config.language;
    if (language.empty()) {
        language = "auto";
    }
    if (!whisper_is_multilingual(ctx.get()) && language != "en") {
        Logger::instance().warn("whisper: model is English-only; transcribing as English (requested '" +
                                language + "')");
        language = "en";
    }

    whisper_full_params wp = whisper_full_default_params(config.beam_size > 0 ? WHISPER_SAMPLING_BEAM_SEARCH
                                                                              : WHISPER_SAMPLING_GREEDY);
    const int hw = static_cast<int>(std::thread::hardware_concurrency());
    wp.n_threads = config.threads > 0 ? config.threads : std::clamp(hw, 1, 8);
    wp.translate = config.translate;
    wp.language = language.c_str();
    wp.detect_language = false;
    wp.print_progress = false;
    wp.print_realtime = false;
    wp.print_special = false;
    wp.print_timestamps = false;
    wp.token_timestamps = true;
    // Keep disfluencies: prime every window with a disfluent prompt
    // (carry_initial_prompt), keep blank suppression on (it only stops an
    // empty first token) and leave non-speech-token suppression off so
    // hesitation sounds are not filtered as symbols.
    if (!config.initial_prompt.empty()) {
        wp.initial_prompt = config.initial_prompt.c_str();
        wp.carry_initial_prompt = true;
    }
    wp.suppress_blank = true;
    wp.suppress_nst = false;
    if (config.beam_size > 0) {
        wp.beam_search.beam_size = config.beam_size;
    }

    ProgressState pstate{&progress};
    wp.progress_callback = on_progress;
    wp.progress_callback_user_data = &pstate;

    const std::vector<float> pcm =
        sample_rate == kWhisperRate ? samples : resample(samples, sample_rate, kWhisperRate);
    if (pcm.empty()) {
        return Transcript{language == "auto" ? std::string() : language, {}};
    }

    if (whisper_full(ctx.get(), wp, pcm.data(), static_cast<int>(pcm.size())) != 0) {
        throw std::runtime_error("whisper transcription failed");
    }

    Transcript out;
    out.language = whisper_lang_str(whisper_full_lang_id(ctx.get()));
    const whisper_token eot = whisper_token_eot(ctx.get());
    const double audio_end = static_cast<double>(pcm.size()) / kWhisperRate;

    const int n_seg = whisper_full_n_segments(ctx.get());
    for (int s = 0; s < n_seg; ++s) {
        Segment seg;
        seg.start_sec = static_cast<double>(whisper_full_get_segment_t0(ctx.get(), s)) / 100.0;
        seg.end_sec = (std::min)(audio_end, static_cast<double>(whisper_full_get_segment_t1(ctx.get(), s)) / 100.0);
        const char* text = whisper_full_get_segment_text(ctx.get(), s);
        seg.text = text ? text : "";
        while (!seg.text.empty() && seg.text.front() == ' ') {
            seg.text.erase(seg.text.begin());
        }

        const int n_tok = whisper_full_n_tokens(ctx.get(), s);
        std::vector<TokenPiece> pieces;
        std::vector<double> dtw_start;
        pieces.reserve(static_cast<std::size_t>(n_tok));
        for (int t = 0; t < n_tok; ++t) {
            const whisper_token_data d = whisper_full_get_token_data(ctx.get(), s, t);
            TokenPiece p;
            const char* tt = whisper_full_get_token_text(ctx.get(), s, t);
            p.text = tt ? tt : "";
            p.special = d.id >= eot;
            p.prob = d.p;
            p.start_sec = d.t0 >= 0 ? d.t0 / 100.0 : seg.start_sec;
            p.end_sec = d.t1 >= 0 ? d.t1 / 100.0 : p.start_sec;
            pieces.push_back(std::move(p));
            dtw_start.push_back(use_dtw && d.t_dtw >= 0 ? d.t_dtw / 100.0 : -1.0);
        }
        if (use_dtw) {
            // DTW marks where each token begins. A token ends where the next
            // text token begins, but never later than the heuristic end time
            // (so pauses between words are not swallowed) unless that would
            // make it end before it starts.
            for (std::size_t i = 0; i < pieces.size(); ++i) {
                if (pieces[i].special || dtw_start[i] < 0.0) {
                    continue;
                }
                double next = seg.end_sec;
                for (std::size_t j = i + 1; j < pieces.size(); ++j) {
                    if (!pieces[j].special && dtw_start[j] >= 0.0) {
                        next = dtw_start[j];
                        break;
                    }
                }
                const double start = dtw_start[i];
                double end = (std::min)(next, pieces[i].end_sec);
                if (end <= start) {
                    end = (std::max)(start, next);
                }
                pieces[i].start_sec = start;
                pieces[i].end_sec = end;
            }
        }
        for (auto& p : pieces) {
            p.start_sec = std::clamp(p.start_sec, seg.start_sec, (std::max)(seg.start_sec, seg.end_sec));
            p.end_sec = std::clamp(p.end_sec, p.start_sec, (std::max)(p.start_sec, seg.end_sec));
        }
        seg.words = merge_tokens_to_words(pieces);
        if (seg.words.empty() && seg.text.empty()) {
            continue;
        }
        out.segments.push_back(std::move(seg));
    }
    if (progress) {
        progress(1.0f);
    }
    return out;
}

}  // namespace audio_core
