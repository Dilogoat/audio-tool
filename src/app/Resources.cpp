#include "Resources.hpp"

#include "resource_ids.h"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <fstream>
#include <iterator>
#include <map>
#include <memory>
#include <string>
#include <vector>
#endif

namespace resources {

#ifdef _WIN32

Blob load(int id) {
    HRSRC res = FindResourceW(nullptr, MAKEINTRESOURCEW(id), MAKEINTRESOURCEW(10) /* RT_RCDATA */);
    if (!res) {
        return {};
    }
    HGLOBAL handle = LoadResource(nullptr, res);
    if (!handle) {
        return {};
    }
    // Resource memory is mapped with the image and never needs freeing.
    return {static_cast<const std::uint8_t*>(LockResource(handle)), static_cast<std::size_t>(SizeofResource(nullptr, res))};
}

#else

namespace {
const char* relative_path(int id) {
    switch (id) {
        case IDR_FONT_SANS: return "fonts/IBMPlexSans-Regular.ttf";
        case IDR_FONT_SANS_SEMIBOLD: return "fonts/IBMPlexSans-SemiBold.ttf";
        case IDR_FONT_SANS_CONDENSED_BOLD: return "fonts/IBMPlexSansCondensed-Bold.ttf";
        case IDR_FONT_MONO: return "fonts/IBMPlexMono-Regular.ttf";
        case IDR_SVG_DECLIP: return "icons/declip.svg";
        case IDR_SVG_DEHUM: return "icons/dehum.svg";
        case IDR_SVG_HIGH_PASS: return "icons/high-pass.svg";
        case IDR_SVG_PLOSIVE: return "icons/plosive.svg";
        case IDR_SVG_CLICK_REPAIR: return "icons/click-repair.svg";
        case IDR_SVG_NOISE_REDUCTION: return "icons/noise-reduction.svg";
        case IDR_SVG_DE_ESSER: return "icons/de-esser.svg";
        case IDR_SVG_ROOM_TONE: return "icons/room-tone.svg";
        case IDR_SVG_PAUSE_TRIM: return "icons/pause-trim.svg";
        case IDR_SVG_LEVELER: return "icons/leveler.svg";
        case IDR_SVG_LOUDNESS_METER: return "icons/loudness-meter.svg";
        case IDR_SVG_TRUE_PEAK_LIMITER: return "icons/true-peak-limiter.svg";
        case IDR_SVG_TRANSCRIPT: return "icons/transcript.svg";
        case IDR_SVG_FILLER_WORDS: return "icons/filler-words.svg";
        case IDR_SVG_CAPTIONS: return "icons/captions.svg";
        case IDR_SVG_DOUBLE_ENDER_SYNC: return "icons/double-ender-sync.svg";
        case IDR_SVG_MP3_CHAPTERS: return "icons/mp3-chapters.svg";
        case IDR_SVG_RETAKE: return "icons/retake.svg";
        case IDR_SVG_MULTITRACK: return "icons/multitrack.svg";
        case IDR_SVG_APP_LOGO: return "roomtone.svg";
        case IDR_SVG_APP_LOGO_SMALL: return "roomtone-small.svg";
        default: return nullptr;
    }
}
}  // namespace

Blob load(int id) {
    static std::map<int, std::unique_ptr<std::vector<std::uint8_t>>> cache;
    auto it = cache.find(id);
    if (it == cache.end()) {
        std::unique_ptr<std::vector<std::uint8_t>> bytes;
        if (const char* rel = relative_path(id)) {
            std::ifstream in(std::string(ROOMTONE_RESOURCE_DIR) + "/" + rel, std::ios::binary);
            if (in) {
                bytes = std::make_unique<std::vector<std::uint8_t>>(std::istreambuf_iterator<char>(in),
                                                                    std::istreambuf_iterator<char>());
            }
        }
        it = cache.emplace(id, std::move(bytes)).first;
    }
    if (!it->second || it->second->empty()) {
        return {};
    }
    return {it->second->data(), it->second->size()};
}

#endif

}  // namespace resources
