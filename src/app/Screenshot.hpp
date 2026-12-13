#pragma once

#include <string>

// Off-screen rendering for the hidden --screenshot debug mode: frames are
// drawn into a framebuffer object (a hidden window's default framebuffer has
// undefined contents) and the last one is written out as a PNG.
namespace screenshot {

// Creates (or resizes) the FBO and binds it as the draw target.
bool bind_target(int width, int height);
// Reads the bound target back and writes it as an 8-bit RGB PNG.
bool save_png(const std::string& path, int width, int height);
void release();

}  // namespace screenshot
