#pragma once
#include <cstdint>
#include <string>

namespace nwii::runtime::ui {
struct Color { float r, g, b, a = 1; };

// Draws boxes and text over the finished picture. Units are 1/480 of the
// window's height, so everything scales with the window. All OpenGL state the
// renderer depends on is put back by end().
class Canvas {
public:
    void begin(int pixels_wide, int pixels_high);
    void end();
    float width() const { return width_; }
    static constexpr float height() { return 480.f; }
    void box(float x, float y, float w, float h, Color c);
    // `size` is the line height. Returns the width drawn.
    float text(float x, float y, float size, const std::string& s, Color c);
    static float measure(float size, const std::string& s);
    // A 640x480 RGBA picture, rows from the top, over the area given in pixels.
    void picture(const uint8_t* rgba, bool changed, int x, int y, int w, int h);
private:
    float width_ = 640;
    int pw_ = 0, ph_ = 0;
};
Canvas& canvas();
}
