#pragma once
#include <string>

namespace nwii::runtime {
struct CPUContext;
// The program's own record of a run: game-log.txt beside it, and game-log-old.txt from the run
// before, at most 5 MB each. Off when the output already goes somewhere (the playtest launcher).
// Names of user folders are taken out. The uninstaller removes exactly these two names.
namespace game_log {
bool start(const wchar_t* folder = nullptr); // first thing in main; false changes nothing
std::string game_state(CPUContext& ctx);     // address, link register, callers, level
void game_stopped(CPUContext& ctx, const char* why); // the game's code cannot go on: the program is about to close itself
bool stopped_itself();
void guard_stack(); // in a thread that nests deeply
}
}
