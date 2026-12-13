#pragma once

#include <imgui.h>

// The roomtone stroke icon set (24x24, 1.75 stroke) plus the app logo,
// rasterized from the bundled SVGs with nanosvg at the exact pixel size they
// are drawn at, so they stay crisp at any DPI. Stroke icons are rendered white
// and tinted at draw time; the logo keeps its own colours.
enum class IconId {
    Declip,
    Dehum,
    HighPass,
    Plosive,
    ClickRepair,
    NoiseReduction,
    DeEsser,
    RoomTone,
    PauseTrim,
    Leveler,
    LoudnessMeter,
    TruePeakLimiter,
    Transcript,
    FillerWords,
    Captions,
    DoubleEnderSync,
    Mp3Chapters,
    Retake,
    Multitrack,
    AppLogo,       // Split take, full detail (>= 32 px)
    AppLogoSmall,  // Split take, simplified cut for small sizes
    Count,
};

namespace icons {

// Needs a current OpenGL context. Safe to call more than once.
void init();
// Frees every cached texture (call before the GL context goes away).
void shutdown();

// Draws `id` as a size x size square at `pos` (screen space) into `dl`.
void draw(ImDrawList* dl, IconId id, ImVec2 pos, float size, ImU32 tint);
// Same as an ImGui item (advances the cursor).
void image(IconId id, float size, ImU32 tint);

}  // namespace icons
