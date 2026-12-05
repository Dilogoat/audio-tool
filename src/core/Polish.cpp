#include "audio_core/Polish.hpp"

#include "audio_core/RoomTone.hpp"

#include <algorithm>
#include <cctype>
#include <stdexcept>
#include <utility>

namespace audio_core {

// JSON mapping for every stage config. WITH_DEFAULT means a preset may name any
// subset of fields; anything missing keeps the struct's default.
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(DeclipConfig, level_fraction, min_run, max_run_ms,
                                                apply_headroom)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(HumConfig, auto_detect, fundamental_hz, harmonics, q,
                                                detect_threshold_db)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(PlosiveConfig, highpass_hz, highpass_order,
                                                suppress_plosives, plosive_band_hz,
                                                plosive_threshold_db, max_reduction_db)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(ClickRepairConfig, max_gap_ms, context_ms, pad_ms)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(NoiseReduceConfig, reduction_db, sensitivity_db,
                                                freq_smoothing_hz, time_smoothing_ms, fft_size,
                                                hop_size, profile_quietest_percent)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(DeEssConfig, low_hz, high_hz, threshold_db,
                                                max_reduction_db, attack_ms, release_ms)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(RoomToneFillConfig, breaths, clicks, ramp_ms,
                                                tone_gain, seed)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(LevelerConfig, target_rms_dbfs, max_boost_db,
                                                max_cut_db, window_sec, attack_sec, release_sec,
                                                gate_dbfs, avoid_clipping)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(NormalizeConfig, target_lufs, true_peak_ceiling_dbtp,
                                                limiter_lookahead_ms, limiter_release_ms)

namespace {

using nlohmann::json;

template <typename Cfg>
void read_stage(const json& root, const char* key, bool& enabled, Cfg& cfg) {
    if (!root.contains(key)) {
        return;
    }
    const auto& node = root.at(key);
    if (node.is_boolean()) {
        enabled = node.get<bool>();
        return;
    }
    if (node.contains("enabled")) {
        enabled = node.at("enabled").get<bool>();
    }
    cfg = node.get<Cfg>();
}

template <typename Cfg>
json write_stage(bool enabled, const Cfg& cfg) {
    json j = cfg;
    j["enabled"] = enabled;
    return j;
}

json loudness_to_json(const LoudnessStats& s) {
    return json{{"integrated_lufs", s.integrated_lufs},
                {"loudness_range_lu", s.loudness_range_lu},
                {"sample_peak_dbfs", s.sample_peak_dbfs},
                {"true_peak_dbtp", s.true_peak_dbtp},
                {"short_term_max_lufs", s.short_term_max_lufs}};
}

std::vector<Marker> of_type(const std::vector<Marker>& markers, MarkerType type) {
    std::vector<Marker> out;
    for (const auto& m : markers) {
        if (m.type == type) {
            out.push_back(m);
        }
    }
    return out;
}

}  // namespace

std::string breath_mode_to_string(BreathMode mode) {
    switch (mode) {
        case BreathMode::Attenuate:
            return "attenuate";
        case BreathMode::RoomTone:
            return "room_tone";
        case BreathMode::Keep:
        default:
            return "keep";
    }
}

BreathMode breath_mode_from_string(const std::string& name) {
    std::string s = name;
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    std::replace(s.begin(), s.end(), '-', '_');
    if (s == "keep" || s == "none" || s == "off") return BreathMode::Keep;
    if (s == "attenuate" || s == "duck" || s == "clean") return BreathMode::Attenuate;
    if (s == "room_tone" || s == "roomtone" || s == "fill") return BreathMode::RoomTone;
    throw std::invalid_argument("unknown breath mode: " + name + " (use keep, attenuate, room_tone)");
}

bool PolishConfig::any_enabled() const {
    return declip || dehum || highpass || repair_clicks || denoise || deess ||
           breath_mode != BreathMode::Keep || level || normalize;
}

PolishConfig PolishConfig::from_json(const nlohmann::json& j) {
    PolishConfig c;
    read_stage(j, "declip", c.declip, c.declip_cfg);
    read_stage(j, "dehum", c.dehum, c.hum);
    read_stage(j, "highpass", c.highpass, c.plosive);
    read_stage(j, "repair_clicks", c.repair_clicks, c.click_repair);
    read_stage(j, "denoise", c.denoise, c.noise);
    read_stage(j, "deess", c.deess, c.deess_cfg);
    read_stage(j, "level", c.level, c.leveler);
    read_stage(j, "normalize", c.normalize, c.loudness);
    if (j.contains("breaths")) {
        const auto& b = j.at("breaths");
        if (b.is_string()) {
            c.breath_mode = breath_mode_from_string(b.get<std::string>());
        } else {
            if (b.contains("mode")) {
                c.breath_mode = breath_mode_from_string(b.at("mode").get<std::string>());
            }
            if (b.contains("room_tone")) {
                c.room_tone = b.at("room_tone").get<RoomToneFillConfig>();
            }
            if (b.contains("room_tone_max_sec")) {
                c.room_tone_max_sec = b.at("room_tone_max_sec").get<double>();
            }
        }
    }
    return c;
}

nlohmann::json PolishConfig::to_json() const {
    return json{
        {"declip", write_stage(declip, declip_cfg)},
        {"dehum", write_stage(dehum, hum)},
        {"highpass", write_stage(highpass, plosive)},
        {"repair_clicks", write_stage(repair_clicks, click_repair)},
        {"denoise", write_stage(denoise, noise)},
        {"deess", write_stage(deess, deess_cfg)},
        {"breaths",
         {{"mode", breath_mode_to_string(breath_mode)},
          {"room_tone", json(room_tone)},
          {"room_tone_max_sec", room_tone_max_sec}}},
        {"level", write_stage(level, leveler)},
        {"normalize", write_stage(normalize, loudness)},
    };
}

nlohmann::json PolishReport::to_json() const {
    json clip_regions = json::array();
    for (const auto& r : clipping.regions) {
        clip_regions.push_back({{"start_sec", r.start_sec}, {"end_sec", r.end_sec}});
    }
    return json{
        {"stages_run", stages_run},
        {"clipping",
         {{"regions", clip_regions.size()},
          {"clipped_percent", clipping.clipped_percent},
          {"clip_level", clipping.clip_level},
          {"repaired", clip_regions_repaired},
          {"headroom_gain_db", declip_headroom_gain_db},
          {"region_list", clip_regions}}},
        {"hum", {{"detected", hum_detected}, {"fundamental_hz", hum_fundamental_hz}}},
        {"plosives_suppressed", plosives_suppressed},
        {"clicks", {{"repaired", clicks_repaired}, {"skipped", clicks_skipped}}},
        {"noise_floor_dbfs", {{"before", noise_floor_before_dbfs}, {"after", noise_floor_after_dbfs}}},
        {"sibilance_events", sibilance_events},
        {"breaths_filled_with_room_tone", breaths_filled},
        {"cuts", {{"regions", regions_cut}, {"removed_sec", removed_sec}}},
        {"leveler_gain_db", {{"min", leveler_min_gain_db}, {"max", leveler_max_gain_db}}},
        {"loudness_before", loudness_to_json(loudness_before)},
        {"loudness_after", loudness_to_json(loudness_after)},
        {"normalize_gain_db", normalize_gain_db},
    };
}

PolishResult polish(const std::vector<float>& samples, int sample_rate,
                    const std::vector<Marker>& markers, const PolishConfig& cfg,
                    const CleanConfig& clean, const EditConfig* cuts) {
    PolishResult result;
    auto& rep = result.report;
    std::vector<float> x = samples;
    if (x.empty() || sample_rate <= 0) {
        result.samples = std::move(x);
        return result;
    }

    rep.loudness_before = measure_loudness(x, sample_rate);
    rep.clipping = detect_clipping(x, sample_rate, cfg.declip_cfg.min_run, cfg.declip_cfg.level_fraction);

    if (cfg.declip) {
        auto r = declip(x, sample_rate, cfg.declip_cfg);
        x = std::move(r.samples);
        rep.clip_regions_repaired = r.regions_repaired;
        rep.declip_headroom_gain_db = r.headroom_gain_db;
        rep.stages_run.push_back("declip");
    }
    if (cfg.dehum) {
        auto r = remove_hum(x, sample_rate, cfg.hum);
        x = std::move(r.samples);
        rep.hum_detected = r.hum_detected;
        rep.hum_fundamental_hz = r.fundamental_hz;
        rep.stages_run.push_back("dehum");
    }
    if (cfg.highpass) {
        auto r = apply_highpass_and_plosive(x, sample_rate, cfg.plosive);
        x = std::move(r.samples);
        rep.plosives_suppressed = r.plosives_suppressed;
        rep.stages_run.push_back("highpass");
    }
    if (cfg.repair_clicks) {
        auto r = repair_clicks(x, sample_rate, markers, cfg.click_repair);
        x = std::move(r.samples);
        rep.clicks_repaired = r.repaired;
        rep.clicks_skipped = r.skipped;
        rep.stages_run.push_back("repair_clicks");
    }

    const auto pauses = of_type(markers, MarkerType::Pause);
    if (cfg.denoise) {
        auto r = reduce_noise(x, sample_rate, pauses, cfg.noise);
        x = std::move(r.samples);
        rep.noise_floor_before_dbfs = r.noise_floor_before_dbfs;
        rep.noise_floor_after_dbfs = r.noise_floor_after_dbfs;
        rep.stages_run.push_back("denoise");
    }
    if (cfg.deess) {
        auto r = apply_deesser(x, sample_rate, cfg.deess_cfg);
        x = std::move(r.samples);
        rep.sibilance_events = r.events;
        rep.stages_run.push_back("deess");
    }

    // Clicks that were already repaired must not also be ducked.
    std::vector<Marker> duck_markers;
    for (const auto& m : markers) {
        if (m.type == MarkerType::Breath || (m.type == MarkerType::Click && !cfg.repair_clicks)) {
            duck_markers.push_back(m);
        }
    }
    bool attenuate = cfg.breath_mode == BreathMode::Attenuate;
    if (cfg.breath_mode == BreathMode::RoomTone) {
        // Capture room tone after denoise so the fill matches the cleaned floor.
        const auto tone = extract_room_tone(x, sample_rate, pauses, cfg.room_tone_max_sec);
        auto r = fill_with_room_tone(x, sample_rate, duck_markers, tone, cfg.room_tone);
        if (r.regions_filled > 0) {
            x = std::move(r.samples);
            rep.breaths_filled = r.regions_filled;
            rep.stages_run.push_back("breaths:room_tone");
        } else if (tone.empty()) {
            attenuate = true;  // no usable room tone in this recording
        }
    }
    if (attenuate) {
        x = SpectralCleaner{}.clean(x, sample_rate, duck_markers, clean);
        rep.stages_run.push_back("breaths:attenuate");
    }

    if (cuts != nullptr) {
        auto r = apply_cuts(x, sample_rate, markers, *cuts);
        x = std::move(r.samples);
        rep.regions_cut = r.regions_cut;
        rep.removed_sec = r.removed_sec;
        rep.stages_run.push_back("cuts");
    }
    if (cfg.level) {
        auto r = apply_leveler(x, sample_rate, cfg.leveler);
        x = std::move(r.samples);
        rep.leveler_min_gain_db = r.min_gain_db;
        rep.leveler_max_gain_db = r.max_gain_db;
        rep.stages_run.push_back("level");
    }
    if (cfg.normalize) {
        auto r = normalize_loudness(x, sample_rate, cfg.loudness);
        x = std::move(r.samples);
        rep.normalize_gain_db = r.gain_db;
        rep.loudness_after = r.after;
        rep.stages_run.push_back("normalize");
    } else {
        rep.loudness_after = measure_loudness(x, sample_rate);
    }

    result.samples = std::move(x);
    return result;
}

}  // namespace audio_core
