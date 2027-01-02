#pragma once
#include <atomic>
#include <chrono>
#include <cstdint>

namespace nwii::runtime {
struct CPUContext;
namespace input { struct WiimoteState; }

// Real time in normal play. In lockstep, time as the game's own clock tells it,
// so everything that shapes controls for the game comes out the same everywhere.
struct GameClock {
    using duration = std::chrono::steady_clock::duration;
    using time_point = std::chrono::steady_clock::time_point;
    static time_point now();
};

// For everyone running their own copy: two copies given the same controls stay
// identical. Game time follows executed code, never the PC's clock. Off unless
// NWII_LOCKSTEP=1. For tests:
//   NWII_LOCKSTEP_REPLAY, _RECORD  controls, one set for every 60th of a second
//   NWII_LOCKSTEP_LOG              checksums of game memory, every _EVERY frames (10)
//   NWII_LOCKSTEP_DUMP             a frame number; all game memory goes to <log>.<frame>.mem
//   NWII_LOCKSTEP_FRAMES           stop after this many
//   NWII_LOCKSTEP_FAST=1           do not hold the game to 60 a second
//   NWII_LOCKSTEP_CHAOS=1          pause at random, like a busy PC
//   NWII_LOCKSTEP_FROM, _TO        level keys (hex): each load of one in FROM gets the next one in TO
//   NWII_LOCKSTEP_PROFILE=300      print where the game spends its time, every so many frames
// To play together without a menu (tests, both on this PC): NWII_COPIES=host or join, and
// NWII_COPIES_INVITE=<file> the host writes and the friend reads. NWII_COPIES_PLAYERS (2),
// NWII_COPIES_LOSS (0 to 1), _DELAY and _UNEVEN (ms each way), _PAUSE=<step>,<steps>, _SLOW=<ms more for every step>.
namespace lockstep {
bool on();
void start(CPUContext& ctx);                 // before the game runs
void poll(CPUContext& ctx);   // the game thread passes here all the time
void skip_ahead(CPUContext& ctx); // the game is in one of its waiting loops
void gx_write(uint64_t value, int bytes); // a write to the graphics pipe
void gx_signal_parsed();      // the parser reached a "finished" or a token
extern std::atomic<bool> drawing; // a window shows the game: let the parser keep up
uint64_t frame();
bool replayed(input::WiimoteState motes[4]); // tests: the next controls from the file, if there is one
uint32_t choose_world(uint32_t key);         // hidden runs only: which minigame a trip loads
}
}
