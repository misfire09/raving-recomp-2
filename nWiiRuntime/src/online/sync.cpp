#include "online/sync.h"
#include <algorithm>
#include <cmath>
#include <cstring>

namespace nwii::runtime::online {
namespace {
constexpr uint32_t kAhead = 600;      // nobody can be further ahead than this
constexpr size_t kLargest = 1100;     // bytes in a message
void put32(std::vector<uint8_t>& v, uint32_t x) { for (int i = 0; i < 4; ++i) v.push_back((uint8_t)(x >> 8 * i)); }
struct In {
    const uint8_t* p; size_t left; bool ok = true;
    uint32_t get(int n) {
        if (left < (size_t)n) { ok = false; left = 0; return 0; }
        uint32_t x = 0;
        for (int i = 0; i < n; ++i) x |= (uint32_t)p[i] << 8 * i;
        p += n; left -= n;
        return x;
    }
};
}

Pad write_pad(const input::WiimoteState& s, bool paused) {
    Pad out{};
    for (int i = 0; i < 4; ++i) out[i] = (uint8_t)(s.buttons >> 8 * i);
    const float v[10] = {s.ir_x, s.ir_y, s.stick_x, s.stick_y, s.tilt_x, s.tilt_y, s.swing_x, s.swing_y, s.right_x, s.right_y};
    for (int i = 0; i < 10; ++i) {
        const int16_t n = (int16_t)std::lround(std::clamp(std::isfinite(v[i]) ? v[i] : 0.f, -7.9f, 7.9f) * 4096);
        out[4 + i * 2] = (uint8_t)n; out[5 + i * 2] = (uint8_t)(n >> 8);
    }
    out[24] = (uint8_t)((int)s.shake_remote | s.shake_nunchuk << 1 | s.left_shoulder << 2 | s.right_shoulder << 3 | s.pad_x << 4 | s.pad_b << 5 | (int)paused << 6);
    out[25] = (uint8_t)s.err;
    return out;
}
input::WiimoteState read_pad(const Pad& in) {
    input::WiimoteState s{};
    // The buttons a Wii Remote and Nunchuk have, without Home.
    s.buttons = (in[0] | in[1] << 8 | in[2] << 16 | (uint32_t)in[3] << 24) & 0x7F1F;
    float v[10];
    // The pointer goes a little past the edges in widescreen.
    for (int i = 0; i < 10; ++i) v[i] = std::clamp((int16_t)(in[4 + i * 2] | in[5 + i * 2] << 8) / 4096.f, i == 6 || i == 7 ? -8.f : -1.f, i == 6 || i == 7 ? 8.f : i < 2 ? 2.f : 1.f);
    s.ir_x = v[0]; s.ir_y = v[1]; s.stick_x = v[2]; s.stick_y = v[3]; s.tilt_x = v[4]; s.tilt_y = v[5];
    s.swing_x = v[6]; s.swing_y = v[7]; s.right_x = v[8]; s.right_y = v[9];
    const int f = in[24];
    s.shake_remote = f & 1; s.shake_nunchuk = f & 2; s.left_shoulder = f & 4;
    s.right_shoulder = f & 8; s.pad_x = f & 16; s.pad_b = f & 32;
    s.err = in[25] ? -1 : 0;
    return s;
}
bool paused(const Pad& pad) { return pad[24] & 64; }

void Sync::begin(int me, unsigned seats, int delay) {
    *this = Sync{};
    me_ = me; seats_ = seats | 1;
    delay_ = std::clamp(delay, kMinDelay, kMaxDelay);
}

void Sync::offer(const Pad& mine, bool menu) {
    // A longer delay repeats this once or twice, a shorter one skips a turn.
    auto fill = [&](int player, const Pad& pad) {
        Stream& s = streams_[player - 1];
        while (s.end() <= step_ + (uint32_t)delay_) s.pads.push_back(pad);
    };
    fill(me_, mine);
    if (me_ == 1)
        for (int p = 2; p <= 4; ++p)
            if (seat(p) && retired(p)) {
                // An idle Remote: some scripts wait for a lost one, for everybody.
                input::WiimoteState idle{};
                idle.ir_x = idle.ir_y = .5f; idle.err = menu ? -1 : 0;
                fill(p, write_pad(idle, false));
            }
}
int Sync::missing() const {
    for (int p = 1; p <= 4; ++p) if (seat(p) && streams_[p - 1].end() <= step_) return p;
    return 0;
}
void Sync::take(Pad out[4]) {
    input::WiimoteState gone{};
    gone.ir_x = gone.ir_y = .5f; gone.err = -1;
    for (int p = 1; p <= 4; ++p) {
        const Stream& s = streams_[p - 1];
        out[p - 1] = seat(p) && step_ >= s.first && step_ < s.end() ? s.pads[step_ - s.first] : write_pad(gone, false);
    }
    ++step_;
    trim();
}
void Sync::trim() {
    // Keep what somebody may still need.
    for (int p = 1; p <= 4; ++p) {
        uint32_t keep = step_;
        for (int o = 1; o <= 4; ++o)
            if (o != me_ && o != p && seat(o) && !retired(o) && (me_ == 1 || (o == 1 && p == me_))) keep = std::min(keep, others_[o - 1].have[p - 1]);
        Stream& s = streams_[p - 1];
        while (s.first < keep && !s.pads.empty()) { s.pads.pop_front(); ++s.first; }
    }
}

void Sync::checksum(uint32_t step, uint32_t sum) {
    sums_[step % sums_.size()] = {step, sum};
    for (int p = 1; p <= 4; ++p) {
        const Heard& h = early_[p - 1][step % sums_.size()];
        if (h.step == step && step) compare(p, step, h.sum);
    }
}
void Sync::compare(int from, uint32_t step, uint32_t sum) {
    const auto& mine = sums_[step % sums_.size()];
    if (mine.first != step) { early_[from - 1][step % sums_.size()] = {step, sum}; return; }
    if (mine.second != sum && (!split_ || step < split_)) { split_ = step; split_with_ = from; }
}

void Sync::retire(int player) { if (me_ == 1 && player >= 2 && player <= 4) retired_ |= 1u << (player - 1); }

void Sync::link(int player, double one_way, double uneven) {
    if (player < 2 || player > 4) return;
    others_[player - 1].one_way = one_way; others_[player - 1].uneven = uneven;
    // The longest way any controls go: friend to host to friend.
    double far = 0, second = 0, rough = 0;
    for (int p = 2; p <= 4; ++p) {
        if (!seat(p) || retired(p)) continue;
        const Other& o = others_[p - 1];
        if (o.one_way > far) { second = far; far = o.one_way; } else second = std::max(second, o.one_way);
        rough = std::max(rough, o.uneven);
    }
    // One step more covers the moment between two steps, and one lost message.
    const double need = (far + second + rough) * 60 / 1000 + 1.5;
    const int want = std::clamp((int)std::ceil(need), kMinDelay, kMaxDelay);
    // Longer at once, shorter only when clearly enough, or it goes up and down all the time.
    if (want > delay_ || need < delay_ - 1.5) delay_ += want > delay_ ? want - delay_ : -1;
}

double Sync::ahead() const {
    double most = 0;
    bool any = false;
    for (int p = 1; p <= 4; ++p) {
        if (p == me_ || !seat(p) || retired(p) || !others_[p - 1].heard) continue;
        const double lead = others_[p - 1].lead;
        most = any ? std::max(most, lead) : lead; // ahead of the slowest
        any = true;
    }
    return any ? most : 0;
}

double Sync::pace() const {
    const double a = ahead();
    return a > 0.5 ? std::min((a - 0.5) * 0.8, 3.0) : a < -0.5 ? std::max((a + 0.5) * 0.4, -0.5) : 0;
}

// step u32, delay u8, seats retired u8, my way to you u8 (host), have[4] u32, three checks {u32, u32}, then for each
// stream: player u8, first u32, count u8, pads.
std::vector<uint8_t> Sync::message(int to, double now) {
    std::vector<uint8_t> out;
    out.reserve(kLargest);
    put32(out, step_);
    out.push_back((uint8_t)delay_);
    out.push_back((uint8_t)retired_);
    out.push_back((uint8_t)std::clamp(std::lround(me_ == 1 ? others_[to - 1].one_way : 0), 0l, 255l));
    for (const Stream& s : streams_) put32(out, s.end());
    for (uint32_t k = 1; k <= 3; ++k) {
        const auto& s = step_ >= k ? sums_[(step_ - k) % sums_.size()] : sums_[0];
        put32(out, s.first); put32(out, s.second);
    }
    (void)now;
    int streams = 0;
    for (int p = 1; p <= 4; ++p) streams += seat(p) && p != to && (me_ == 1 || p == me_);
    const size_t each = streams ? (kLargest - out.size()) / streams : 0;
    for (int p = 1; p <= 4; ++p) {
        if (!seat(p) || p == to || (me_ != 1 && p != me_)) continue;
        const Stream& s = streams_[p - 1];
        const uint32_t from = std::max(s.first, others_[to - 1].have[p - 1]);
        const uint32_t count = from < s.end() ? std::min<uint32_t>(s.end() - from, (uint32_t)((each - 6) / sizeof(Pad))) : 0;
        if (!count) continue;
        out.push_back((uint8_t)p);
        put32(out, from);
        others_[to - 1].sent[p - 1] = std::max(others_[to - 1].sent[p - 1], from + count);
        out.push_back((uint8_t)count);
        for (uint32_t i = 0; i < count; ++i) { const Pad& pad = s.pads[from - s.first + i]; out.insert(out.end(), pad.begin(), pad.end()); }
    }
    return out;
}

bool Sync::fresh(int to) const {
    for (int p = 1; p <= 4; ++p)
        if (seat(p) && p != to && (me_ == 1 || p == me_) && others_[to - 1].sent[p - 1] < streams_[p - 1].end()) return true;
    return false;
}

void Sync::receive(int from, const uint8_t* data, size_t size, double now) {
    if (from < 1 || from > 4 || from == me_ || !seat(from) || (me_ != 1 && from != 1) || retired(from)) return;
    In in{data, size};
    Other& o = others_[from - 1];
    const uint32_t step = in.get(4);
    const int delay = (int)in.get(1);
    const unsigned retired = in.get(1), way = in.get(1);
    uint32_t have[4], sum_step[3], sum[3];
    for (uint32_t& h : have) h = in.get(4);
    for (int i = 0; i < 3; ++i) { sum_step[i] = in.get(4); sum[i] = in.get(4); }
    if (!in.ok) return;
    for (int p = 0; p < 4; ++p) if (have[p] <= streams_[p].end()) o.have[p] = std::max(o.have[p], have[p]);
    if (me_ != 1) {
        delay_ = std::clamp(delay, kMinDelay, kMaxDelay);
        retired_ = retired & ~1u;
        o.one_way = way;
    }
    if (step >= o.step) {
        o.step = step;
        // They have gone on since they wrote this.
        const double lead = (double)step_ - (step + o.one_way * 60 / 1000);
        o.lead = o.heard ? o.lead * 0.95 + lead * 0.05 : lead;
        o.heard = true; o.at = now;
    }
    for (int i = 0; i < 3; ++i) if (sum_step[i]) compare(from, sum_step[i], sum[i]);
    while (in.left) {
        const int player = (int)in.get(1);
        const uint32_t first = in.get(4), count = in.get(1);
        if (!in.ok || player < 1 || player > 4 || !seat(player) || player == me_ || in.left < count * sizeof(Pad)) return;
        if (me_ == 1 && player != from) return; // a friend speaks only for themselves
        Stream& s = streams_[player - 1];
        for (uint32_t i = 0; i < count; ++i, in.p += sizeof(Pad), in.left -= sizeof(Pad)) {
            if (first + i != s.end() || s.end() > step_ + kAhead) continue;
            Pad pad;
            std::memcpy(pad.data(), in.p, pad.size());
            s.pads.push_back(pad);
        }
    }
}
}
