#pragma once
#include <atomic>

// A wider view for a game made for 4:3. The Wii's 640 pixels are shown over 16:9, and
// everything drawn through a game camera is narrowed to match. So 3D scenes show a third
// more across, and menus and text keep their shape in the middle.
namespace nwii::runtime { struct CPUContext; }
namespace nwii::runtime::widescreen {
inline std::atomic<bool> g_on{false}; // set from the settings
// When everyone runs their own copy, what is in the game's memory has to be the same for all:
// 0 or 1 is their common choice for culling, fades and text panels, -1 is normal play. The
// projection then stays 4:3 in memory with a mark in its last bits, and each picture is widened,
// or not, while drawing.
inline std::atomic<int> g_shared{-1};
inline bool in_memory() { const int s = g_shared; return s < 0 ? (bool)g_on : s != 0; }
constexpr unsigned kMark = 0xA5; // in the last 8 bits: a 60,000th part, far below a pixel
constexpr float kWider = 4.f / 3.f;   // 16:9 against 4:3

// The game's own screen positions run from 0 to 1 over the 4:3 middle.
inline float to_game(float across) { return g_on ? 0.5f + (across - 0.5f) * kWider : across; }

// Hooks at the start of the game's functions.
bool on_projection(CPUContext& ctx, void (*original)(CPUContext&)); // GXSetProjection; true: done, the original ran inside
bool on_cull_planes(CPUContext& ctx, void (*original)(CPUContext&)); // CAM_Engine_ComputePlans; true: done
void on_fade_corner(CPUContext& ctx); // CAM_2Dto3D
void on_text_corner(CPUContext& ctx); // CAM_2Dto3DCamera2
}
