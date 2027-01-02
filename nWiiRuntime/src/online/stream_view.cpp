#include "online/stream_view.h"
#include "runtime/widescreen.h"
#include "online/session.h"
#include "runtime/ui.h"
#include <glad/glad.h>

namespace nwii::runtime::online {
void PictureSender::frame(unsigned framebuffer, int width, int height) {
    if (!session().wants_picture()) { for (bool& f : filled_) f = false; return; }
    GLint read_fb = 0, draw_fb = 0, pack = 0, align = 4;
    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &read_fb);
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &draw_fb);
    glGetIntegerv(GL_PIXEL_PACK_BUFFER_BINDING, &pack);
    glGetIntegerv(GL_PACK_ALIGNMENT, &align);
    glPixelStorei(GL_PACK_ALIGNMENT, 4);
    constexpr int W = 640, H = 480;
    if (!small_fb_) {
        glGenFramebuffers(1, &small_fb_); glGenRenderbuffers(1, &small_rb_); glGenBuffers(3, buffers_);
        glBindRenderbuffer(GL_RENDERBUFFER, small_rb_);
        glRenderbufferStorage(GL_RENDERBUFFER, GL_RGBA8, W, H);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, small_fb_);
        glFramebufferRenderbuffer(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, small_rb_);
        for (GLuint b : buffers_) {
            glBindBuffer(GL_PIXEL_PACK_BUFFER, b);
            glBufferData(GL_PIXEL_PACK_BUFFER, W * H * 4, nullptr, GL_STREAM_READ);
        }
    }
    // The copy started one refresh ago has finished by now.
    const int ready = (next_ + 2) % 3;
    if (filled_[ready]) {
        glBindBuffer(GL_PIXEL_PACK_BUFFER, buffers_[ready]);
        if (const void* p = glMapBufferRange(GL_PIXEL_PACK_BUFFER, 0, W * H * 4, GL_MAP_READ_BIT)) {
            const auto* bytes = (const uint8_t*)p;
            session().send_picture(std::vector<uint8_t>(bytes, bytes + W * H * 4));
            glUnmapBuffer(GL_PIXEL_PACK_BUFFER);
        }
        filled_[ready] = false;
    }
    glBindFramebuffer(GL_READ_FRAMEBUFFER, framebuffer);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, small_fb_);
    // A 4:3 picture is what friends' programs expect, so a wide one goes between bars.
    const View v = fit_picture(W, H, widescreen::g_on ? 16.f / 9 : 0.f);
    if (v.h != H) { glClearColor(0, 0, 0, 1); glClear(GL_COLOR_BUFFER_BIT); }
    glBlitFramebuffer(0, 0, width, height, v.x, v.y, v.x + v.w, v.y + v.h, GL_COLOR_BUFFER_BIT, GL_LINEAR);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, small_fb_);
    glBindBuffer(GL_PIXEL_PACK_BUFFER, buffers_[next_]);
    glReadPixels(0, 0, W, H, GL_BGRA, GL_UNSIGNED_BYTE, nullptr);
    filled_[next_] = true;
    next_ = (next_ + 1) % 3;
    glBindBuffer(GL_PIXEL_PACK_BUFFER, (GLuint)pack);
    glPixelStorei(GL_PACK_ALIGNMENT, align);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, (GLuint)read_fb);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, (GLuint)draw_fb);
}

bool StreamView::draw(int width, int height, float shape) {
    const bool fresh = session().take_picture(picture_);
    have_ |= fresh;
    if (!have_) return false;
    const View v = fit_picture(width, height, shape);
    auto& c = ui::canvas();
    c.begin(width, height);
    c.picture(picture_.data(), fresh, v.x, v.y, v.w, v.h);
    c.end();
    return true;
}
}
