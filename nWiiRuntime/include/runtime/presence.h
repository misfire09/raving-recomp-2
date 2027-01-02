#pragma once
#include <atomic>
#include <string>

// The status line in Discord: the minigame, the trip with "game 3/6" or Free Play,
// and the time since the game was started. Reads the game's memory, never writes it.
// Without a running Discord, or without an application ID, nothing happens.
namespace nwii::runtime { struct CPUContext; }

namespace nwii::runtime::presence {
// The player's choice. Switching it off takes the status away.
extern std::atomic<bool> g_on;

struct Status {
    std::string details, state; // the two lines
    bool operator==(const Status&) const = default;
};

// What the game is doing now. False while that isn't known, as during loading.
bool describe(CPUContext& ctx, Status& out);

// On the game's thread, as often as you like. Looks once a second and never waits.
void sample(CPUContext& ctx);

// Begins talking to Discord. Only the program with a window calls it, so tests and hidden
// runs never show up there.
void start();

// The message that sets the status. started: seconds since 1970.
std::string message(const Status& status, long long started, unsigned long pid, unsigned nonce);

// Talks to Discord until it refuses the ID. pipe is the name without its last digit.
void run(const char* pipe, const char* application_id, unsigned pause_ms);
}
