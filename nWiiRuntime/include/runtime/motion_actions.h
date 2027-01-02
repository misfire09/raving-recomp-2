#pragma once
#include <atomic>
#include <cstdint>

namespace nwii::runtime {
struct CPUContext;

namespace input { struct WiimoteState; }
// Fits the controls to the minigame being played. The name comes from the game.
void shape_controls(input::WiimoteState motes[4]);
extern std::atomic<bool> g_main_menu; // also while the game starts
void shape_controls_for(const char* world, input::WiimoteState motes[4]);

// The game's motion queries. Generated code calls motion_query at their start.
enum MotionQuery { kLastMove, kLastMoveVector, kGetAcc, kAccSample, kAccSampleNum, kDistance, kPadDistance, kHorizon, kMotionQueries };

// Returns true when the query was answered here and the game's code must return.
bool motion_query(CPUContext& ctx, int query);
// True for the rhythm game's Wii Remote and Nunchuk models, which are not drawn:
// button_art puts the buttons to use on the plate behind them.
bool hide_model(CPUContext& ctx);
// Snake Charmer: before a part of a model is drawn. True for the Wii Remote's
// body, which is not drawn; its three buttons become large badges.
bool flute_element(CPUContext& ctx);
// Snake Charmer: moves the script's flash to where the badge is.
void flute_flash(CPUContext& ctx);
// Rhythm game: allows for the time between the game's moment and the player's.
void song_timing(CPUContext& ctx);
// Rodeo: shows the plate behind the Remote that demonstrates the next trick.
void bull_plate(CPUContext& ctx);
} // namespace nwii::runtime
