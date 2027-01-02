#pragma once
#include <cstdint>

namespace nwii::runtime::input {

struct GameCubePadState {
    uint16_t buttons;
    int8_t stick_x, stick_y;
    int8_t substick_x, substick_y;
    uint8_t trigger_l, trigger_r;
    uint8_t analog_a, analog_b;
    int8_t err;
};

struct WiimoteState {
    uint32_t buttons;
    float ir_x, ir_y; 
    float accel_x, accel_y, accel_z;
    float gyro_pitch, gyro_yaw, gyro_roll;
    int8_t err;
    uint32_t pressed = 0, released = 0;
    // Nunchuk stick, -1..1, up and right positive.
    float stick_x = 0, stick_y = 0;
    // Motion the player asks for with keys, buttons or mouse movement.
    bool shake_remote = false, shake_nunchuk = false;
    float tilt_x = 0, tilt_y = 0;   // -1..1: roll right, pitch forward
    float swing_x = 0, swing_y = 0; // pointer speed, screen widths per second
    // Controls as they are on the pad, for minigames that use them differently.
    float right_x = 0, right_y = 0;
    bool left_shoulder = false, right_shoulder = false;
    bool pad_x = false, pad_b = false; // left and right face buttons
    float nunchuk_tilt_y = 0;          // as tilt_y, for the Nunchuk
    // Whirl the remote, held upright: the angle of the circle now, in radians.
    bool online = false;               // a friend's, not on this computer
    bool spinning = false;
    float spin_angle = 0;
    bool pointer_lost = false;         // the Remote points away from the screen
};
// The same Remote, still there and pointing where it was, with nothing held.
inline WiimoteState released(const WiimoteState& s) {
    WiimoteState out{};
    out.ir_x = s.ir_x; out.ir_y = s.ir_y; out.err = s.err; out.online = s.online;
    return out;
}

// Wii Remote and Nunchuk button bits as the game reads them.
namespace wii_button {
constexpr uint32_t Left = 0x0001, Right = 0x0002, Down = 0x0004, Up = 0x0008,
    Plus = 0x0010, Two = 0x0100, One = 0x0200, B = 0x0400, A = 0x0800,
    Minus = 0x1000, Z = 0x2000, C = 0x4000;
}

class IInputSource {
public:
    virtual ~IInputSource() = default;

    
    
    virtual void update(GameCubePadState pads[4], WiimoteState motes[4]) = 0;
};

} 
