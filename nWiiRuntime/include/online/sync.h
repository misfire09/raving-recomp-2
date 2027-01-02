#pragma once
#include "input/input_source.h"
#include <array>
#include <cstdint>
#include <deque>
#include <vector>

namespace nwii::runtime::online {

// Everyone runs their own copy of the game. This decides which controls count in which
// step, so that every copy uses the same ones. It knows no network and no game: it takes
// the time and messages as arguments, and hands out messages to be sent.
//
// Friends are connected only to the host, who passes everybody's controls on at once.
// A press counts `delay` steps after it was made. A step runs when all controls for it
// are there. Everything that must happen in the same step everywhere (pausing, a friend
// leaving) travels inside the controls.
using Pad = std::array<uint8_t, 26>;
Pad write_pad(const input::WiimoteState& state, bool paused);
input::WiimoteState read_pad(const Pad& pad);
bool paused(const Pad& pad);

class Sync {
public:
    static constexpr int kMinDelay = 2, kMaxDelay = 15;
    // `seats` has bit 0 for player 1 (the host), and so on.
    void begin(int me, unsigned seats, int delay);

    // My controls now, once per step. Host: `menu` also takes the Remotes of friends who left away.
    void offer(const Pad& mine, bool menu = false);
    int missing() const;                 // the player whose controls the next step waits for, or 0
    void take(Pad out[4]);               // the next step's controls; only when missing() is 0
    uint32_t step() const { return step_; }
    // A check on this copy's memory after some step.
    void checksum(uint32_t step, uint32_t sum);
    uint32_t split_at() const { return split_; } // first step where a copy differed, or 0
    int split_with() const { return split_with_; }

    // Host: from now on the host lets this player's controls go.
    void retire(int player);
    bool retired(int player) const { return retired_ >> (player - 1) & 1; }
    // Host: how long a message takes to a player (half the ping) and how uneven that is, in ms.
    void link(int player, double one_way, double uneven);
    int delay() const { return delay_; }
    // How many steps this copy is ahead of the others (negative: behind).
    double ahead() const;
    // Milliseconds to add to this step, so all copies stay side by side.
    double pace() const;

    // One message for this player. Repeats everything they have not confirmed.
    std::vector<uint8_t> message(int to, double now);
    bool fresh(int to) const; // there are controls this player has not been sent
    void receive(int from, const uint8_t* data, size_t size, double now);

private:
    struct Stream { uint32_t first = 0; std::deque<Pad> pads; uint32_t end() const { return first + (uint32_t)pads.size(); } };
    struct Other { uint32_t have[4] = {}, sent[4] = {}; uint32_t step = 0; double at = 0, one_way = 0, uneven = 0, lead = 0; bool heard = false; };
    void compare(int from, uint32_t step, uint32_t sum);
    void trim();
    bool seat(int player) const { return seats_ >> (player - 1) & 1; }
    int me_ = 1, delay_ = 3, split_with_ = 0;
    unsigned seats_ = 1, retired_ = 0;
    uint32_t step_ = 0, split_ = 0;
    Stream streams_[4];
    Other others_[4];
    std::array<std::pair<uint32_t, uint32_t>, 256> sums_{};      // by step: mine
    struct Heard { uint32_t step = 0, sum = 0; };
    std::array<Heard, 256> early_[4]{};                          // theirs, for steps I have not reached
};
}
