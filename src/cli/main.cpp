#include "audio_core/AudioFile.hpp"
#include "audio_core/Editor.hpp"
#include "audio_core/Fillers.hpp"
#include "audio_core/Formats.hpp"
#include "audio_core/Logger.hpp"
#include "audio_core/MarkerExports.hpp"
#include "audio_core/Pipeline.hpp"
#include "audio_core/PodcastExport.hpp"
#include "audio_core/Polish.hpp"
#include "audio_core/Resampler.hpp"
#include "audio_core/Session.hpp"
#include "audio_core/SpectralCleaner.hpp"
#include "audio_core/Sync.hpp"
#include "audio_core/Transcriber.hpp"
#include "audio_core/Transcript.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <optional>
#include <thread>
#include <string>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

namespace fs = std::filesystem;
using audio_core::Logger;

namespace {

constexpr const char* kVersion = "0.3.0";

const std::vector<std::string> kAudioExts = audio_core::SupportedFormats::input_extensions();

struct Options {
    std::string command;
    std::vector<std::string> inputs;
    std::string out_dir;
    std::string config_path;
    std::string log_file;
    audio_core::LogLevel log_level = audio_core::LogLevel::Info;
    bool clean = false;
    bool recursive = false;
    bool force = false;
    bool dry_run = false;
    bool disable_pauses = false;
    bool disable_clicks = false;
    bool disable_breaths = false;

    bool cut = false;
    bool cut_pauses = false;
    bool cut_clicks = false;
    bool cut_breaths = false;
    bool cut_fillers = false;
    bool cut_repeats = false;
    bool cut_accepted = false;  // also cut markers a reviewer accepted, any type
    double crossfade_ms = 5.0;
    double pause_keep_sec = 0.0;
    bool no_drift = false;  // sync: offset only
    bool labels = false;

    // Speech-to-text and disfluency markers.
    bool transcribe = false;
    std::string model_path;  // default: $AUDIO_TOOL_WHISPER_MODEL
    std::string language = "en";
    bool fillers = false;
    bool fillers_like = false;
    bool no_dtw = false;
    int asr_threads = 0;  // 0 = whisper's default
    std::optional<std::string> asr_prompt;  // unset = TranscribeConfig default

    // Polished render (repair + mastering chain). Stage flags switch stages on
    // over whatever the preset's "polish" block enables.
    bool polish = false;
    bool polish_all = false;
    bool declip = false;
    bool dehum = false;
    bool highpass = false;
    bool repair_clicks = false;
    bool denoise = false;
    bool deess = false;
    bool level = false;
    bool normalize = false;
    std::string breath_mode;  // empty = preset
    double target_lufs = NAN;
    double true_peak_dbtp = NAN;
    double denoise_db = NAN;

    // MP3 publishing.
    bool mono = false;      // force a mono render of stereo sources
    bool preview = false;   // <name>.before.mp3 + <name>.peaks.json (web app)
    double max_minutes = 0.0;  // 0 = no limit
    bool progress = false;  // "@stage <name>" lines on stdout
    bool mp3 = false;
    int bitrate_kbps = 0;  // 0 = default
    audio_core::PodcastMetadata meta;
    std::string chapters_path;
    bool export_markers_all = false;
    std::vector<audio_core::MarkerExportFormat> export_marker_formats;
    bool once = false;
    int poll_ms = 1000;
    int settle_ms = 3000;
};

void print_usage() {
    std::cout <<
        "Audio Cleanup & Analysis Tool - CLI v" << kVersion << "\n\n"
        "USAGE:\n"
        "  audio_tool_cli <command> [paths...] [options]\n\n"
        "COMMANDS:\n"
        "  analyze <file...>     Analyze one or more audio files\n"
        "  batch <dir...>        Analyze every audio file in a folder\n"
        "  watch <dir>           Watch a folder and auto-process new audio files\n"
        "  sync <ref> <track...> Align double-ender tracks to a reference (call recording):\n"
        "                        offset + clock-drift correction -> <track>.synced.wav\n"
        "  publish <wav>         Write <out-dir>/<name>.mp3 with tags, cover and chapters\n"
        "  init-config <file>    Write a default config/preset JSON\n"
        "  help                  Show this help\n\n"
        "OPTIONS:\n"
        "  --out-dir <dir>       Output directory (default: <input_dir>/audio-tool-out)\n"
        "  --config <file>       Load detector settings from a preset JSON\n"
        "  --clean               Also render a cleaned WAV (attenuates artifacts)\n"
        "  --markers-only        Only write markers + report (default)\n"
        "  --cut <types>         Physically remove regions, re-stitch, write edited WAV.\n"
        "                        Comma list of: pauses,clicks,breaths,fillers,repeats\n"
        "                        (e.g. --cut pauses,breaths; fillers/repeats imply --fillers)\n"
        "  --crossfade-ms <ms>   Crossfade length at cut joins (default: 5)\n"
        "  --cut-accepted        Also cut every marker accepted in review, whatever its type\n"
        "  --pause-keep <sec>    With --cut pauses: shorten pauses to this length instead of\n"
        "                        removing them (e.g. 0.4)\n"
        "  --labels              Write an Audacity label track (.labels.txt)\n"
        "  --export-markers <list>  Export marker sidecars: all | csv,edl,fcpxml,reaper,audition,audacity\n"
        "\nTRANSCRIPT (speech-to-text with whisper.cpp, runs locally):\n"
        "  --transcribe          Transcribe; writes <name>.transcript.json/.txt, .srt and .vtt.\n"
        "                        An existing <name>.transcript.json is reused unless --force.\n"
        "  --model <file>        ggml whisper model (default: $AUDIO_TOOL_WHISPER_MODEL)\n"
        "  --language <code>     Spoken language: en (default), de, fr, ... or auto\n"
        "  --fillers             Add filler (um, uh, \"you know\") and repeated-word markers from the\n"
        "                        transcript to the markers/session/exports (needs --transcribe or an\n"
        "                        existing <name>.transcript.json)\n"
        "  --fillers-like        Also flag discourse \"like\" (conservative; implies --fillers)\n"
        "  --asr-prompt <text>   Decoder prompt (default primes whisper to keep um/uh; \"\" = none)\n"
        "  --no-dtw              Use whisper's token timestamps instead of DTW word alignment\n"
        "  --threads <n>         CPU threads for transcription (default: all, at most 8)\n"
        "  MODELS: download a ggml model once, e.g. ggml-base.en.bin (148 MB, good English\n"
        "  default) or ggml-tiny.en.bin (78 MB, fastest) from\n"
        "  https://huggingface.co/ggerganov/whisper.cpp/tree/main ; multilingual: ggml-small.bin.\n"
        "\nPOLISH (repair + mastering render -> <name>.polished.wav):\n"
        "  --polish              Render with the stages enabled in the preset's \"polish\" block\n"
        "  --polish-all          Recommended chain: declip, dehum, highpass, repair-clicks,\n"
        "                        denoise, deess, level, normalize\n"
        "  --declip              Repair clipped peaks (AR interpolation)\n"
        "  --dehum               Remove 50/60 Hz mains hum (auto-detected; no-op if absent)\n"
        "  --highpass            80 Hz high-pass + dynamic plosive suppression\n"
        "  --repair-clicks       Rebuild detected clicks by interpolation (instead of ducking)\n"
        "  --denoise [dB]        Broadband noise reduction, profile learned from pauses (default 12 dB)\n"
        "  --deess               Split-band de-esser\n"
        "  --level               Speech auto-leveler (evens out quiet/loud speakers)\n"
        "  --normalize [LUFS]    Loudness-normalize, true-peak limited (default -16 LUFS)\n"
        "  --true-peak <dBTP>    True-peak ceiling for --normalize (default -1)\n"
        "  --breaths <mode>      keep | attenuate | room_tone (replace breaths with room tone)\n"
        "\nPUBLISH:\n"
        "  --mono                Render stereo sources as mono (default: stereo stays stereo)\n"
        "  --preview             Also write <name>.before.mp3 and <name>.peaks.json for A/B players\n"
        "  --max-minutes <n>     Refuse recordings longer than this\n"
        "  --progress            Print \"@stage <name>\" lines on stdout while working\n"
        "  --mp3                 Also write <name>.polished.mp3 with ID3 tags (implies --polish)\n"
        "  --bitrate <kbps>      MP3 bitrate (default: 96)\n"
        "  --title/--artist/--album/--year <text>  ID3 metadata\n"
        "  --cover <image>       Cover art (.jpg/.png)\n"
        "  --chapters <file>     Chapters: 'HH:MM:SS Title' lines, or Podlove JSON\n"
        "\n"
        "\nSYNC:\n"
        "  --no-drift            Estimate only a start offset (no clock-drift correction)\n"
        "\n"
        "  --once                Watch mode: scan once and exit (great for schedulers/tests)\n"
        "  --poll-ms <ms>        Watch mode: polling interval (default: 1000)\n"
        "  --settle-ms <ms>      Watch mode: wait until file age is at least this old (default: 3000)\n"
        "  -r, --recursive       Recurse into subfolders (batch)\n"
        "  --force               Overwrite existing generated outputs\n"
        "  --dry-run             Show what would happen, write nothing\n"
        "  --no-pauses           Disable pause detection\n"
        "  --no-clicks           Disable click/plosive detection\n"
        "  --no-breaths          Disable breath detection\n"
        "  --log-level <lvl>     error | warn | info | debug (default: info)\n"
        "  --log-file <path>     Also write logs to a file\n"
        "  -h, --help            Show this help\n\n"
        "ENVIRONMENT:\n"
        "  AUDIO_TOOL_SCRATCH_DIR  Linux/macOS: keep large audio buffers in temporary files in\n"
        "                          this folder instead of RAM, for long files on small machines\n"
        "  AUDIO_TOOL_SCRATCH_MAX_MB  Fail a file that would need more scratch space than this\n\n"
        "OUTPUTS (per input <name>.<ext>):\n"
        "  <name>.markers.json   Detected events timeline\n"
        "  <name>.report.json    Per-file summary\n"
        "  <name>.cleaned.wav    Cleaned audio (only with --clean)\n"
        "  <name>.edited.wav     Cut + re-stitched audio (only with --cut)\n"
        "  <name>.labels.txt     Audacity labels (only with --labels)\n"
        "  <name>.transcript.json  Word-timed transcript (only with --transcribe)\n"
        "  <name>.srt / .vtt     Captions (only with --transcribe)\n"
        "  <name>.transcript.txt  Plain-text transcript (only with --transcribe)\n"
        "  <name>.polished.wav   Repaired/mastered render (only with --polish or stage flags)\n"
        "  <name>.polished.mp3   Tagged MP3 (only with --mp3)\n"
        "  <name>.markers.csv    Universal spreadsheet export\n"
        "  <name>.markers.edl    CMX-style EDL for Resolve/Premiere\n"
        "  <name>.markers.fcpxml FCP7 XML markers for Premiere/Audition\n"
        "  <name>.reaper-markers.csv  Reaper marker/region CSV\n"
        "  <name>.audition-markers.csv Adobe Audition marker CSV\n"
        "  <name>.audiotool.json Session file for GUI review mode\n"
        "  batch-summary.json    Whole-run summary (batch)\n\n"
        "EXIT CODES: 0 ok, 1 partial failure, 2 bad args, 3 fatal\n";
}

std::string lowercase(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

std::string env_or_empty(const char* name) {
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

bool is_audio_file(const fs::path& p) {
    std::string ext = p.extension().string();
    std::transform(ext.begin(), ext.end(), ext.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return std::find(kAudioExts.begin(), kAudioExts.end(), ext) != kAudioExts.end();
}

// Parses CLI args. Returns false on a parse error (caller exits with code 2).
bool parse_args(int argc, char** argv, Options& opt, std::string& error) {
    if (argc < 2) {
        error = "no command given";
        return false;
    }

    int i = 1;
    opt.command = argv[i++];

    // Consumes the token *after* the current flag (argv[i] is the flag itself).
    auto need_value = [&](const char* flag) -> std::string {
        if (i + 1 >= argc) {
            error = std::string("missing value for ") + flag;
            return {};
        }
        return argv[++i];
    };

    // Numeric flags: report which flag had a bad value (exit 2) instead of
    // letting std::stoi's "invalid stoi argument" escape.
    auto need_number = [&](const char* flag, auto parse) -> decltype(parse(std::string{})) {
        const std::string v = need_value(flag);
        if (!error.empty()) {
            return {};
        }
        try {
            std::size_t used = 0;
            const auto out = parse(v, &used);
            if (used != v.size()) {
                throw std::invalid_argument(v);
            }
            return out;
        } catch (const std::exception&) {
            error = std::string("invalid number for ") + flag + ": " + v;
            return {};
        }
    };
    auto as_int = [](const std::string& v, std::size_t* used = nullptr) { return std::stoi(v, used); };
    auto as_double = [](const std::string& v, std::size_t* used = nullptr) { return std::stod(v, used); };
    // For flags with an optional numeric value (--normalize -16, --denoise 9):
    // true when the next token parses completely as a number. Negative numbers
    // count, so "-16" is a value rather than an unknown option.
    auto next_is_number = [&]() {
        if (i + 1 >= argc) {
            return false;
        }
        const std::string v = argv[i + 1];
        try {
            std::size_t used = 0;
            (void)std::stod(v, &used);
            return used == v.size();
        } catch (const std::exception&) {
            return false;
        }
    };

    for (; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--out-dir") {
            opt.out_dir = need_value("--out-dir");
        } else if (a == "--config") {
            opt.config_path = need_value("--config");
        } else if (a == "--clean") {
            opt.clean = true;
        } else if (a == "--markers-only") {
            opt.clean = false;
        } else if (a == "--cut") {
            const std::string types = need_value("--cut");
            opt.cut = true;
            std::string token;
            std::string lowered = types;
            std::transform(lowered.begin(), lowered.end(), lowered.begin(),
                           [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            std::size_t pos = 0;
            while (pos <= lowered.size()) {
                const std::size_t comma = lowered.find(',', pos);
                token = lowered.substr(pos, comma == std::string::npos ? std::string::npos : comma - pos);
                if (token == "pauses" || token == "pause") opt.cut_pauses = true;
                else if (token == "clicks" || token == "click") opt.cut_clicks = true;
                else if (token == "breaths" || token == "breath") opt.cut_breaths = true;
                else if (token == "fillers" || token == "filler") opt.cut_fillers = opt.fillers = true;
                else if (token == "repeats" || token == "repeat") opt.cut_repeats = opt.fillers = true;
                else if (!token.empty()) {
                    error = "unknown --cut type: " + token + " (use pauses,clicks,breaths,fillers,repeats)";
                    return false;
                }
                if (comma == std::string::npos) break;
                pos = comma + 1;
            }
        } else if (a == "--crossfade-ms") {
            opt.crossfade_ms = need_number("--crossfade-ms", as_double);
        } else if (a == "--cut-accepted") {
            opt.cut = opt.cut_accepted = true;
        } else if (a == "--pause-keep") {
            opt.pause_keep_sec = need_number("--pause-keep", as_double);
        } else if (a == "--no-drift") {
            opt.no_drift = true;
        } else if (a == "--polish") {
            opt.polish = true;
        } else if (a == "--polish-all") {
            opt.polish = opt.polish_all = true;
        } else if (a == "--declip") {
            opt.polish = opt.declip = true;
        } else if (a == "--dehum") {
            opt.polish = opt.dehum = true;
        } else if (a == "--highpass") {
            opt.polish = opt.highpass = true;
        } else if (a == "--repair-clicks") {
            opt.polish = opt.repair_clicks = true;
        } else if (a == "--denoise") {
            opt.polish = opt.denoise = true;
            if (next_is_number()) opt.denoise_db = need_number("--denoise", as_double);
        } else if (a == "--deess") {
            opt.polish = opt.deess = true;
        } else if (a == "--level") {
            opt.polish = opt.level = true;
        } else if (a == "--normalize") {
            opt.polish = opt.normalize = true;
            if (next_is_number()) opt.target_lufs = need_number("--normalize", as_double);
        } else if (a == "--true-peak") {
            opt.true_peak_dbtp = need_number("--true-peak", as_double);
        } else if (a == "--breaths") {
            opt.polish = true;
            opt.breath_mode = need_value("--breaths");
            try {
                (void)audio_core::breath_mode_from_string(opt.breath_mode);
            } catch (const std::exception& ex) {
                error = ex.what();
                return false;
            }
        } else if (a == "--mp3") {
            opt.polish = opt.mp3 = true;
        } else if (a == "--mono") {
            opt.mono = true;
        } else if (a == "--preview") {
            opt.polish = opt.preview = true;
        } else if (a == "--max-minutes") {
            opt.max_minutes = need_number("--max-minutes", as_double);
        } else if (a == "--progress") {
            opt.progress = true;
        } else if (a == "--bitrate") {
            opt.bitrate_kbps = need_number("--bitrate", as_int);
        } else if (a == "--title") {
            opt.meta.title = need_value("--title");
        } else if (a == "--artist") {
            opt.meta.artist = need_value("--artist");
        } else if (a == "--album") {
            opt.meta.album = need_value("--album");
        } else if (a == "--year") {
            opt.meta.year = need_value("--year");
        } else if (a == "--cover") {
            opt.meta.cover_image_path = need_value("--cover");
        } else if (a == "--chapters") {
            opt.chapters_path = need_value("--chapters");
        } else if (a == "--labels") {
            opt.labels = true;
        } else if (a == "--transcribe") {
            opt.transcribe = true;
        } else if (a == "--model") {
            opt.model_path = need_value("--model");
        } else if (a == "--language") {
            opt.language = lowercase(need_value("--language"));
        } else if (a == "--fillers") {
            opt.fillers = true;
        } else if (a == "--asr-prompt") {
            opt.asr_prompt = need_value("--asr-prompt");
        } else if (a == "--no-dtw") {
            opt.no_dtw = true;
        } else if (a == "--threads") {
            opt.asr_threads = need_number("--threads", as_int);
            if (opt.asr_threads < 1 || opt.asr_threads > 64) {
                error = "--threads must be 1 to 64";
                return false;
            }
        } else if (a == "--fillers-like") {
            opt.fillers = opt.fillers_like = true;
        } else if (a == "--export-markers") {
            const std::string formats = need_value("--export-markers");
            if (formats == "all" || formats == "*") {
                opt.export_markers_all = true;
            } else {
                const auto parsed = audio_core::parse_marker_export_formats(formats);
                opt.export_marker_formats.insert(opt.export_marker_formats.end(), parsed.begin(), parsed.end());
            }
        } else if (a == "--once") {
            opt.once = true;
        } else if (a == "--poll-ms") {
            opt.poll_ms = need_number("--poll-ms", as_int);
        } else if (a == "--settle-ms") {
            opt.settle_ms = need_number("--settle-ms", as_int);
        } else if (a == "-r" || a == "--recursive") {
            opt.recursive = true;
        } else if (a == "--force") {
            opt.force = true;
        } else if (a == "--dry-run") {
            opt.dry_run = true;
        } else if (a == "--no-pauses") {
            opt.disable_pauses = true;
        } else if (a == "--no-clicks") {
            opt.disable_clicks = true;
        } else if (a == "--no-breaths") {
            opt.disable_breaths = true;
        } else if (a == "--log-level") {
            opt.log_level = audio_core::log_level_from_string(need_value("--log-level"));
        } else if (a == "--log-file") {
            opt.log_file = need_value("--log-file");
        } else if (a == "-h" || a == "--help") {
            opt.command = "help";
            return true;
        } else if (!a.empty() && a[0] == '-') {
            error = "unknown option: " + a;
            return false;
        } else {
            opt.inputs.push_back(a);
        }
        if (!error.empty()) {
            return false;
        }
    }

    if (opt.transcribe) {
        if (opt.model_path.empty()) {
            opt.model_path = env_or_empty("AUDIO_TOOL_WHISPER_MODEL");
        }
        if (opt.model_path.empty()) {
            error = "--transcribe needs --model <ggml model file> (or AUDIO_TOOL_WHISPER_MODEL); "
                    "download e.g. ggml-base.en.bin from https://huggingface.co/ggerganov/whisper.cpp";
            return false;
        }
        std::error_code ec;
        if (!fs::is_regular_file(fs::u8path(opt.model_path), ec)) {
            error = "whisper model not found: " + opt.model_path;
            return false;
        }
    }
    return true;
}

audio_core::PipelineConfig build_config(const Options& opt) {
    audio_core::PipelineConfig cfg;
    if (!opt.config_path.empty()) {
        cfg = audio_core::PipelineConfig::from_json_file(opt.config_path);
        Logger::instance().info("Loaded config: " + opt.config_path);
    }
    if (opt.disable_pauses) cfg.detect_pauses = false;
    if (opt.disable_clicks) cfg.detect_clicks = false;
    if (opt.disable_breaths) cfg.detect_breaths = false;

    auto& p = cfg.polish;
    if (opt.polish_all) {
        p.declip = p.dehum = p.highpass = p.repair_clicks = p.denoise = p.deess = p.level = p.normalize = true;
    }
    if (opt.declip) p.declip = true;
    if (opt.dehum) p.dehum = true;
    if (opt.highpass) p.highpass = true;
    if (opt.repair_clicks) p.repair_clicks = true;
    if (opt.denoise) p.denoise = true;
    if (opt.deess) p.deess = true;
    if (opt.level) p.level = true;
    if (opt.normalize) p.normalize = true;
    if (!std::isnan(opt.denoise_db)) p.noise.reduction_db = opt.denoise_db;
    if (!std::isnan(opt.target_lufs)) p.loudness.target_lufs = opt.target_lufs;
    if (!std::isnan(opt.true_peak_dbtp)) p.loudness.true_peak_ceiling_dbtp = opt.true_peak_dbtp;
    if (!opt.breath_mode.empty()) p.breath_mode = audio_core::breath_mode_from_string(opt.breath_mode);
    return cfg;
}

struct FileOutcome {
    std::string input;
    bool ok = false;
    bool skipped = false;
    std::string error;
    int total_markers = 0;
    double peak_score = 0.0;
};

// One input file and where its outputs go.
struct Job {
    fs::path input;
    fs::path out_dir;
    std::string stem;
};

bool ends_with(const std::string& s, const std::string& suffix) {
    return s.size() >= suffix.size() && s.compare(s.size() - suffix.size(), suffix.size(), suffix) == 0;
}

std::string local_timestamp() {
    const std::time_t t = std::time(nullptr);
    std::tm tm{};
#ifdef _WIN32
    localtime_s(&tm, &t);
#else
    localtime_r(&t, &tm);
#endif
    char buf[32];
    std::strftime(buf, sizeof(buf), "%Y%m%d-%H%M%S", &tm);
    return buf;
}

// Copies a session file aside before it is overwritten, so review work that
// cannot be carried onto the new detections is never silently destroyed.
fs::path backup_session(const fs::path& session_path, const std::string& stem) {
    const fs::path backup =
        session_path.parent_path() / (stem + ".audiotool." + local_timestamp() + ".bak.json");
    fs::copy_file(session_path, backup, fs::copy_options::overwrite_existing);
    return backup;
}

// Processes a single audio file into job.out_dir using job.stem for every output.
void print_stage(const Options& opt, const std::string& stage) {
    if (opt.progress) {
        std::cout << "@stage " << stage << std::endl;
    }
}

// MP3 only exists at a few sample rates; anything else is resampled to 48 kHz.
void write_mp3(const fs::path& path, const std::vector<std::vector<float>>& channels, int sample_rate,
               const audio_core::PodcastMetadata& meta, const audio_core::Mp3Config& cfg) {
    static constexpr int kRates[] = {8000, 11025, 12000, 16000, 22050, 24000, 32000, 44100, 48000};
    if (std::find(std::begin(kRates), std::end(kRates), sample_rate) != std::end(kRates)) {
        audio_core::export_mp3_channels(path.string(), channels, sample_rate, meta, cfg);
        return;
    }
    std::vector<std::vector<float>> converted;
    for (const auto& c : channels) {
        converted.push_back(audio_core::resample(c, sample_rate, 48000));
    }
    audio_core::export_mp3_channels(path.string(), converted, 48000, meta, cfg);
}

// Peak magnitude per bucket over all channels, for drawing a waveform.
nlohmann::json waveform_peaks(const std::vector<std::vector<float>>& channels, std::size_t buckets) {
    auto out = nlohmann::json::array();
    const std::size_t n = channels.front().size();
    buckets = (std::min)(buckets, n);
    for (std::size_t b = 0; b < buckets; ++b) {
        float peak = 0.0f;
        for (const auto& c : channels) {
            for (std::size_t i = n * b / buckets; i < n * (b + 1) / buckets; ++i) {
                peak = (std::max)(peak, std::isfinite(c[i]) ? std::fabs(c[i]) : 0.0f);
            }
        }
        out.push_back(std::round(peak * 1000.0f) / 1000.0);
    }
    return out;
}

FileOutcome process_file(const Job& job, const audio_core::Pipeline& pipeline, const Options& opt) {
    const fs::path& input = job.input;
    const fs::path& out_dir = job.out_dir;
    const std::string& stem = job.stem;

    FileOutcome outcome;
    outcome.input = input.string();
    Logger& log = Logger::instance();

    try {
        const fs::path in_canon = fs::weakly_canonical(input);

        const fs::path markers_path = out_dir / (stem + ".markers.json");
        const fs::path report_path = out_dir / (stem + ".report.json");
        const fs::path session_path = out_dir / (stem + ".audiotool.json");
        const fs::path cleaned_path = out_dir / (stem + ".cleaned.wav");
        const fs::path edited_path = out_dir / (stem + ".edited.wav");
        const fs::path labels_path = out_dir / (stem + ".labels.txt");
        const fs::path polished_path = out_dir / (stem + ".polished.wav");
        const fs::path mp3_path = out_dir / (stem + ".polished.mp3");
        const fs::path before_path = out_dir / (stem + ".before.mp3");
        const fs::path polished_srt_path = out_dir / (stem + ".polished.srt");
        const fs::path polished_vtt_path = out_dir / (stem + ".polished.vtt");
        const fs::path polished_txt_path = out_dir / (stem + ".polished.txt");
        const fs::path peaks_path = out_dir / (stem + ".peaks.json");
        const fs::path transcript_path = out_dir / (stem + ".transcript.json");
        const fs::path srt_path = out_dir / (stem + ".srt");
        const fs::path vtt_path = out_dir / (stem + ".vtt");
        const fs::path txt_path = out_dir / (stem + ".transcript.txt");

        // Safety: never write any output onto the source file.
        for (const fs::path& outp : {markers_path, report_path, session_path, cleaned_path, edited_path, labels_path,
                                     polished_path, mp3_path, before_path, peaks_path, transcript_path, srt_path,
                                     vtt_path, txt_path}) {
            if (fs::weakly_canonical(outp) == in_canon) {
                outcome.error = "refusing to overwrite source file";
                log.error(input.filename().string() + ": " + outcome.error);
                return outcome;
            }
        }

        if (!opt.force && !opt.dry_run) {
            // Skip only when *every* expected output already exists. Using OR
            // here would let a partial/older run (e.g. markers.json present but
            // the newer .audiotool.json missing) skip forever and never backfill.
            const bool any_missing =
                !fs::exists(markers_path) || !fs::exists(report_path) ||
                !fs::exists(session_path) ||
                (opt.clean && !fs::exists(cleaned_path)) ||
                (opt.cut && !fs::exists(edited_path)) ||
                (opt.labels && !fs::exists(labels_path)) ||
                (opt.polish && !fs::exists(polished_path)) ||
                (opt.mp3 && !fs::exists(mp3_path)) ||
                (opt.preview && (!fs::exists(before_path) || !fs::exists(peaks_path))) ||
                (opt.transcribe && (!fs::exists(transcript_path) || !fs::exists(srt_path) ||
                                    !fs::exists(vtt_path) || !fs::exists(txt_path)));
            if (!any_missing) {
                outcome.skipped = true;
                log.warn(input.filename().string() + ": outputs exist, skipping (use --force)");
                return outcome;
            }
        }

        const auto t0 = std::chrono::steady_clock::now();
        print_stage(opt, "analyze");
        const audio_core::AudioData audio = audio_core::AudioFile::load(input.string(), opt.max_minutes * 60.0);
        auto result = pipeline.analyze(audio, opt.clean);
        const auto t1 = std::chrono::steady_clock::now();
        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(t1 - t0).count();

        outcome.total_markers = static_cast<int>(result.markers.all().size());
        outcome.peak_score = result.peak_score;

        log.info(input.filename().string() + ": " + std::to_string(result.duration_sec) + "s, " +
                 std::to_string(result.pause_count) + " pauses, " +
                 std::to_string(result.click_count) + " clicks, " +
                 std::to_string(result.breath_count) + " breaths (" + std::to_string(ms) + " ms)");
        if (audio.source_channels > 1) {
            log.debug(input.filename().string() + ": " + std::to_string(audio.source_channels) +
                      " channels mixed down to mono for analysis");
        }

        if (opt.dry_run) {
            log.info(input.filename().string() + ": dry-run, no files written");
            outcome.ok = true;
            return outcome;
        }

        fs::create_directories(out_dir);

        // Transcript: reuse <stem>.transcript.json when present (transcription
        // is the slow step) unless --force, else run whisper if --transcribe.
        std::optional<audio_core::Transcript> transcript;
        bool fresh_transcript = false;
        if (opt.transcribe || opt.fillers) {
            if (fs::exists(transcript_path) && !(opt.transcribe && opt.force)) {
                transcript = audio_core::load_transcript_json(transcript_path.string());
                log.info(input.filename().string() + ": using existing " + transcript_path.filename().string());
            } else if (opt.transcribe) {
                audio_core::TranscribeConfig tcfg;
                tcfg.model_path = opt.model_path;
                tcfg.language = opt.language;
                tcfg.dtw_timestamps = !opt.no_dtw;
                tcfg.threads = opt.asr_threads;
                if (opt.asr_prompt) {
                    tcfg.initial_prompt = *opt.asr_prompt;
                }
                print_stage(opt, "transcribe");
                const auto t2 = std::chrono::steady_clock::now();
                int last_decile = -1;
                const std::string name = input.filename().string();
                transcript = audio_core::transcribe(audio.samples, audio.sample_rate, tcfg, [&](float p) {
                    const int decile = static_cast<int>(p * 10.0f);
                    if (decile != last_decile && decile < 10) {
                        last_decile = decile;
                        log.info(name + ": transcribing " + std::to_string(decile * 10) + "%");
                    }
                });
                fresh_transcript = true;
                const auto tms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                     std::chrono::steady_clock::now() - t2).count();
                log.info(name + ": transcribed " + std::to_string(audio_core::word_count(*transcript)) +
                         " words [" + transcript->language + "] (" + std::to_string(tms) + " ms, " +
                         fs::path(opt.model_path).filename().string() + ")");
            } else {
                throw std::runtime_error("--fillers needs a transcript: add --transcribe --model <file> (no " +
                                         transcript_path.filename().string() + " found)");
            }
        }

        nlohmann::json transcript_report;
        if (transcript) {
            if (fresh_transcript) {
                audio_core::save_transcript_json(transcript_path.string(), *transcript);
                log.debug("wrote " + transcript_path.string());
            }
            if (opt.transcribe) {
                audio_core::save_srt(srt_path.string(), *transcript);
                audio_core::save_vtt(vtt_path.string(), *transcript);
                audio_core::save_plain_text(txt_path.string(), *transcript);
                log.debug("wrote captions + text for " + stem);
            }
            const double minutes = result.duration_sec / 60.0;
            transcript_report = {
                {"language", transcript->language},
                {"segments", transcript->segments.size()},
                {"word_count", audio_core::word_count(*transcript)},
                {"words_per_minute", minutes > 0.0 ? audio_core::word_count(*transcript) / minutes : 0.0},
            };
            if (fresh_transcript) {
                transcript_report["model"] = fs::path(opt.model_path).filename().string();
            }
        }

        if (opt.fillers && transcript) {
            audio_core::FillerConfig fcfg;
            fcfg.detect_like = opt.fillers_like;
            const auto disfluencies =
                audio_core::detect_fillers(*transcript, audio.samples, audio.sample_rate, fcfg);
            result.markers.merge(disfluencies);
            result.markers.sort_by_time();
            audio_core::update_marker_counts(result);
            outcome.total_markers = static_cast<int>(result.markers.all().size());

            const double minutes = result.duration_sec / 60.0;
            transcript_report["filler_count"] = result.filler_count;
            transcript_report["repeat_count"] = result.repeat_count;
            transcript_report["fillers_per_minute"] = minutes > 0.0 ? result.filler_count / minutes : 0.0;
            transcript_report["repeats_per_minute"] = minutes > 0.0 ? result.repeat_count / minutes : 0.0;
            std::map<std::string, int> by_word;
            for (const auto& m : disfluencies) {
                if (m.type == audio_core::MarkerType::Filler) {
                    ++by_word[m.label];
                }
            }
            transcript_report["fillers_by_word"] = by_word;
            log.info(input.filename().string() + ": " + std::to_string(result.filler_count) + " fillers, " +
                     std::to_string(result.repeat_count) + " repeats");
        }

        // Build the session, carrying over any human accept/reject decisions
        // from a prior run so re-processing honors them in every export.
        auto session = audio_core::make_session(input.string(), result, audio.sample_rate,
                                                pipeline.config());
        if (fs::exists(session_path)) {
            try {
                const auto prior = audio_core::load_session_json(session_path.string());
                int unmatched = 0;
                const int carried = audio_core::merge_decisions(session, prior, &unmatched);
                if (carried > 0) {
                    log.info(input.filename().string() + ": carried " + std::to_string(carried) +
                             " prior review decision(s)");
                }
                if (unmatched > 0) {
                    const auto backup = backup_session(session_path, stem);
                    log.warn(input.filename().string() + ": " + std::to_string(unmatched) +
                             " reviewed marker(s) no longer match a detection; previous session saved as " +
                             backup.filename().string());
                }
            } catch (const std::exception& ex) {
                std::string where;
                try {
                    where = "; kept a copy as " + backup_session(session_path, stem).filename().string();
                } catch (const std::exception&) {
                }
                log.warn(session_path.filename().string() + ": ignoring unreadable prior session (" +
                         std::string(ex.what()) + ")" + where);
            }
        }

        // Exports reflect the review-filtered set. On a fresh run all markers are
        // Pending (none rejected), so this is identical to the full detected set.
        const auto review_markers = audio_core::exportable_markers(session);
        const bool has_rejections = review_markers.size() != result.markers.all().size();

        audio_core::EditConfig edit;
        edit.cut_pauses = opt.cut_pauses;
        edit.cut_clicks = opt.cut_clicks;
        edit.cut_breaths = opt.cut_breaths;
        edit.cut_fillers = opt.cut_fillers;
        edit.cut_repeats = opt.cut_repeats;
        edit.crossfade_ms = opt.crossfade_ms;
        edit.pause_keep_sec = opt.pause_keep_sec;
        if (opt.cut_accepted) {
            for (const auto& item : session.markers) {
                if (item.decision == audio_core::ReviewDecision::Accepted) {
                    edit.forced.push_back(item.marker);
                }
            }
        }

        nlohmann::json polish_report;
        if (opt.polish) {
            const auto t2 = std::chrono::steady_clock::now();
            std::vector<std::vector<float>> source;
            if (audio.source_channels == 2 && !opt.mono) {
                source = audio_core::AudioFile::load_channels(input.string(), opt.max_minutes * 60.0).channels;
            } else {
                source.push_back(audio.samples);
            }
            nlohmann::json peaks;
            if (opt.preview) {
                print_stage(opt, "preview");
                audio_core::PodcastMetadata meta;
                meta.title = stem + " (before)";
                audio_core::Mp3Config mp3cfg;
                mp3cfg.bitrate_kbps = 128;
                write_mp3(before_path, source, audio.sample_rate, meta, mp3cfg);
                peaks["before"] = waveform_peaks(source, 2000);
            }
            const auto polished = audio_core::polish_channels(
                std::move(source), audio.sample_rate, review_markers, pipeline.config().polish,
                pipeline.config().clean, opt.cut ? &edit : nullptr,
                [&](const std::string& stage) { print_stage(opt, stage); });
            print_stage(opt, "save");
            polish_report = polished.report.to_json();
            polish_report["channels"] = polished.channels.size();
            if (transcript) {
                // Captions that match the polished audio, after any cuts.
                const auto edited = audio_core::remap_transcript(*transcript, polished.report.removed);
                audio_core::save_srt(polished_srt_path.string(), edited);
                audio_core::save_vtt(polished_vtt_path.string(), edited);
                audio_core::save_plain_text(polished_txt_path.string(), edited);
            }
            audio_core::AudioFile::save_channels(polished_path.string(), polished.channels, audio.sample_rate);
            if (opt.preview) {
                peaks["after"] = waveform_peaks(polished.channels, 2000);
                std::ofstream out(peaks_path);
                if (!(out << peaks.dump())) {
                    throw std::runtime_error("Failed to write " + peaks_path.string());
                }
            }
            const auto& rep = polished.report;
            std::string stages;
            for (const auto& st : rep.stages_run) {
                stages += (stages.empty() ? "" : ",") + st;
            }
            const auto pms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                 std::chrono::steady_clock::now() - t2).count();
            char lufs[96];
            std::snprintf(lufs, sizeof(lufs), "%.1f LUFS / %.1f dBTP -> %.1f LUFS / %.1f dBTP",
                          rep.loudness_before.integrated_lufs, rep.loudness_before.true_peak_dbtp,
                          rep.loudness_after.integrated_lufs, rep.loudness_after.true_peak_dbtp);
            log.info(input.filename().string() + ": polished [" + (stages.empty() ? "no stages" : stages) +
                     "] " + lufs + " (" + std::to_string(pms) + " ms)");
            log.debug("wrote " + polished_path.string());

            if (opt.mp3) {
                audio_core::PodcastMetadata meta = opt.meta;
                if (meta.title.empty()) {
                    meta.title = stem;
                }
                if (!opt.chapters_path.empty()) {
                    meta.chapters = audio_core::load_chapters(opt.chapters_path);
                }
                audio_core::Mp3Config mp3cfg;
                if (opt.bitrate_kbps > 0) {
                    mp3cfg.bitrate_kbps = opt.bitrate_kbps;
                }
                write_mp3(mp3_path, polished.channels, audio.sample_rate, meta, mp3cfg);
                log.debug("wrote " + mp3_path.string());
            }
        }

        audio_core::Markers review_json;
        review_json.merge(review_markers);
        review_json.save_json(markers_path.string());
        audio_core::save_report_json(report_path.string(), input.string(), result, polish_report,
                                     transcript_report);
        audio_core::save_session_json(session_path.string(), session);
        log.debug("wrote " + markers_path.string());
        log.debug("wrote " + report_path.string());
        log.debug("wrote " + session_path.string());

        if (opt.labels) {
            review_json.save_audacity_labels(labels_path.string());
            log.debug("wrote " + labels_path.string());
        }

        if (opt.export_markers_all) {
            audio_core::export_all_marker_formats(out_dir.string(), stem, review_markers,
                                                  result.duration_sec, audio.sample_rate);
            log.debug("wrote pro-editor marker sidecars for " + stem);
        } else if (!opt.export_marker_formats.empty()) {
            for (const auto fmt : opt.export_marker_formats) {
                audio_core::export_markers(fmt, (out_dir / stem).string(), review_markers,
                                           result.duration_sec, audio.sample_rate);
            }
            log.debug("wrote selected marker exports for " + stem);
        }

        if (opt.clean) {
            // Re-clean over the non-rejected markers if any were rejected, so a
            // rejected region is not attenuated in the exported audio.
            if (has_rejections) {
                const auto cleaned = audio_core::SpectralCleaner{}.clean(
                    audio.samples, audio.sample_rate, review_markers, pipeline.config().clean);
                audio_core::AudioFile::save_mono(cleaned_path.string(), cleaned, audio.sample_rate);
            } else {
                audio_core::AudioFile::save_mono(cleaned_path.string(), result.cleaned, audio.sample_rate);
            }
            log.debug("wrote " + cleaned_path.string());
        }

        if (opt.cut) {
            const auto edited = audio_core::apply_cuts(audio.samples, audio.sample_rate,
                                                       review_markers, edit);
            audio_core::AudioFile::save_mono(edited_path.string(), edited.samples, audio.sample_rate);
            log.info(input.filename().string() + ": cut " + std::to_string(edited.regions_cut) +
                     " region(s), removed " + std::to_string(edited.removed_sec) + "s (" +
                     std::to_string(edited.original_sec) + "s -> " + std::to_string(edited.edited_sec) + "s)");
            log.debug("wrote " + edited_path.string());
        }

        outcome.ok = true;
    } catch (const std::exception& ex) {
        outcome.error = ex.what();
        log.error(input.filename().string() + ": " + outcome.error);
    }
    return outcome;
}

fs::path resolve_out_dir(const Options& opt, const fs::path& default_parent) {
    if (!opt.out_dir.empty()) {
        return fs::path(opt.out_dir);
    }
    return default_parent / "audio-tool-out";
}

// Assigns every input an output folder and stem. With a root (batch/watch),
// subfolders are mirrored under out_dir so a/ep1.wav and b/ep1.wav no longer
// write the same files. Inputs that would still share a stem in one output
// folder (ep1.wav + ep1.mp3) get the extension appended: ep1_wav, ep1_mp3.
std::vector<Job> plan_jobs(const std::vector<fs::path>& inputs, const fs::path& root, const fs::path& out_dir) {
    std::vector<Job> jobs;
    jobs.reserve(inputs.size());
    for (const auto& in : inputs) {
        Job job;
        job.input = in;
        job.out_dir = out_dir;
        if (!root.empty()) {
            std::error_code ec;
            const fs::path rel = fs::relative(in.parent_path(), root, ec);
            if (!ec && !rel.empty() && rel != "." && *rel.begin() != "..") {
                job.out_dir = out_dir / rel;
            }
        }
        job.stem = in.stem().string();
        jobs.push_back(std::move(job));
    }

    std::map<std::string, int> counts;
    auto key_of = [](const Job& j) { return lowercase((j.out_dir / j.stem).generic_string()); };
    for (const auto& j : jobs) {
        ++counts[key_of(j)];
    }
    for (auto& j : jobs) {
        if (counts[key_of(j)] > 1) {
            std::string ext = j.input.extension().string();
            if (!ext.empty() && ext.front() == '.') {
                ext.erase(0, 1);
            }
            j.stem += "_" + lowercase(ext);
        }
    }
    return jobs;
}

// Lists audio files under root. Never descends into exclude_dir (the output
// folder, which may sit inside root), and ignores this tool's own rendered WAVs
// when they live in exclude_dir, so outputs are never fed back in as inputs.
// Filesystem errors (permission denied, files vanishing mid-scan) are logged
// and skipped rather than thrown.
std::vector<fs::path> collect_audio_files(const fs::path& root, bool recursive, const fs::path& exclude_dir) {
    Logger& log = Logger::instance();
    std::vector<fs::path> files;
    std::error_code ec;
    const fs::path root_canon = fs::weakly_canonical(root, ec);
    fs::path excl;
    if (!exclude_dir.empty()) {
        excl = fs::weakly_canonical(exclude_dir, ec);
    }

    auto is_own_output = [&](const fs::path& p) {
        if (excl.empty()) {
            return false;
        }
        const std::string name = lowercase(p.filename().string());
        if (!ends_with(name, ".cleaned.wav") && !ends_with(name, ".edited.wav")) {
            return false;
        }
        std::error_code e2;
        return fs::weakly_canonical(p.parent_path(), e2) == excl;
    };

    auto consider = [&](const fs::directory_entry& e) {
        std::error_code e2;
        if (e.is_regular_file(e2) && is_audio_file(e.path()) && !is_own_output(e.path())) {
            files.push_back(e.path());
        }
    };

    if (recursive) {
        fs::recursive_directory_iterator it(root, fs::directory_options::skip_permission_denied, ec);
        const fs::recursive_directory_iterator end;
        for (; !ec && it != end; it.increment(ec)) {
            std::error_code e2;
            if (it->is_directory(e2)) {
                if (!excl.empty() && excl != root_canon && fs::weakly_canonical(it->path(), e2) == excl) {
                    it.disable_recursion_pending();
                }
                continue;
            }
            consider(*it);
        }
    } else {
        fs::directory_iterator it(root, fs::directory_options::skip_permission_denied, ec);
        const fs::directory_iterator end;
        for (; !ec && it != end; it.increment(ec)) {
            consider(*it);
        }
    }
    if (ec) {
        log.warn("scan of " + root.string() + " stopped early: " + ec.message());
    }
    std::sort(files.begin(), files.end());
    return files;
}

int run_analyze(const Options& opt) {
    Logger& log = Logger::instance();
    if (opt.inputs.empty()) {
        log.error("analyze: no input files given");
        return 2;
    }

    const audio_core::Pipeline pipeline(build_config(opt));
    int failures = 0;

    // Group inputs by output folder so same-stem inputs sharing a folder are
    // disambiguated rather than overwriting each other.
    std::map<std::string, std::pair<fs::path, std::vector<fs::path>>> by_out;
    for (const auto& in : opt.inputs) {
        const fs::path input(in);
        if (!fs::exists(input)) {
            log.error("not found: " + in);
            ++failures;
            continue;
        }
        const fs::path out_dir = resolve_out_dir(opt, input.parent_path());
        auto& slot = by_out[lowercase(fs::weakly_canonical(out_dir).generic_string())];
        slot.first = out_dir;
        slot.second.push_back(input);
    }

    for (const auto& [key, group] : by_out) {
        for (const auto& job : plan_jobs(group.second, {}, group.first)) {
            const auto outcome = process_file(job, pipeline, opt);
            if (!outcome.ok && !outcome.skipped) {
                ++failures;
            }
        }
    }

    return failures == 0 ? 0 : 1;
}

int run_batch(const Options& opt) {
    Logger& log = Logger::instance();
    if (opt.inputs.empty()) {
        log.error("batch: no input folder given");
        return 2;
    }

    const audio_core::Pipeline pipeline(build_config(opt));
    bool any_failed = false;

    for (const auto& in : opt.inputs) {
        const fs::path root(in);
        if (!fs::exists(root) || !fs::is_directory(root)) {
            log.error("not a folder: " + in);
            any_failed = true;
            continue;
        }

        const auto t0 = std::chrono::steady_clock::now();
        const fs::path out_dir = resolve_out_dir(opt, root);
        if (!opt.dry_run) {
            fs::create_directories(out_dir);
        }

        const auto files = collect_audio_files(root, opt.recursive, out_dir);
        log.info("Found " + std::to_string(files.size()) + " audio file(s) in " + root.string());

        // Outcomes are per input folder so each batch-summary.json only
        // describes the files written next to it.
        std::vector<FileOutcome> outcomes;
        for (const auto& job : plan_jobs(files, opt.recursive ? root : fs::path{}, out_dir)) {
            outcomes.push_back(process_file(job, pipeline, opt));
        }

        int ok = 0, skipped = 0, failed = 0;
        nlohmann::json files_json = nlohmann::json::array();
        for (const auto& o : outcomes) {
            if (o.ok) ++ok;
            else if (o.skipped) ++skipped;
            else ++failed;
            files_json.push_back({
                {"input", o.input},
                {"ok", o.ok},
                {"skipped", o.skipped},
                {"error", o.error},
                {"total_markers", o.total_markers},
                {"peak_composite_score", o.peak_score},
            });
        }
        if (failed > 0) {
            any_failed = true;
        }

        if (!opt.dry_run) {
            const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                                     std::chrono::steady_clock::now() - t0)
                                     .count();
            nlohmann::json summary{
                {"root", root.string()},
                {"processed", ok},
                {"skipped", skipped},
                {"failed", failed},
                {"total", static_cast<int>(outcomes.size())},
                {"elapsed_ms", elapsed},
                {"files", files_json},
            };
            const fs::path summary_path = out_dir / "batch-summary.json";
            std::ofstream out(summary_path);
            out << summary.dump(2);
            if (!out) {
                log.warn("could not write " + summary_path.string());
            }
            log.info("Summary: " + std::to_string(ok) + " ok, " + std::to_string(skipped) +
                     " skipped, " + std::to_string(failed) + " failed -> " + summary_path.string());
        }
    }

    return any_failed ? 1 : 0;
}

nlohmann::json load_watch_state(const fs::path& path) {
    if (!fs::exists(path)) {
        return nlohmann::json::object();
    }
    std::ifstream in(path);
    if (!in) {
        return nlohmann::json::object();
    }
    return nlohmann::json::parse(in, nullptr, false);
}

void save_watch_state(const fs::path& path, const nlohmann::json& state) {
    std::ofstream out(path);
    out << state.dump(2);
    if (!out) {
        Logger::instance().warn("watch: could not write " + path.string());
    }
}

long long write_stamp(const fs::path& path) {
    return fs::last_write_time(path).time_since_epoch().count();
}

// A file counts as settled once it has gone untouched for at least settle_ms.
// settle_ms <= 0 means "no wait"; run_watch only allows that for one-shot scans
// (--once), where files are expected to already be complete.
bool file_is_settled(const fs::path& path, int settle_ms) {
    if (settle_ms <= 0) {
        return true;
    }
    const auto age = fs::file_time_type::clock::now() - fs::last_write_time(path);
    return std::chrono::duration_cast<std::chrono::milliseconds>(age).count() >= settle_ms;
}

int run_watch(const Options& opt) {
    Logger& log = Logger::instance();
    if (opt.inputs.empty()) {
        log.error("watch: no input folder given");
        return 2;
    }

    const fs::path root(opt.inputs.front());
    if (!fs::exists(root) || !fs::is_directory(root)) {
        log.error("watch: not a folder: " + root.string());
        return 2;
    }

    Options process_opt = opt;
    process_opt.force = true;
    if (!process_opt.export_markers_all && process_opt.export_marker_formats.empty() && !process_opt.labels) {
        process_opt.export_markers_all = true;
    }

    // In continuous watch mode a zero settle window would let us grab files that
    // are still being copied in. Only honor --settle-ms 0 for one-shot scans
    // (--once), where the caller guarantees the files are already complete.
    if (!process_opt.once && process_opt.settle_ms <= 0) {
        constexpr int kMinContinuousSettleMs = 500;
        log.warn("watch: --settle-ms <= 0 is unsafe in continuous mode; using " +
                 std::to_string(kMinContinuousSettleMs) + " ms (use --once for an immediate one-shot scan)");
        process_opt.settle_ms = kMinContinuousSettleMs;
    }

    const fs::path out_dir = resolve_out_dir(process_opt, root);
    if (!process_opt.dry_run) {
        fs::create_directories(out_dir);
    }
    const fs::path state_path = out_dir / "watch-state.json";
    nlohmann::json state = load_watch_state(state_path);
    if (!state.is_object()) {
        state = nlohmann::json::object();
    }

    const audio_core::Pipeline pipeline(build_config(process_opt));
    log.info("Watching " + root.string() + " -> " + out_dir.string());
    log.info("Settle " + std::to_string(process_opt.settle_ms) + " ms, poll " +
             std::to_string(process_opt.poll_ms) + " ms");

    int failures = 0;
    do {
        const auto files = collect_audio_files(root, process_opt.recursive, out_dir);
        for (const auto& job : plan_jobs(files, process_opt.recursive ? root : fs::path{}, out_dir)) {
            // A file can be renamed, deleted or locked between the scan and
            // here. Treat that as "not ready" and look again next poll instead
            // of letting a filesystem_error end the watcher.
            try {
                if (!file_is_settled(job.input, process_opt.settle_ms)) {
                    continue;
                }
                const fs::path canon = fs::weakly_canonical(job.input);
                const std::string key = canon.string();
                const long long stamp = write_stamp(canon);
                // Skip only if this exact version was already processed successfully.
                // A prior failure (ok=false, not skipped) must be retried, otherwise
                // a transient error would permanently strand the file until its mtime
                // changes.
                if (state.contains(key)) {
                    const auto& entry = state.at(key);
                    const bool done = entry.value("ok", false) || entry.value("skipped", false);
                    if (done && entry.value("stamp", 0LL) == stamp) {
                        continue;
                    }
                }

                log.info("watch: processing " + job.input.filename().string());
                Job canon_job = job;
                canon_job.input = canon;
                auto outcome = process_file(canon_job, pipeline, process_opt);
                state[key] = {
                    {"stamp", stamp},
                    {"last_seen", std::chrono::duration_cast<std::chrono::seconds>(
                                      std::chrono::system_clock::now().time_since_epoch())
                                      .count()},
                    {"ok", outcome.ok},
                    {"skipped", outcome.skipped},
                    {"error", outcome.error},
                };
                if (!process_opt.dry_run) {
                    save_watch_state(state_path, state);
                }
                if (!outcome.ok && !outcome.skipped) {
                    ++failures;
                }
            } catch (const std::exception& ex) {
                log.warn("watch: " + job.input.filename().string() + ": " + ex.what() + " (will retry)");
            }
        }

        if (process_opt.once) {
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds((std::max)(100, process_opt.poll_ms)));
    } while (true);

    return failures == 0 ? 0 : 1;
}

// Aligns each track to the reference timeline. Outputs share the reference's
// sample rate and length so they drop straight into a multitrack session.
int run_sync(const Options& opt) {
    Logger& log = Logger::instance();
    if (opt.inputs.size() < 2) {
        log.error("sync: need a reference file and at least one track");
        return 2;
    }
    try {
        const fs::path ref_path(opt.inputs.front());
        const fs::path out_dir = resolve_out_dir(opt, ref_path.parent_path());
        const auto ref = audio_core::AudioFile::load(ref_path.string());
        const double ref_sec = static_cast<double>(ref.samples.size()) / ref.sample_rate;
        log.info("reference: " + ref_path.filename().string() + " (" + std::to_string(ref_sec) + "s, " +
                 std::to_string(ref.sample_rate) + " Hz)");

        audio_core::SyncConfig cfg;
        cfg.estimate_drift = !opt.no_drift;
        // Short files still get enough measurement points for a drift fit.
        cfg.hop_sec = std::clamp(ref_sec / 20.0, cfg.window_sec, cfg.hop_sec);

        nlohmann::json report{{"reference", ref_path.string()},
                              {"sample_rate", ref.sample_rate},
                              {"duration_sec", ref_sec},
                              {"tracks", nlohmann::json::array()}};
        int failures = 0;
        for (std::size_t i = 1; i < opt.inputs.size(); ++i) {
            const fs::path track_path(opt.inputs[i]);
            try {
                const auto track = audio_core::AudioFile::load(track_path.string());
                const auto at_ref_rate =
                    audio_core::resample_to(track.samples, track.sample_rate, ref.sample_rate);
                const auto r = audio_core::estimate_sync(ref.samples, at_ref_rate, ref.sample_rate, cfg);

                char line[192];
                std::snprintf(line, sizeof(line),
                              "offset %+.4f s, drift %+.1f ppm (%+.1f ms/hour), %d anchors, residual %.2f ms",
                              r.offset_sec, r.drift_ppm, r.drift_ppm * 3.6, r.anchors_used, r.residual_ms);
                if (r.reliable) {
                    log.info(track_path.filename().string() + ": " + line);
                } else {
                    log.warn(track_path.filename().string() + ": low-confidence alignment (" + line +
                             ") - check that this track is audible in the reference recording");
                }

                nlohmann::json anchors = nlohmann::json::array();
                for (const auto& an : r.anchors) {
                    anchors.push_back({{"ref_sec", an.ref_sec},
                                       {"offset_sec", an.offset_sec},
                                       {"confidence", an.confidence},
                                       {"used", an.used}});
                }
                const fs::path out_path = out_dir / (track_path.stem().string() + ".synced.wav");
                report["tracks"].push_back({{"input", track_path.string()},
                                            {"output", out_path.string()},
                                            {"offset_sec", r.offset_sec},
                                            {"drift_ppm", r.drift_ppm},
                                            {"coarse_offset_sec", r.coarse_offset_sec},
                                            {"residual_ms", r.residual_ms},
                                            {"anchors_used", r.anchors_used},
                                            {"reliable", r.reliable},
                                            {"anchors", anchors}});
                if (opt.dry_run) {
                    continue;
                }
                if (fs::exists(out_path) && !opt.force) {
                    log.warn(out_path.filename().string() + " exists, skipping (use --force)");
                    continue;
                }
                if (fs::weakly_canonical(out_path) == fs::weakly_canonical(track_path)) {
                    throw std::runtime_error("refusing to overwrite source file");
                }
                fs::create_directories(out_dir);
                // Render from the original-rate track so the audio is interpolated only once.
                const auto aligned = audio_core::apply_sync(track.samples, track.sample_rate, r,
                                                            ref.samples.size(), ref.sample_rate);
                audio_core::AudioFile::save_mono(out_path.string(), aligned, ref.sample_rate);
                log.debug("wrote " + out_path.string());
            } catch (const std::exception& ex) {
                log.error(track_path.filename().string() + ": " + ex.what());
                ++failures;
            }
        }
        if (!opt.dry_run) {
            fs::create_directories(out_dir);
            std::ofstream(out_dir / "sync-report.json") << report.dump(2);
        }
        return failures == 0 ? 0 : 1;
    } catch (const std::exception& ex) {
        log.error(std::string("sync: ") + ex.what());
        return 3;
    }
}

// Re-encodes a finished WAV as a tagged MP3, so changing the title, cover or
// chapters does not need the whole chain again.
int run_publish(const Options& opt) {
    Logger& log = Logger::instance();
    if (opt.inputs.size() != 1) {
        log.error("publish: give exactly one audio file");
        return 2;
    }
    try {
        const fs::path input(opt.inputs.front());
        const fs::path out_dir = resolve_out_dir(opt, input.parent_path());
        fs::create_directories(out_dir);
        const fs::path out = out_dir / (input.stem().string() + ".mp3");
        if (fs::weakly_canonical(out) == fs::weakly_canonical(input)) {
            log.error("publish: refusing to overwrite the source file");
            return 2;
        }
        const auto audio = audio_core::AudioFile::load_channels(input.string(), opt.max_minutes * 60.0);
        audio_core::PodcastMetadata meta = opt.meta;
        if (meta.title.empty()) {
            meta.title = input.stem().string();
        }
        if (!opt.chapters_path.empty()) {
            meta.chapters = audio_core::load_chapters(opt.chapters_path);
        }
        audio_core::Mp3Config cfg;
        if (opt.bitrate_kbps > 0) {
            cfg.bitrate_kbps = opt.bitrate_kbps;
        }
        print_stage(opt, "publish");
        write_mp3(out, audio.channels, audio.sample_rate, meta, cfg);
        log.info("wrote " + out.string());
        return 0;
    } catch (const std::exception& ex) {
        log.error(std::string("publish: ") + ex.what());
        return 1;
    }
}

int run_init_config(const Options& opt) {
    Logger& log = Logger::instance();
    if (opt.inputs.empty()) {
        log.error("init-config: no output path given");
        return 2;
    }
    try {
        audio_core::PipelineConfig cfg;
        cfg.to_json_file(opt.inputs.front());
        log.info("Wrote default config to " + opt.inputs.front());
        return 0;
    } catch (const std::exception& ex) {
        log.error(ex.what());
        return 3;
    }
}

}  // namespace

int run_main(int argc, char** argv) {
    Options opt;
    std::string error;
    if (!parse_args(argc, argv, opt, error)) {
        if (!error.empty()) {
            std::cerr << "Error: " << error << "\n\n";
        }
        print_usage();
        return 2;
    }

    Logger& log = Logger::instance();
    log.set_level(opt.log_level);
    if (!opt.log_file.empty() && !log.set_file(opt.log_file)) {
        std::cerr << "Warning: could not open log file: " << opt.log_file << "\n";
    }

    if (opt.command == "help") {
        print_usage();
        return 0;
    }
    if (opt.command == "analyze") {
        return run_analyze(opt);
    }
    if (opt.command == "batch") {
        return run_batch(opt);
    }
    if (opt.command == "watch") {
        return run_watch(opt);
    }
    if (opt.command == "init-config") {
        return run_init_config(opt);
    }
    if (opt.command == "sync") {
        return run_sync(opt);
    }
    if (opt.command == "publish") {
        return run_publish(opt);
    }

    std::cerr << "Error: unknown command '" << opt.command << "'\n\n";
    print_usage();
    return 2;
}

int main(int argc, char** argv) {
#ifdef _WIN32
    // The manifest makes narrow strings UTF-8; make the console agree so
    // non-ASCII file names in log lines print correctly.
    SetConsoleOutputCP(CP_UTF8);
#endif
    try {
        return run_main(argc, argv);
    } catch (const std::exception& ex) {
        // An unparseable --config, an unknown --export-markers format and
        // similar used to escape as an uncaught exception.
        std::cerr << "Error: " << ex.what() << "\n";
        return 3;
    }
}
