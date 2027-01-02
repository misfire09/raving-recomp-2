#pragma once
#include <string>

namespace nwii::runtime::overlay {
// Short messages drawn over the finished picture, such as a controller being
// connected. Text is ASCII and may hold several lines.
void show(const std::string& text, double seconds);
void hide();
bool visible();
// Main thread, with the window's framebuffer about to be swapped.
void draw(int width, int height);
}
