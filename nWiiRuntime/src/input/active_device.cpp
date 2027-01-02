#include "input/active_device.h"

namespace nwii::runtime::input {
std::atomic<Device> g_device{Device::KeyboardMouse};
std::atomic<bool> g_balancing{false};

std::string name_buttons(std::string text, Device device) {
    // Positions, not letters: {A} is the lower face button on every pad.
    // {1} and {2} are the snake charmer's notes, played on two face buttons.
    static const char* const tokens[] = {"{A}", "{B}", "{X}", "{Y}", "{LB}", "{RB}", "{LT}", "{RT}", "{LS}", "{RS}", "{DP}", "{1}", "{2}"};
    static const char* const names[4][13] = {
        {"left click", "right click", "E", "Q", "C", "V", "Shift", "right click", "WASD", "X", "arrow keys", "1", "2"},
        {"A", "B", "X", "Y", "LB", "RB", "LT", "RT", "the left stick", "the right stick", "the D-pad", "X", "B"},
        {"Cross", "Circle", "Square", "Triangle", "L1", "R1", "L2", "R2", "the left stick", "the right stick", "the D-pad", "Square", "Circle"},
        {"B", "A", "Y", "X", "L", "R", "ZL", "ZR", "the left stick", "the right stick", "the D-pad", "Y", "A"}};
    const int set = (int)device;
    for (int i = 0; i < 13; ++i)
        for (size_t at; (at = text.find(tokens[i])) != std::string::npos;)
            text.replace(at, std::string(tokens[i]).size(), names[set][i]);
    return text;
}

std::string controls_card(Device device) {
    if (device == Device::KeyboardMouse)
        return "KEYBOARD AND MOUSE          F1 closes this\n"
               "Mouse: point      Left click or Space: A      Right click: B\n"
               "W A S D: Nunchuk stick      Arrow keys: D-pad\n"
               "Q: shake Nunchuk      E: shake Remote      F: shake both\n"
               "Z / X: tilt left / right      R / V: tilt forward / back\n"
               "Left Shift: Z      C or Left Ctrl: C\n"
               "Enter: +      Backspace: -      1, 2: 1, 2      Escape: menu";
    return name_buttons("CONTROLLER          F1 closes this\n"
               "Right stick: point      {A}: A      {RT} or {B}: B\n"
               "Left stick: Nunchuk stick      D-pad: D-pad\n"
               "{Y}: shake Nunchuk      {X}: shake Remote\n"
               "Hold {RB} + right stick: tilt\n"
               "{LT}: Z      {LB}: C      Stick clicks: 1, 2", device);
}
}
