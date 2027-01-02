#pragma once
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace nwii::runtime {
// Keeps the sound queue as short as the machine allows. The game times its notes
// to the sound it has mixed, so whatever waits here is heard late. The game hands
// over sound in uneven bursts, so the lowest level of the queue is what counts:
// it is held at a small margin by playing very slightly faster or slower. The
// margin grows when the queue runs dry and shrinks again slowly.
class AudioPacer {
public:
    static constexpr int kRate = 32000;
    static constexpr int kLeast = 640, kMost = 3200;  // 20 ms, 100 ms
    static constexpr int kWindow = kRate / 2;         // look at half a second

    int margin() const { return margin_; }
    double speed() const { return speed_; }
    unsigned gaps() const { return gaps_; }
    unsigned cuts() const { return cuts_; }

    // Call often, before adding sound. `queued` frames wait, `incoming` more are
    // about to be added and `elapsed` frames of time have passed.
    void observe(int queued, int incoming, int elapsed) {
        if (queued > 0) { low_ = std::min(low_, queued); dry_ = 0; }
        else if (incoming <= 0) dry_ += elapsed;
        else {
            // A long silence is a loading screen, not a queue that is too short.
            if (started_ && dry_ < kRate / 4) { ++gaps_; quiet_ = 0; margin_ = std::min(margin_ + 160, kMost); }
            // Sound has stopped already: take the time to build the margin up again.
            pad_ = std::max(margin_ - incoming, 0);
            started_ = true; dry_ = window_ = 0; low_ = 1 << 30; speed_ = 1;
            return;
        }
        quiet_ += elapsed;
        if (quiet_ > kRate * 30) { quiet_ = 0; margin_ = std::max(margin_ - 32, kLeast); }
        if ((window_ += elapsed) < kWindow) return;
        if (low_ == 1 << 30) { window_ = 0; return; }
        const int extra = low_ - margin_;
        // Half a percent at most: far below what an ear notices.
        speed_ = extra > -96 && extra < 96 ? 1.0 : 1.0 + std::clamp(extra / (kRate * 2.0), -0.005, 0.005);
        // After a stall the game pays back everything it owed. Skip that at once.
        if (extra > kRate / 20) { drop_ = extra; ++cuts_; speed_ = 1; }
        low_ = 1 << 30; window_ = 0;
    }
    // Add `frames` stereo frames to `out` at the current speed.
    void feed(const int16_t* in, size_t frames, std::vector<int16_t>& out) {
        if (pad_ > 0 && frames) { out.insert(out.end(), (size_t)pad_ * 2, 0); pad_ = 0; rise_ = 0; }
        for (size_t f = 0; f < frames; ++f) {
            float gain = 1;
            if (drop_ > 0) { // fade out, skip, fade in
                if (fade_ < kFade) gain = 1.f - (float)++fade_ / kFade;
                else { if (--drop_ == 0) rise_ = 0; continue; }
            } else if (rise_ < kFade) { gain = (float)++rise_ / kFade; fade_ = 0; }
            for (int c = 0; c < 2; ++c) {
                std::copy(past_[c].begin() + 1, past_[c].end(), past_[c].begin());
                past_[c][3] = in[2 * f + c] * gain;
            }
            for (; at_ < 1.0; at_ += speed_)
                for (int c = 0; c < 2; ++c) out.push_back(curve(past_[c], (float)at_));
            at_ -= 1.0;
        }
    }
private:
    static constexpr int kFade = 64;
    // Smooth curve through four samples, between the middle two.
    static int16_t curve(const std::array<float, 4>& p, float t) {
        const float v = p[1] + 0.5f * t * (p[2] - p[0] + t * (2 * p[0] - 5 * p[1] + 4 * p[2] - p[3] +
                                                            t * (3 * (p[1] - p[2]) + p[3] - p[0])));
        return (int16_t)std::clamp(v, -32768.f, 32767.f);
    }
    std::array<std::array<float, 4>, 2> past_{};
    double at_ = 0, speed_ = 1;
    int margin_ = kLeast, low_ = 1 << 30, window_ = 0, dry_ = 0, quiet_ = 0, drop_ = 0, pad_ = 0, fade_ = 0, rise_ = kFade;
    unsigned gaps_ = 0, cuts_ = 0;
    bool started_ = false;
};
}
