#pragma once
#include <string>
namespace nwii::runtime {
// Choices made in the menu, kept in settings.ini beside the game.
struct Settings {
    float volume = 1.f;          // 0 to 1
    float pointer_speed = 1.f;   // controller stick
    bool gyro = true;
    float gyro_speed = 1.f;
    float song_timing = 0;       // milliseconds; above 0 counts later presses as exact
    bool fullscreen = false;
    int detail = 2;              // picture size, in multiples of the Wii's
    bool vsync = true;
    bool show_fps = false;
    bool discord = true;         // the status in Discord, see presence.h
    bool original_shape = true;  // 4:3, or stretched to fill the window
    bool widescreen = false;     // 16:9 with a wider view; goes before original_shape
    // Width over height, 0 to fill the window. Pictures from a friend's game are 4:3.
    float shape(bool from_friend) const { return widescreen && !from_friend ? 16.f / 9 : original_shape || widescreen ? 4.f / 3 : 0.f; }
    // 4:3, then widescreen, then stretched, then 4:3 again.
    void next_shape() {
        if (widescreen) widescreen = original_shape = false;
        else if (original_shape) widescreen = true;
        else original_shape = true;
    }
    static Settings& get();
    void load();
    void save() const;
    // Hand the input settings to the code that uses them.
    void apply() const;
    std::string path;            // set before load()
};
}
