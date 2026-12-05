#include "Screenshot.hpp"

#include <GLFW/glfw3.h>

#ifdef _MSC_VER
#pragma warning(push)
#pragma warning(disable : 4996)
#endif
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include <stb_image_write.h>
#ifdef _MSC_VER
#pragma warning(pop)
#endif

#include <cstring>
#include <vector>

#ifndef GL_FRAMEBUFFER
#define GL_FRAMEBUFFER 0x8D40
#define GL_COLOR_ATTACHMENT0 0x8CE0
#define GL_FRAMEBUFFER_COMPLETE 0x8CD5
#endif

namespace screenshot {
namespace {

#ifndef APIENTRYP
#define APIENTRYP APIENTRY*
#endif
using GenFramebuffers = void(APIENTRYP)(GLsizei, GLuint*);
using BindFramebuffer = void(APIENTRYP)(GLenum, GLuint);
using FramebufferTexture2D = void(APIENTRYP)(GLenum, GLenum, GLenum, GLuint, GLint);
using CheckFramebufferStatus = GLenum(APIENTRYP)(GLenum);
using DeleteFramebuffers = void(APIENTRYP)(GLsizei, const GLuint*);

struct Gl {
    GenFramebuffers gen = nullptr;
    BindFramebuffer bind = nullptr;
    FramebufferTexture2D tex2d = nullptr;
    CheckFramebufferStatus check = nullptr;
    DeleteFramebuffers del = nullptr;
    bool load() {
        if (gen) return true;
        gen = reinterpret_cast<GenFramebuffers>(glfwGetProcAddress("glGenFramebuffers"));
        bind = reinterpret_cast<BindFramebuffer>(glfwGetProcAddress("glBindFramebuffer"));
        tex2d = reinterpret_cast<FramebufferTexture2D>(glfwGetProcAddress("glFramebufferTexture2D"));
        check = reinterpret_cast<CheckFramebufferStatus>(glfwGetProcAddress("glCheckFramebufferStatus"));
        del = reinterpret_cast<DeleteFramebuffers>(glfwGetProcAddress("glDeleteFramebuffers"));
        return gen && bind && tex2d && check && del;
    }
};

Gl g_gl;
GLuint g_fbo = 0;
GLuint g_tex = 0;
int g_w = 0;
int g_h = 0;

}  // namespace

bool bind_target(int width, int height) {
    if (!g_gl.load()) {
        return false;
    }
    if (g_fbo == 0 || g_w != width || g_h != height) {
        release();
        glGenTextures(1, &g_tex);
        glBindTexture(GL_TEXTURE_2D, g_tex);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, width, height, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        glBindTexture(GL_TEXTURE_2D, 0);
        g_gl.gen(1, &g_fbo);
        g_gl.bind(GL_FRAMEBUFFER, g_fbo);
        g_gl.tex2d(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, g_tex, 0);
        if (g_gl.check(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
            release();
            return false;
        }
        g_w = width;
        g_h = height;
    }
    g_gl.bind(GL_FRAMEBUFFER, g_fbo);
    return true;
}

bool save_png(const std::string& path, int width, int height) {
    if (!g_fbo) {
        return false;
    }
    g_gl.bind(GL_FRAMEBUFFER, g_fbo);
    std::vector<unsigned char> rgba(static_cast<std::size_t>(width) * height * 4);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glReadPixels(0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, rgba.data());
    // OpenGL rows run bottom-up; PNG rows top-down. Drop alpha on the way.
    std::vector<unsigned char> rgb(static_cast<std::size_t>(width) * height * 3);
    for (int y = 0; y < height; ++y) {
        const unsigned char* src = rgba.data() + static_cast<std::size_t>(height - 1 - y) * width * 4;
        unsigned char* dst = rgb.data() + static_cast<std::size_t>(y) * width * 3;
        for (int x = 0; x < width; ++x) {
            std::memcpy(dst + x * 3, src + x * 4, 3);
        }
    }
    return stbi_write_png(path.c_str(), width, height, 3, rgb.data(), width * 3) != 0;
}

void release() {
    if (g_fbo && g_gl.del) {
        g_gl.bind(GL_FRAMEBUFFER, 0);
        g_gl.del(1, &g_fbo);
    }
    if (g_tex) {
        glDeleteTextures(1, &g_tex);
    }
    g_fbo = 0;
    g_tex = 0;
    g_w = g_h = 0;
}

}  // namespace screenshot
