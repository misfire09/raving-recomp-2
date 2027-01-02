#pragma once
#include <atomic>
#include <cstdint>
// Swaps the game's Wii button pictures for ones that match the device in use.
namespace nwii::runtime::button_art {
// How the current minigame uses the buttons, set by motion_actions.cpp.
enum Style { kUsual = 0, kRhythm = 1 /* and swimming */, kFlute = 2, kBull = 3 /* rodeo */ };
extern std::atomic<int> g_style;
// What the rhythm game's special section wants from each player.
enum Prompt { kTwirl = 0, kShakeBoth = 1, kShakeTurns = 2 /* swimming */, kRock = 3, kJump = 4 /* rodeo */ };
extern std::atomic<int> g_prompt[4];
constexpr int kFrames = 12; // pictures in one round of a moving prompt

// Which picture this is, from the hash of its undecoded texels. 0 means none.
int identify(uint64_t texels, uint32_t width, uint32_t height);
// The same for the Snake Charmer's three plain colours, whose texels are all alike.
int identify_plain(const uint8_t* rgba, uint32_t width, uint32_t height);
// Keep the game's version of a picture that is only partly redrawn.
void remember(int picture, const uint8_t* rgba, uint32_t width, uint32_t height);
// Draw the picture for a device and style, as RGBA rows in the game's order.
// size receives the side of the square image. For tests as well as the game.
// Moving pictures take frame = prompt * kFrames + step.
const uint8_t* draw(int picture, int device, int style, uint32_t& size, int frame = 0);
// The GL texture to use now. GL thread only.
unsigned texture(int picture);
// True while a plate with a prompt is on screen.
bool plate_shown();
// How many times larger than the game's own a texture from here is, else 1.
int scale(unsigned texture);
}
