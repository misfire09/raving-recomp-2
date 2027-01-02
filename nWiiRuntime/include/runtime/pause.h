#pragma once
#include <atomic>
namespace nwii::runtime {
struct CPUContext;
// Stops the game's own processor and its clock, so nothing in the game notices
// the time that passed.
extern std::atomic<bool> g_game_paused;
void set_game_paused(bool paused);
void wait_while_paused(CPUContext& ctx); // guest thread, between instructions
}
