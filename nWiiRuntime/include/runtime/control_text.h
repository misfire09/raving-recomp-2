#pragma once
#include <cstdint>
#include <atomic>
#include <string>
#include <unordered_map>
#include <vector>

namespace nwii::runtime {
struct CPUContext;
}
namespace nwii::runtime::control_text {
// The game's own instructions describe a Wii Remote and Nunchuk. A plain text
// file lists lines to swap for ones that match the device in use:
//     original line|keyboard and mouse line|controller line
// "\n" stands for a line break and # starts a comment. The file is read again
// whenever it changes, so wording can be corrected while the game runs.
struct Entry { std::string original, keyboard, controller; };
std::vector<Entry> parse(const std::string& file);

// Every line in every device's wording, written once to a block of guest memory
// the game never uses. The game's own text is not modified.
class Book {
public:
    // False when the wording does not fit in `size` bytes.
    bool load(const std::vector<Entry>& entries, uint8_t* store, uint32_t address, size_t size);
    // Guest address of the wording for `device` (0 keyboard and mouse, else a
    // pad), or 0 when this text has no replacement.
    uint32_t find(const std::string& text, int device) const;
    size_t size() const { return lines_.size(); }
private:
    static constexpr int kDevices = 4;
    struct Line { uint32_t at[kDevices]; };
    std::unordered_map<std::string, Line> lines_;
};
// True for a line that still talks about Wii controls.
bool mentions_wii(const std::string& text);

// The game builds its letters from a text once, so a line has to be right when it
// is asked for. These run on the game's thread at those moments.
void on_fetch(CPUContext& ctx);  // r3: the text a script asked for
void on_length(CPUContext& ctx); // r3: text about to be measured
void on_build(CPUContext& ctx);  // r6: the same text, about to become letters

extern std::atomic<bool> g_title; // the title screen is up

// End of the game's own MEM2 areas; the lines live between here and the top.
inline constexpr uint32_t kStoreAddress = 0x93F00000u, kStoreEnd = 0x94000000u;
}
