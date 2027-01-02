#pragma once
#include <chrono>
#include <cstdint>
#include <string>

// Small texts over the finished picture, drawn on this PC only: the picture counter,
// and the version on the title screen. Nothing here reaches the game.
namespace nwii::runtime::hud {
// Counts the pictures that reached the screen, over half a second at a time.
class PictureCounter {
public:
    using Clock = std::chrono::steady_clock;
    // Once per refresh. made: how many pictures the game has made; it may start over at 0.
    int tick(uint64_t made, Clock::time_point now);
    int shown() const { return shown_; }
    void pause() { started_ = false; } // keeps the last number, forgets the time in between
private:
    uint64_t seen_ = 0;
    int pictures_ = 0, shown_ = 0;
    bool started_ = false;
    Clock::time_point since_{};
};

// "Raving Recomp v0.38", from the program file's own version, which the build and the installer set.
const std::string& version();

// fps below 0: no counter. left, bottom: a corner of the game's picture, in window pixels from the top left.
void draw(int pixels_wide, int pixels_high, int fps, bool title, int left, int bottom);
}
