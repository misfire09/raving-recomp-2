#include "runtime/widescreen.h"
#include "runtime/settings.h"
#include "runtime/config.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>

namespace nwii::runtime {
Settings& Settings::get() { static Settings s; return s; }

void Settings::load() {
    std::ifstream in(std::filesystem::u8path(path));
    std::string line;
    while (std::getline(in, line)) {
        const size_t at = line.find('=');
        if (at == std::string::npos) continue;
        const std::string name = line.substr(0, at);
        const float v = (float)std::atof(line.c_str() + at + 1);
        if (!std::isfinite(v)) continue;
        if (name == "volume") volume = std::clamp(v, 0.f, 1.f);
        else if (name == "pointer_speed") pointer_speed = std::clamp(v, 0.25f, 3.f);
        else if (name == "gyro") gyro = v != 0;
        else if (name == "gyro_speed") gyro_speed = std::clamp(v, 0.25f, 4.f);
        else if (name == "song_timing") song_timing = std::clamp(v, -100.f, 100.f);
        else if (name == "fullscreen") fullscreen = v != 0;
        else if (name == "original_shape") original_shape = v != 0;
        else if (name == "widescreen") widescreen = v != 0;
        else if (name == "detail") detail = std::clamp((int)v, 1, 4);
        else if (name == "vsync") vsync = v != 0;
        else if (name == "show_fps") show_fps = v != 0;
        else if (name == "discord") discord = v != 0;
    }
    apply();
}
void Settings::save() const {
    if (path.empty()) return;
    std::ofstream out(std::filesystem::u8path(path), std::ios::trunc);
    char text[512];
    std::snprintf(text, sizeof(text), "volume=%.2f\npointer_speed=%.2f\ngyro=%d\ngyro_speed=%.2f\nsong_timing=%.0f\nfullscreen=%d\noriginal_shape=%d\nwidescreen=%d\ndetail=%d\nvsync=%d\nshow_fps=%d\ndiscord=%d\n",
                  volume, pointer_speed, (int)gyro, gyro_speed, song_timing, (int)fullscreen, (int)original_shape, (int)widescreen, detail, (int)vsync, (int)show_fps, (int)discord);
    out << text;
}
void Settings::apply() const {
    auto& c = Config::get();
    c.pointer_speed = pointer_speed;
    c.song_timing = song_timing;
    runtime::widescreen::g_on = widescreen;
    c.gyro_sensitivity = gyro ? gyro_speed : 0.f;
}
}
