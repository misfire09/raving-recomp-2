#pragma once
#include "input/input_source.h"
#include "online/copies.h"
#include <string>

namespace nwii::runtime {
struct CPUContext;

// Joins online::Copies (everyone runs their own copy of the game) to the game, the menu and
// the log. Such a session needs the game's clock in lockstep from the first instruction, so
// the program starts anew for it, and the game waits until everybody in the lobby is ready.
namespace own_copies {
bool on();                              // this run is for playing together that way
void restart(bool together);            // asks the main thread to quit and start anew
bool wants_restart();
void start_anew();                      // main thread, everything saved and closed

void begin();                           // main thread, before the game's thread starts
void update();                          // main thread, all the time: lobby, notices, log
online::Copies::View view();
void start_game();                      // host, from the lobby
bool held();                            // the game stands still, so no sound either

int device(int mine);                   // whose button names go into long texts
// Game thread.
void wait_for_start(CPUContext& ctx);
bool next(CPUContext& ctx, input::WiimoteState motes[4]);
}
}
