#pragma once
#include <cstdint>
#include <vector>
namespace nwii::runtime::online {
// The part of the window the picture fills.
struct View { int x = 0, y = 0, w = 640, h = 480; };
// `shape` is width over height; 0 fills the window.
inline View fit_picture(int width, int height, float shape) {
    View v{0, 0, width, height};
    if (shape <= 0 || width <= 0 || height <= 0) return v;
    // A pixel or two either way is not worth a border.
    if (width > height * shape + 4) { v.w = (int)(height * shape + 0.5f); v.x = (width - v.w) / 2; }
    else if (height > width / shape + 4) { v.h = (int)(width / shape + 0.5f); v.y = (height - v.h) / 2; }
    return v;
}

// Reads finished pictures back from the graphics card for friends, without
// waiting for them. Call each refresh on the main thread.
class PictureSender {
public:
    void frame(unsigned framebuffer, int width, int height);
private:
    unsigned small_fb_ = 0, small_rb_ = 0, buffers_[3] = {};
    bool filled_[3] = {};
    int next_ = 0;
};
// Shows the host's pictures in this window. Returns false before the first.
class StreamView {
public:
    bool draw(int width, int height, float shape);
    void reset() { have_ = false; }
private:
    std::vector<uint8_t> picture_;
    bool have_ = false;
};
}
