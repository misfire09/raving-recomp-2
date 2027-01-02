#include "runtime/overlay.h"
#include "runtime/overlay_font.h"
#include <glad/glad.h>
#include <algorithm>
#include <chrono>
#include <mutex>
#include <vector>

namespace nwii::runtime::overlay {
namespace {
using Clock = std::chrono::steady_clock;
std::mutex mutex;
std::string message;
Clock::time_point until{};
bool changed = false;

struct Panel { int w = 0, h = 0; std::vector<uint8_t> rgba; };

Panel compose(const std::string& text) {
    std::vector<std::string> lines(1);
    for (char c : text) {
        if (c == '\n') lines.emplace_back();
        else lines.back() += (c >= 32 && c < 127) ? c : '?';
    }
    constexpr int pad = 12, gap = 4;
    Panel p;
    for (const auto& line : lines) {
        int width = 0;
        for (char c : line) width += kGlyphWidth[c - 32];
        p.w = std::max(p.w, width);
    }
    p.w += pad * 2;
    p.h = (int)lines.size() * (kGlyphHeight + gap) - gap + pad * 2;
    p.rgba.resize((size_t)p.w * p.h * 4);
    for (size_t i = 0; i < p.rgba.size(); i += 4) {
        p.rgba[i] = 24; p.rgba[i + 1] = 27; p.rgba[i + 2] = 34; p.rgba[i + 3] = 255;
    }
    int y = pad;
    for (const auto& line : lines) {
        int x = pad;
        for (char c : line) {
            const int gw = kGlyphWidth[c - 32];
            const uint8_t* g = kGlyphs + kGlyphOffset[c - 32];
            for (int gy = 0; gy < kGlyphHeight; ++gy)
                for (int gx = 0; gx < gw; ++gx) {
                    const int a = g[gy * gw + gx];
                    uint8_t* d = &p.rgba[((size_t)(y + gy) * p.w + x + gx) * 4];
                    for (int k = 0; k < 3; ++k) d[k] = (uint8_t)(d[k] + (245 - d[k]) * a / 255);
                }
            x += gw;
        }
        y += kGlyphHeight + gap;
    }
    return p;
}
} // namespace

void show(const std::string& text, double seconds) {
    std::lock_guard<std::mutex> lock(mutex);
    message = text;
    until = Clock::now() + std::chrono::milliseconds((int64_t)(seconds * 1000));
    changed = true;
}
void hide() {
    std::lock_guard<std::mutex> lock(mutex);
    until = {};
}
bool visible() {
    std::lock_guard<std::mutex> lock(mutex);
    return Clock::now() < until;
}

void draw(int width, int height) {
    static GLuint texture = 0, framebuffer = 0;
    static int w = 0, h = 0;
    std::string text;
    {
        std::lock_guard<std::mutex> lock(mutex);
        if (Clock::now() >= until) return;
        if (changed) { text = message; changed = false; }
    }
    GLint read_fb = 0, draw_fb = 0;
    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &read_fb);
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &draw_fb);
    if (!text.empty()) {
        const Panel p = compose(text);
        GLint bound = 0, align = 4;
        glGetIntegerv(GL_TEXTURE_BINDING_2D, &bound);
        glGetIntegerv(GL_UNPACK_ALIGNMENT, &align);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
        if (!texture) glGenTextures(1, &texture);
        glBindTexture(GL_TEXTURE_2D, texture);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, p.w, p.h, 0, GL_RGBA, GL_UNSIGNED_BYTE, p.rgba.data());
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glBindTexture(GL_TEXTURE_2D, (GLuint)bound);
        glPixelStorei(GL_UNPACK_ALIGNMENT, align);
        if (!framebuffer) glGenFramebuffers(1, &framebuffer);
        glBindFramebuffer(GL_READ_FRAMEBUFFER, framebuffer);
        glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);
        w = p.w; h = p.h;
    }
    if (w && h) {
        // Keep the panel readable on large windows and inside small ones.
        const double scale = std::min({std::max(1.0, height / 720.0), (width - 16.0) / w, (height - 16.0) / h});
        if (scale > 0) {
            const int pw = (int)(w * scale), ph = (int)(h * scale);
            const int x = (width - pw) / 2, top = height - 8;
            glBindFramebuffer(GL_READ_FRAMEBUFFER, framebuffer);
            glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
            glBlitFramebuffer(0, 0, w, h, x, top, x + pw, top - ph, GL_COLOR_BUFFER_BIT, GL_LINEAR);
        }
    }
    glBindFramebuffer(GL_READ_FRAMEBUFFER, (GLuint)read_fb);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, (GLuint)draw_fb);
}
}
