#include "gamepad_source.h"
#include "mouse_keyboard_source.h"
#include "input/active_device.h"
#include "runtime/config.h"
#include "runtime/overlay.h"
#include <SDL.h>
#include <algorithm>
#include <cmath>
#include <iostream>
#include <string>

namespace nwii::runtime::input {

// Every pad SDL knows (Xbox through XInput, PlayStation, Switch and generic
// pads with a mapping) stands in for a Wii Remote with a Nunchuk:
//   left stick    Nunchuk stick        right stick   pointer
//   A             A                    RT or B       B (trigger)
//   LT            Z                    LB            C
//   X             shake the remote     Y             shake the Nunchuk
//   RB + right stick  tilt the remote  D-pad         D-pad
//   Start / Back  + / -                L3 / R3       1 / 2
// The first pad shares player one with the keyboard and mouse.
namespace {
struct Pad {
    SDL_GameController* controller = nullptr;
    SDL_JoystickID id = -1;
    float x = 0.5f, y = 0.5f;
    bool owns_pointer = false;
    bool gyro = false;
    Device style = Device::Xbox;
    std::string name;
};
Pad pads_open[4];

// Radial dead zone, so diagonals feel the same as straight movement.
void read_stick(SDL_GameController* c, SDL_GameControllerAxis ax, SDL_GameControllerAxis ay,
                float& x, float& y) {
    x = SDL_GameControllerGetAxis(c, ax) / 32767.f;
    y = SDL_GameControllerGetAxis(c, ay) / 32767.f;
    constexpr float dead = 0.18f;
    const float length = std::sqrt(x * x + y * y);
    if (length <= dead) { x = y = 0; return; }
    const float scaled = std::min(1.f, (length - dead) / (0.97f - dead)) / length;
    x *= scaled; y *= scaled;
}

void refresh_pads() {
    for (auto& pad : pads_open)
        if (pad.controller && !SDL_GameControllerGetAttached(pad.controller)) {
            std::cout << "[Input] Controller disconnected" << std::endl;
            overlay::show("Controller disconnected: " + pad.name + "\nKeyboard and mouse are ready", 5);
            g_device.store(Device::KeyboardMouse);
            SDL_GameControllerClose(pad.controller);
            pad = Pad{};
        }
    static int known = -1;
    static Uint32 last_scan = 0;
    const int count = SDL_NumJoysticks();
    const Uint32 now = SDL_GetTicks();
    if (count == known && now - last_scan < 1000) return;
    known = count;
    last_scan = now;
    for (int i = 0; i < count; ++i) {
        if (!SDL_IsGameController(i)) continue;
        const SDL_JoystickID id = SDL_JoystickGetDeviceInstanceID(i);
        bool open = false;
        for (const auto& pad : pads_open) open |= pad.controller && pad.id == id;
        if (open) continue;
        for (auto& pad : pads_open) {
            if (pad.controller) continue;
            pad.controller = SDL_GameControllerOpen(i);
            if (!pad.controller) break;
            pad.id = id;
            pad.gyro = SDL_GameControllerHasSensor(pad.controller, SDL_SENSOR_GYRO) &&
                SDL_GameControllerSetSensorEnabled(pad.controller, SDL_SENSOR_GYRO, SDL_TRUE) == 0;
            const char* name = SDL_GameControllerName(pad.controller);
            std::cout << "[Input] Controller " << (&pad - pads_open) + 1 << ": "
                      << (name ? name : "unknown") << (pad.gyro ? " (gyro)" : "") << std::endl;
            pad.name = name ? name : "Controller";
            switch (SDL_GameControllerGetType(pad.controller)) {
            case SDL_CONTROLLER_TYPE_PS3: case SDL_CONTROLLER_TYPE_PS4: case SDL_CONTROLLER_TYPE_PS5:
                pad.style = Device::PlayStation; break;
            case SDL_CONTROLLER_TYPE_NINTENDO_SWITCH_PRO: pad.style = Device::Switch; break;
            default: pad.style = Device::Xbox;
            }
            overlay::show("Controller connected: " + pad.name + "\nPress F1 to see the controls", 5);
            break;
        }
    }
}
} // namespace

void GamepadSource::update(GameCubePadState pads[4], WiimoteState motes[4]) {
    const auto& cfg = nwii::runtime::Config::get();
    refresh_pads();
    const bool mouse_moved = MouseKeyboardSource::take_mouse_moved();
    static Uint32 last_tick = 0;
    const Uint32 now = SDL_GetTicks();
    const float seconds = last_tick ? std::min((now - last_tick) / 1000.f, 0.05f) : 0.f;
    last_tick = now;

    for (int i = 0; i < 4; ++i) {
        Pad& pad = pads_open[i];
        SDL_GameController* c = pad.controller;
        if (!c) continue;
        namespace wb = wii_button;
        WiimoteState& mote = motes[i];
        pads[i].err = 0;
        mote.err = 0;
        auto button = [&](SDL_GameControllerButton b) { return SDL_GameControllerGetButton(c, b) != 0; };
        const int lt = SDL_GameControllerGetAxis(c, SDL_CONTROLLER_AXIS_TRIGGERLEFT);
        const int rt = SDL_GameControllerGetAxis(c, SDL_CONTROLLER_AXIS_TRIGGERRIGHT);
        float lx, ly, rx, ry;
        read_stick(c, SDL_CONTROLLER_AXIS_LEFTX, SDL_CONTROLLER_AXIS_LEFTY, lx, ly);
        read_stick(c, SDL_CONTROLLER_AXIS_RIGHTX, SDL_CONTROLLER_AXIS_RIGHTY, rx, ry);

        // Wii Remote and Nunchuk
        if (lx != 0 || ly != 0) { mote.stick_x = lx; mote.stick_y = -ly; }
        uint32_t held = 0;
        if (button(SDL_CONTROLLER_BUTTON_A)) held |= wb::A;
        if (button(SDL_CONTROLLER_BUTTON_B) || rt > 9000) held |= wb::B;
        if (lt > 9000) held |= wb::Z;
        if (button(SDL_CONTROLLER_BUTTON_LEFTSHOULDER)) held |= wb::C;
        if (button(SDL_CONTROLLER_BUTTON_START)) held |= wb::Plus;
        if (button(SDL_CONTROLLER_BUTTON_BACK)) held |= wb::Minus;
        if (button(SDL_CONTROLLER_BUTTON_LEFTSTICK)) held |= wb::One;
        if (button(SDL_CONTROLLER_BUTTON_RIGHTSTICK)) held |= wb::Two;
        if (button(SDL_CONTROLLER_BUTTON_DPAD_UP)) held |= wb::Up;
        if (button(SDL_CONTROLLER_BUTTON_DPAD_DOWN)) held |= wb::Down;
        if (button(SDL_CONTROLLER_BUTTON_DPAD_LEFT)) held |= wb::Left;
        if (button(SDL_CONTROLLER_BUTTON_DPAD_RIGHT)) held |= wb::Right;
        mote.buttons |= held;
        if (held || lx != 0 || ly != 0 || rx != 0 || ry != 0 || button(SDL_CONTROLLER_BUTTON_X) ||
            button(SDL_CONTROLLER_BUTTON_Y) || button(SDL_CONTROLLER_BUTTON_RIGHTSHOULDER))
            g_device.store(pad.style);
        mote.shake_remote |= button(SDL_CONTROLLER_BUTTON_X);
        mote.shake_nunchuk |= button(SDL_CONTROLLER_BUTTON_Y);

        if (rx != 0 || ry != 0) { mote.right_x = rx; mote.right_y = ry; }
        mote.pad_x |= button(SDL_CONTROLLER_BUTTON_X);
        mote.pad_b |= button(SDL_CONTROLLER_BUTTON_B);
        mote.left_shoulder |= button(SDL_CONTROLLER_BUTTON_LEFTSHOULDER);
        mote.right_shoulder |= button(SDL_CONTROLLER_BUTTON_RIGHTSHOULDER);
        const bool tilting = button(SDL_CONTROLLER_BUTTON_RIGHTSHOULDER);
        float dx = 0, dy = 0;
        if (tilting) {
            mote.tilt_x = rx;
            mote.tilt_y = ry;
        } else {
            // Slow near the centre for aiming, fast at the edge.
            const float speed = 1.3f * cfg.pointer_speed * std::sqrt(rx * rx + ry * ry);
            dx = rx * speed * seconds;
            dy = ry * speed * seconds * 4.f / 3.f;
        }
        float rate[3];
        // The gyro aims only while the pad is in use, so a pad lying on the desk
        // cannot pull the pointer away from the mouse.
        if (pad.gyro && g_device.load() != Device::KeyboardMouse && SDL_GameControllerGetSensorData(c, SDL_SENSOR_GYRO, rate, 3) == 0) {
            // Radians per second. A small dead zone hides sensor drift.
            const float yaw = std::abs(rate[1]) > 0.04f ? rate[1] : 0.f;
            const float pitch = std::abs(rate[0]) > 0.04f ? rate[0] : 0.f;
            dx -= yaw * seconds * 0.8f * cfg.gyro_sensitivity;
            dy -= pitch * seconds * 1.06f * cfg.gyro_sensitivity;
        }
        if (i == 0 && mouse_moved) pad.owns_pointer = false;
        if (dx != 0 || dy != 0) {
            if (i == 0 && !pad.owns_pointer) { pad.x = mote.ir_x; pad.y = mote.ir_y; }
            pad.owns_pointer = true;
            pad.x = std::clamp(pad.x + dx, 0.f, 1.f);
            pad.y = std::clamp(pad.y + dy, 0.f, 1.f);
        }
        if (i > 0 || pad.owns_pointer) { mote.ir_x = pad.x; mote.ir_y = pad.y; }

        // GameCube pad, for titles that read one
        if (button(SDL_CONTROLLER_BUTTON_A)) pads[i].buttons |= 0x0100;
        if (button(SDL_CONTROLLER_BUTTON_B)) pads[i].buttons |= 0x0200;
        if (button(SDL_CONTROLLER_BUTTON_X)) pads[i].buttons |= 0x0400;
        if (button(SDL_CONTROLLER_BUTTON_Y)) pads[i].buttons |= 0x0800;
        if (button(SDL_CONTROLLER_BUTTON_START)) pads[i].buttons |= 0x1000;
        if (button(SDL_CONTROLLER_BUTTON_DPAD_UP)) pads[i].buttons |= 0x0008;
        if (button(SDL_CONTROLLER_BUTTON_DPAD_DOWN)) pads[i].buttons |= 0x0004;
        if (button(SDL_CONTROLLER_BUTTON_DPAD_LEFT)) pads[i].buttons |= 0x0001;
        if (button(SDL_CONTROLLER_BUTTON_DPAD_RIGHT)) pads[i].buttons |= 0x0002;
        if (button(SDL_CONTROLLER_BUTTON_LEFTSHOULDER)) pads[i].buttons |= 0x0040;
        if (button(SDL_CONTROLLER_BUTTON_RIGHTSHOULDER)) pads[i].buttons |= 0x0020;
        if (rt > 16384) pads[i].buttons |= 0x0010;
        if (lx != 0 || ly != 0) {
            pads[i].stick_x = (int8_t)(lx * 127.f);
            pads[i].stick_y = (int8_t)(-ly * 127.f);
        }
        pads[i].substick_x = (int8_t)(rx * 127.f);
        pads[i].substick_y = (int8_t)(-ry * 127.f);
        pads[i].trigger_l = (uint8_t)(std::max(lt, 0) * 255 / 32767);
        pads[i].trigger_r = (uint8_t)(std::max(rt, 0) * 255 / 32767);
    }
}

}
