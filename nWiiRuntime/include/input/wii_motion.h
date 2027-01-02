#pragma once
#include "input/input_source.h"
#include <algorithm>
#include <cmath>

namespace nwii::runtime::input {

struct Vec3 { float x, y, z; };

// A shake made for a remote lying flat, moved to one tipped by `tilt_y`. Without
// it a script that wants "upright and shaking" never sees upright.
inline Vec3 shake_while_tipped(Vec3 shake, float tilt_y) {
    const float pitch = tilt_y * 1.1f;
    auto c = [](float v) { return std::clamp(v, -3.4f, 3.4f); };
    return {shake.x, c(shake.y + 1.f - std::cos(pitch)), c(shake.z + std::sin(pitch))};
}

// Accelerometer readings in the game's axes, in g. A remote lying still,
// buttons up and pointing at the screen, reads (0, -1, 0).
class MotionModel {
public:
    // Call once per game read with the time in seconds since the last one.
    void advance(const WiimoteState& s, double now) {
        remote_.update(s.shake_remote, now);
        nunchuk_.update(s.shake_nunchuk, now);
        tilt_x_ = s.tilt_x; tilt_y_ = s.tilt_y; nunchuk_y_ = s.nunchuk_tilt_y;
        spinning_ = s.spinning; angle_ = s.spin_angle;
        swing_x_ = swing(s.swing_x); swing_y_ = swing(s.swing_y);
    }
    Vec3 remote(double t) const {
        const float roll = tilt_x_ * 1.3f, pitch = tilt_y_ * 1.1f; // radians
        // The game's x axis points left, so rolling right reads negative.
        Vec3 a{-std::sin(roll), -std::cos(roll) * std::cos(pitch), std::sin(pitch)};
        // Whirled upright: gravity runs along the remote, the circle pulls sideways.
        if (spinning_) a = {1.2f * std::cos(angle_), 1.2f * std::sin(angle_), -1.f};
        a.x += swing_x_; a.y += swing_y_; a.z += std::abs(swing_x_) + std::abs(swing_y_);
        return remote_.apply(a, t);
    }
    Vec3 nunchuk(double t) const {
        const float pitch = nunchuk_y_ * 1.1f;
        return nunchuk_.apply({0, -std::cos(pitch), std::sin(pitch)}, t);
    }
    float roll() const { return tilt_x_ * 1.3f; }

private:
    // Ordinary aiming stays below two screens a second and adds nothing.
    static float swing(float v) {
        const float over = std::abs(v) - 2.f;
        return over <= 0 ? 0.f : std::copysign(std::min(over * 0.5f, 2.2f), v);
    }
    // A shake is a 4 Hz stroke. A tap still produces one whole stroke.
    struct Shaker {
        double start = -1, stop = -1;
        void update(bool held, double now) {
            constexpr double stroke = 0.25;
            if (held) {
                if (start < 0 || now - stop > 0.1) start = now;
                const double done = std::ceil((now - start) / stroke + 1e-9);
                stop = start + std::max(1.0, done) * stroke;
            }
            if (start >= 0 && now >= stop) start = stop = -1;
        }
        Vec3 apply(Vec3 a, double t) const {
            if (start < 0 || t < start || t >= stop) return a;
            const float s = (float)std::sin((t - start) * 2 * 3.14159265358979 * 4);
            a.x += 0.4f * s; a.y += 2.4f * s; a.z += 2.0f * s;
            return limit(a);
        }
    };
    static Vec3 limit(Vec3 a) {
        auto c = [](float v) { return std::clamp(v, -3.4f, 3.4f); };
        return {c(a.x), c(a.y), c(a.z)};
    }
    Shaker remote_, nunchuk_;
    bool spinning_ = false;
    float angle_ = 0;
    float nunchuk_y_ = 0, tilt_x_ = 0, tilt_y_ = 0, swing_x_ = 0, swing_y_ = 0;
};

// The rhythm game's twirl. Its script only counts a turn when the sideways pull
// swings past 1 g from one side to the other, so a real circle has to be fast and
// hard. Give it one clean swing for every 24 degrees the stick turns, either way.
// The China House and Photo Booth count turns by the same rule.
class Twirl {
public:
    // Call once per look by the script. Returns the pull to report.
    Vec3 look(bool spinning, float angle, bool wanted = true) {
        constexpr float kStep = 2 * 3.14159265f / 15;
        if (!spinning) anchored_ = false;
        else if (!anchored_) { anchor_ = angle; anchored_ = true; }
        else if (std::abs(std::remainder(angle - anchor_, 2 * 3.14159265f)) >= kStep) { due_ = true; anchor_ = angle; }
        // The script needs one look without a swing between two swings.
        if (due_ && rested_ && wanted) { side_ = side_ > 0 ? -3.f : 3.f; due_ = rested_ = false; }
        else rested_ = true;
        return {side_, side_ ? 1.5f : 0.f, 0.f};
    }
private:
    float anchor_ = 0, side_ = 0;
    bool anchored_ = false, due_ = false, rested_ = true;
};

// The China House. Its script keeps a speed from 0 to 1 that every counted turn
// lifts and time lowers; the plates want it between 0.2 and 0.7. Turns are handed
// over so that it follows how fast the stick really goes round.
class PlateSpin {
public:
    // `speed` is the script's own, `key` a held key instead of a stick.
    Vec3 look(bool spinning, float angle, bool key, float speed, float dt) {
        constexpr float kTurn = 2 * 3.14159265f;
        // Both directions count alike, but trembling to and fro cancels out.
        if (!spinning || !was_) { turns_ = spinning && !key ? turns_ : 0; want_ = speed + (1 - speed) * .15f; }
        else if (key) want_ = std::min(want_ + dt * .35f, 1.f); // held too long it ends too fast
        else if (dt > 0) {
            const float now = std::clamp(std::remainder(angle - before_, kTurn) / kTurn / dt, -5.f, 5.f);
            turns_ += (now - turns_) * std::min(1.f, dt / .4f);
            // 1.5 turns a second is the middle of the band, with room on both sides.
            const float t = std::abs(turns_);
            want_ = t < .7f ? t * .4f : t < 2.3f ? .45f + (t - 1.5f) * .2f : .61f + (t - 2.3f) * .6f;
        }
        was_ = spinning; before_ = angle;
        // One counted turn lifts the speed by a quarter to a half of what is left,
        // so ask for it half a step early.
        const bool wanted = spinning && speed + (1 - speed) * .15f <= want_;
        side_ += spinning ? 1.f : 0.f; // any angle that always moves on
        return twirl_.look(spinning, side_, wanted);
    }
    float turns() const { return std::abs(turns_); }
private:
    Twirl twirl_;
    float before_ = 0, turns_ = 0, want_ = 0, side_ = 0;
    bool was_ = false;
};

} // namespace nwii::runtime::input
