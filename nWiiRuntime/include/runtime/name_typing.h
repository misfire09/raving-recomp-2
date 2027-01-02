#pragma once
#include <cstdint>

// Typing a name on the PC keyboard while the game shows its own letter keys
// ("Enter your name", "Enter a name for this trip!").
namespace nwii::runtime { struct CPUContext; }
namespace nwii::runtime::name_typing {
// The game asks whether the pointer is on text `r4` of object `r3`. True when answered here.
bool on_hover(CPUContext& ctx);
// Its two halves: the game drew the keys (slot of the "0" key), and whether the wanted
// key is this one (-1: let the game decide).
void keyboard_seen(int first_slot);
int answer(int slot);
// Points at the wanted key and presses A, in the same reading of the Remote.
void apply(uint32_t& buttons, float& ir_x, float& ir_y);

// Host side. '\b' deletes and '\n' chooses Next. Characters without a key are ignored.
void type(const char* text);
bool active();
// While true the keyboard must not act as a controller. It stays true after the
// screen closes until every key is up, so Enter does not press a button behind it.
bool keys_blocked(bool any_key_down);
}
