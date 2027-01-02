#pragma once
#include <atomic>
#include <string>

namespace nwii::runtime::input {
// What the player is using right now: whichever device they touched last.
enum class Device { KeyboardMouse = 0, Xbox = 1, PlayStation = 2, Switch = 3 };
extern std::atomic<Device> g_device;
// In Dizzy Race. Here because the friend's program has the keyboard but not the game.
extern std::atomic<bool> g_balancing;

// Replace {A} {B} {X} {Y} {LB} {RB} {LT} {RT} with this pad's own names.
std::string name_buttons(std::string text, Device device);
// The controls card, for the device in use.
std::string controls_card(Device device);
}
