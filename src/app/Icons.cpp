#include "Icons.hpp"

#include "Resources.hpp"
#include "resource_ids.h"

#include <GLFW/glfw3.h>

#include <nanosvg.h>
#include <nanosvgrast.h>

#include <algorithm>
#include <cmath>
#include <map>
#include <string>
#include <utility>
#include <vector>

#ifndef GL_CLAMP_TO_EDGE
#define GL_CLAMP_TO_EDGE 0x812F
#endif

namespace icons {
namespace {

constexpr int kCount = static_cast<int>(IconId::Count);

struct State {
    bool ready = false;
    NSVGrasterizer* rast = nullptr;
    std::string sources[kCount];
    std::map<std::pair<int, int>, GLuint> textures;  // (icon, px) -> texture
};

State& state() {
    static State s;
    return s;
}

bool is_logo(IconId id) { return id == IconId::AppLogo || id == IconId::AppLogoSmall; }

GLuint rasterize(IconId id, int px) {
    State& s = state();
    const std::string& src = s.sources[static_cast<int>(id)];
    if (src.empty() || px <= 0 || !s.rast) {
        return 0;
    }
    // nsvgParse modifies its input, so parse a copy.
    std::vector<char> text(src.begin(), src.end());
    text.push_back('\0');
    NSVGimage* image = nsvgParse(text.data(), "px", 96.0f);
    if (!image || image->width <= 0.0f) {
        if (image) nsvgDelete(image);
        return 0;
    }
    const float scale = static_cast<float>(px) / image->width;
    std::vector<unsigned char> rgba(static_cast<std::size_t>(px) * px * 4, 0);
    nsvgRasterize(s.rast, image, 0.0f, 0.0f, scale, rgba.data(), px, px, px * 4);
    nsvgDelete(image);

    GLint last_texture = 0;
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &last_texture);
    GLuint tex = 0;
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, px, px, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba.data());
    glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(last_texture));
    return tex;
}

GLuint texture_for(IconId id, float size) {
    State& s = state();
    if (!s.ready) {
        return 0;
    }
    const int px = std::max(1, static_cast<int>(std::lround(size)));
    const auto key = std::make_pair(static_cast<int>(id), px);
    auto it = s.textures.find(key);
    if (it == s.textures.end()) {
        it = s.textures.emplace(key, rasterize(id, px)).first;
    }
    return it->second;
}

}  // namespace

void init() {
    State& s = state();
    if (s.ready) {
        return;
    }
    s.rast = nsvgCreateRasterizer();
    for (int i = 0; i < kCount; ++i) {
        const auto blob = resources::load(IDR_SVG_FIRST + i);
        if (!blob) {
            continue;
        }
        std::string text(reinterpret_cast<const char*>(blob.data), blob.size);
        if (!is_logo(static_cast<IconId>(i))) {
            // The icon set strokes with currentColor, which nanosvg does not
            // know; render white and tint per draw instead.
            std::size_t pos = 0;
            while ((pos = text.find("currentColor", pos)) != std::string::npos) {
                text.replace(pos, 12, "#FFFFFF");
                pos += 7;
            }
        }
        s.sources[i] = std::move(text);
    }
    s.ready = true;
}

void shutdown() {
    State& s = state();
    for (auto& kv : s.textures) {
        if (kv.second) {
            glDeleteTextures(1, &kv.second);
        }
    }
    s.textures.clear();
    if (s.rast) {
        nsvgDeleteRasterizer(s.rast);
        s.rast = nullptr;
    }
    s.ready = false;
}

void draw(ImDrawList* dl, IconId id, ImVec2 pos, float size, ImU32 tint) {
    // Snap to whole pixels so the 1:1 raster is not resampled.
    pos.x = std::floor(pos.x + 0.5f);
    pos.y = std::floor(pos.y + 0.5f);
    const float px = std::floor(size + 0.5f);
    if (is_logo(id)) {
        tint = ImGui::GetColorU32(IM_COL32_WHITE);
    }
    const GLuint tex = texture_for(id, px);
    if (!tex) {
        return;
    }
    dl->AddImage(ImTextureRef(static_cast<ImTextureID>(tex)), pos, ImVec2(pos.x + px, pos.y + px), ImVec2(0, 0),
                 ImVec2(1, 1), tint);
}

void image(IconId id, float size, ImU32 tint) {
    const ImVec2 pos = ImGui::GetCursorScreenPos();
    ImGui::Dummy(ImVec2(size, size));
    draw(ImGui::GetWindowDrawList(), id, pos, size, tint);
}

}  // namespace icons
