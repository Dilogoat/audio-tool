#pragma once

#include "WavePeaks.hpp"

#include "audio_core/AudioFile.hpp"
#include "audio_core/CompositeScore.hpp"
#include "audio_core/Editor.hpp"
#include "audio_core/Fillers.hpp"
#include "audio_core/MarkerExports.hpp"
#include "audio_core/Markers.hpp"
#include "audio_core/Pipeline.hpp"
#include "audio_core/PodcastExport.hpp"
#include "audio_core/RmsAnalyzer.hpp"
#include "audio_core/Session.hpp"
#include "audio_core/SpectralCleaner.hpp"
#include "audio_core/Stft.hpp"
#include "audio_core/Sync.hpp"
#include "audio_core/Transcript.hpp"
#include "audio_core/detectors/BreathDetector.hpp"
#include "audio_core/detectors/PauseDetector.hpp"
#include "audio_core/detectors/TransientDetector.hpp"

#include <atomic>
#include <cstdint>
#include <memory>
#include <optional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

struct GLFWwindow;

// Command-line options of the desktop app. Everything here is optional; the
// screenshot options are a hidden debug aid that renders a few frames
// off-screen, writes a PNG and exits without ever showing a window.
struct LaunchOptions {
    std::string open_path;        // --open <audio>
    std::string session_path;     // --session <file.audiotool.json>
    std::string transcript_path;  // --transcript <file.transcript.json>
    std::vector<std::string> sync_paths;  // --sync <ref> <track...>
    bool analyze = false;         // --analyze (run Analyze after --open)
    bool polish = false;          // --polish  (Recommended chain + render, implies --analyze)
    bool fillers = false;         // --fillers (add transcript fillers to review)
    std::string tab;              // --tab review|polish|transcript|sync
    int select_marker = -1;       // --select <index>
    bool mp3_dialog = false;      // --mp3-dialog
    std::string screenshot_path;  // --screenshot <png>
    int width = 1440;             // --size WxH
    int height = 900;
    float scale = 0.0f;           // --scale <dpi factor>; 0 = monitor
};

class App {
public:
    explicit App(LaunchOptions options = {});
    ~App();

    bool init();
    void run();
    void shutdown();

    enum class Workspace { Review, Polish, Transcript, Sync };

private:
    struct UiSnapshot;

    // Frame / chrome.
    void process_frame();
    void render_ui();
    void render_menu_bar(const UiSnapshot& snap);
    void render_toolbar(const UiSnapshot& snap);
    void render_status_bar(const UiSnapshot& snap);
    void render_shortcuts_popup();
    void handle_shortcuts(const UiSnapshot& snap);
    void update_dpi();
    bool screenshot_tick();

    // Review workspace.
    void render_review(const UiSnapshot& snap);
    void render_marker_panel(const UiSnapshot& snap);
    void render_marker_card(const UiSnapshot& snap);
    void render_detector_settings();
    void render_timeline(const UiSnapshot& snap);
    void render_review_footer(const UiSnapshot& snap);
    void select_marker(int index, double duration, bool seek = true);
    std::vector<int> visible_marker_indices(const UiSnapshot& snap) const;
    void request_decision(int index, audio_core::ReviewDecision decision);

    // Polish workspace.
    void render_polish(const UiSnapshot& snap);
    void render_stage_strip(const UiSnapshot& snap);
    void render_stage_settings(const UiSnapshot& snap);
    void render_loudness_card(const UiSnapshot& snap);
    void render_polish_footer(const UiSnapshot& snap);
    void render_mp3_popup(const UiSnapshot& snap);
    void open_mp3_dialog();
    void run_polish();
    void export_polished_wav();
    void export_polished_mp3();
    // Writes the polished render as WAV, or as MP3 when meta is given, on the
    // polish worker. Stereo sources are rendered again in stereo first.
    void run_export(const std::string& path, std::optional<std::pair<audio_core::PodcastMetadata, audio_core::Mp3Config>> mp3);
    nlohmann::json polish_signature() const;
    void reset_polish_state();  // callers hold data_mutex_

    // Transcript workspace.
    void render_transcript(const UiSnapshot& snap);
    void render_transcript_empty(const UiSnapshot& snap);
    void render_filler_panel(const UiSnapshot& snap);
    void render_caption_card();
    void render_word_lane(const UiSnapshot& snap);
    void render_transcript_text(const UiSnapshot& snap);
    bool load_transcript(const std::string& path, bool quiet);
    void autodetect_transcript(const std::string& extra_dir = {});
    void rebuild_filler_hits();
    void add_fillers_to_review();
    void export_captions();
    // Review marker created from filler hit `hit` (best overlap), or -1.
    int marker_for_hit(const UiSnapshot& snap, int hit) const;
    void seek_to(double sec, bool center_view);

    // Sync workspace.
    void render_sync();
    void set_sync_reference(const std::string& path);
    void add_sync_track(const std::string& path);
    void run_sync();
    void export_synced();

    // Shared actions.
    void open_audio();
    void open_audio_path(const std::string& path);
    void load_session();
    void load_session_path(const std::string& path);
    void save_session();
    void export_markers();
    void export_cleaned_wav();
    void export_edited_wav();
    void run_analysis();
    void start_playback();
    void start_playback_segment(double start_sec, double end_sec);
    void stop_playback();
    void toggle_playback();
    void preview_marker_at(int index);
    void set_status(const std::string& message);
    void set_error(const std::string& message);
    audio_core::Session build_session_snapshot() const;
    audio_core::PipelineConfig current_config() const;

    enum class PlaybackSource { Original, Cleaned, Edited, Polished };

    LaunchOptions options_;
    GLFWwindow* window_ = nullptr;
    float dpi_scale_ = 1.0f;
    bool screenshot_mode_ = false;
    int screenshot_frame_ = 0;
    int screenshot_stage_ = 0;

    Workspace workspace_ = Workspace::Review;
    bool workspace_from_shortcut_ = false;
    bool show_shortcuts_ = false;

    std::string file_path_;
    std::string session_dir_;  // folder of the last loaded session file
    // Immutable once loaded and shared by pointer, so the UI snapshot, the
    // analysis thread and playback never deep-copy the whole recording.
    std::shared_ptr<const audio_core::AudioData> audio_ = std::make_shared<audio_core::AudioData>();
    std::shared_ptr<const WavePeaks> peaks_;
    // Bumped whenever a new file or session is loaded; background work started
    // against an older generation discards its results.
    std::uint64_t audio_generation_ = 0;
    // Bumped whenever the marker set or a review decision changes; part of the
    // polish signature so a render made from older markers shows as stale.
    std::uint64_t markers_revision_ = 0;
    audio_core::Markers markers_;
    std::vector<audio_core::ReviewDecision> review_decisions_;
    std::vector<audio_core::RmsFrame> rms_frames_;
    std::vector<audio_core::ScoreFrame> score_frames_;
    // Display-only spectrogram, decimated to a fixed size at analysis time.
    struct SpectrogramImage {
        std::vector<float> values;  // column-major, row 0 = highest frequency band
        int rows = 0;
        int cols = 0;
        double col_sec = 0.0;  // duration covered by one column
        double max_hz = 0.0;
        float min_v = 0.0f;
        float max_v = 1.0f;
    };
    std::shared_ptr<const SpectrogramImage> spectrogram_;
    static std::shared_ptr<const SpectrogramImage> build_spectrogram_image(const audio_core::AudioData& audio);
    std::shared_ptr<const std::vector<float>> edited_audio_;
    std::string status_error_;
    std::string status_message_;

    // Source measurements from the last Analyze (loudness + clipping).
    struct SourceStats {
        audio_core::LoudnessStats loudness;
        audio_core::ClipAnalysis clipping;
    };
    std::shared_ptr<const SourceStats> source_stats_;
    // Last polished render, its report and the settings it was rendered with.
    std::shared_ptr<const std::vector<float>> polished_audio_;
    std::shared_ptr<const audio_core::PolishReport> polish_report_;
    // Display extras computed with the render: short-term loudness curves
    // (3 s windows) of source and render, and the render's clipped share.
    struct PolishExtras {
        std::vector<double> times;
        std::vector<double> source_lufs;
        std::vector<double> polished_lufs;
        double polished_clipped_percent = 0.0;
    };
    std::shared_ptr<const PolishExtras> polish_extras_;
    nlohmann::json polished_signature_;
    // What the last render was made from. The preview is a mono mix; exporting
    // a stereo source renders both channels again with exactly these inputs.
    struct PolishInputs {
        audio_core::PolishConfig cfg;
        audio_core::CleanConfig clean;
        audio_core::EditConfig edit;
        bool apply_cuts = false;
        std::vector<audio_core::Marker> markers;
    };
    std::shared_ptr<const PolishInputs> polished_inputs_;

    bool has_audio_ = false;
    std::atomic<bool> analyzing_{false};
    bool edited_cache_dirty_ = true;
    std::thread analysis_thread_;
    std::mutex data_mutex_;

    double view_start_sec_ = 0.0;
    double view_end_sec_ = 10.0;
    bool follow_playhead_ = false;
    int marker_remove_request_ = -1;
    int preview_marker_request_ = -1;
    int selected_marker_ = -1;
    bool scroll_to_selected_ = false;
    bool type_filter_[6] = {true, true, true, true, true, true};
    // Review decision changes are requested from the UI thread and applied under
    // data_mutex_ in render_ui, so the analysis thread can never race the write.
    int decision_request_index_ = -1;
    audio_core::ReviewDecision decision_request_value_ = audio_core::ReviewDecision::Pending;
    PlaybackSource playback_source_ = PlaybackSource::Original;

    audio_core::PauseDetectorConfig pause_cfg_{};
    audio_core::TransientDetectorConfig transient_cfg_{};
    audio_core::BreathDetectorConfig breath_cfg_{};
    audio_core::CompositeScoreConfig score_cfg_{};
    audio_core::CleanConfig clean_cfg_{};
    audio_core::EditConfig edit_cfg_{};
    bool detect_pauses_ = true;
    bool detect_clicks_ = true;
    bool detect_breaths_ = true;

    audio_core::PolishConfig polish_cfg_{};
    bool polish_apply_cuts_ = false;  // apply the CUT settings in the polished render
    bool lufs_custom_ = false;        // target LUFS combo shows "Custom"
    int selected_stage_ = 4;          // Polish chip strip selection (0-based, chain order)
    audio_core::BreathMode last_breath_mode_ = audio_core::BreathMode::RoomTone;
    // Render and MP3 encode share one worker; polish_task_ names the running job
    // (UI thread only).
    std::atomic<bool> polishing_{false};
    const char* polish_task_ = "";
    std::thread polish_thread_;

    struct Mp3Fields {
        char title[256] = "";
        char artist[256] = "";
        char album[256] = "";
        char year[16] = "";
        char cover_path[1024] = "";
        char save_path[1024] = "";
        int bitrate_index = 1;  // 64 / 96 / 128 / 192
        struct ChapterRow {
            char start[24] = "";
            char title[256] = "";
        };
        std::vector<ChapterRow> chapters;
    };
    Mp3Fields mp3_{};
    bool open_mp3_popup_ = false;

    // Transcript (UI thread only).
    std::shared_ptr<const audio_core::Transcript> transcript_;
    std::string transcript_path_;
    std::string transcript_error_;
    struct FlatWord {
        std::string text;
        double start_sec = 0.0;
        double end_sec = 0.0;
        int segment = 0;
        int hit = -1;  // index into filler_hits_
    };
    std::vector<FlatWord> words_;
    std::vector<audio_core::FillerHit> filler_hits_;
    audio_core::FillerConfig filler_cfg_{};
    std::vector<int> hit_marker_cache_;
    std::uint64_t hit_marker_revision_ = ~0ull;
    int selected_hit_ = -1;
    int selected_filler_group_ = -1;
    int caption_format_ = 0;  // 0 = SRT, 1 = VTT
    audio_core::CaptionConfig caption_cfg_{};
    char transcript_find_[128] = "";
    bool focus_find_ = false;

    // Sync (tracks are written by the sync worker under data_mutex_).
    struct SyncTrack {
        std::string path;
        std::shared_ptr<const audio_core::AudioData> audio;
        std::shared_ptr<const WavePeaks> peaks;
        bool has_result = false;
        audio_core::SyncResult result;
        std::string error;
    };
    std::string sync_ref_path_;
    std::shared_ptr<const audio_core::AudioData> sync_ref_;
    std::shared_ptr<const WavePeaks> sync_ref_peaks_;
    std::vector<SyncTrack> sync_tracks_;
    int sync_selected_ = 0;
    int sync_show_ = 2;  // 0 as recorded, 1 synced, 2 both
    audio_core::SyncConfig sync_cfg_{};
    bool sync_auto_hop_ = true;
    std::atomic<bool> syncing_{false};
    const char* sync_task_ = "";
    std::thread sync_thread_;
    double sync_view_start_ = 0.0;
    double sync_view_end_ = 30.0;

    std::atomic<bool> playing_{false};
    std::atomic<double> playhead_sec_{0.0};
    double play_started_at_ = 0.0;
    std::thread playback_thread_;
};
