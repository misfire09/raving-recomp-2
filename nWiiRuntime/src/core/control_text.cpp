#include "runtime/lockstep.h"
#include "runtime/own_copies.h"
#include "runtime/control_text.h"
#include "input/active_device.h"
#include "runtime/cpu_context.h"
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <unordered_set>

namespace nwii::runtime::control_text {
std::vector<Entry> parse(const std::string& file) {
    std::vector<Entry> out;
    std::istringstream in(file);
    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty() || line[0] == '#') continue;
        std::vector<std::string> part(1);
        for (size_t i = 0; i < line.size(); ++i) {
            if (line[i] == '|') part.emplace_back();
            else if (line[i] == '\\' && i + 1 < line.size() && line[i + 1] == 'n') { part.back() += '\n'; ++i; }
            else part.back() += line[i];
        }
        if (part.size() == 3 && part[0].size() >= 4) {
            out.push_back({part[0], part[1], part[2]});
            // Some lines keep the two characters \\n until they are drawn.
            if (part[0].find('\n') != std::string::npos) {
                for (auto& t : part)
                    for (size_t at; (at = t.find('\n')) != std::string::npos;) t.replace(at, 1, "\\n");
                out.push_back({part[0], part[1], part[2]});
            }
        }
    }
    return out;
}

bool Book::load(const std::vector<Entry>& entries, uint8_t* store, uint32_t address, size_t size) {
    lines_.clear();
    size_t used = 0;
    for (const Entry& entry : entries) {
        Line line{};
        for (int device = 0; device < kDevices; ++device) {
            const std::string text = input::name_buttons(device ? entry.controller : entry.keyboard, (input::Device)device);
            if (text.empty()) continue;
            if (used + text.size() + 1 > size) return false;
            std::memcpy(store + used, text.c_str(), text.size() + 1);
            line.at[device] = address + (uint32_t)used;
            used += text.size() + 1;
        }
        lines_.emplace(entry.original, line);
    }
    return true;
}
uint32_t Book::find(const std::string& text, int device) const {
    const auto it = lines_.find(text);
    return it == lines_.end() || device < 0 || device >= kDevices ? 0 : it->second.at[device];
}

bool mentions_wii(const std::string& text) {
    std::string plain;
    for (size_t i = 0; i < text.size(); ++i) {
        // Skip colour codes: \cFFDCD390\ in the middle of a sentence.
        if (text[i] == '\\' && i + 10 < text.size() && text[i + 1] == 'c' && text[i + 10] == '\\') { i += 10; continue; }
        plain += (char)std::tolower((unsigned char)text[i]);
    }
    for (const char* word : {"wii remote", "nunchuk", "control stick", "control pad", "a button", "b button",
                             "c button", "z button", "1 button", "2 button", "+ button", "plus button", "shake",
                             "shaking", "swing", "tilt", "twist", "raise your", "wrist"})
        if (plain.find(word) != std::string::npos) return true;
    return false;
}

namespace {
constexpr size_t kLongest = 4096;
// All of this belongs to the game's thread.
Book book;
int length_device = 0;

// Read the file at first use and after it changes. Two banks, so a page that is
// being built keeps valid text while the file is read again.
void refresh(CPUContext& ctx) {
    static const char* const named = std::getenv("NWII_CONTROL_TEXT");
    static const std::filesystem::path path = named ? named : "control-text.txt";
    static std::filesystem::file_time_type stamp{};
    static std::chrono::steady_clock::time_point next{};
    static unsigned bank = 0;
    const auto now = std::chrono::steady_clock::now();
    if (now < next) return;
    next = now + std::chrono::seconds(2);
    std::error_code ec;
    const auto written = std::filesystem::last_write_time(path, ec);
    if (ec || written == stamp) return;
    stamp = written;
    std::ifstream in(path, std::ios::binary);
    std::stringstream data;
    data << in.rdbuf();
    constexpr uint32_t size = (kStoreEnd - kStoreAddress) / 2;
    const uint32_t address = kStoreAddress + size * (bank++ & 1);
    const bool ok = book.load(parse(data.str()), ctx.mmu.get_ptr(address), address, size);
    std::printf("[Text] %zu control lines loaded%s\n", book.size(), ok ? "" : ", the rest did not fit");
}

uint32_t swap(CPUContext& ctx, uint32_t address, int device) {
    // The lines themselves come back here when a script passes them on.
    if (address < 0x80000000u || address >= kStoreAddress) return address;
    const uint8_t* const p = ctx.mmu.get_ptr(address);
    // Text needs its terminator within plain memory.
    if (!p || !ctx.mmu.get_ptr(address + kLongest)) return address;
    const void* const end = std::memchr(p, 0, kLongest);
    if (!end || end == p) return address;
    const std::string text((const char*)p, (const char*)end);
    const uint32_t to = book.find(text, device);
    static std::unordered_set<std::string> told; // bounded log, each line once
    if (told.size() < 200 && (to || mentions_wii(text)) && told.insert(text).second)
        std::printf("[Text] %s: %.90s\n", to ? "swapped" : "NO REPLACEMENT", text.c_str());
    return to ? to : address;
}
}

std::atomic<bool> g_title{false};
// "Press A to continue" is the only line of the title screen, and only that screen has it.
// The next line of any other screen, or another level, ends it.
static void note_title(CPUContext& ctx, uint32_t address) {
    if (address < 0x80000000u || address >= kStoreAddress) return; // one of ours, seen before
    static const char start[] = "Press \\p17\\a to continue";
    const char* const p = (const char*)ctx.mmu.get_ptr(address);
    if (!p || !ctx.mmu.get_ptr(address + sizeof(start)) || !*p) return;
    g_title = !std::memcmp(p, start, sizeof(start));
}
static void tell_screen(CPUContext& ctx, uint32_t a) {
    static const bool tell = lockstep::on() && std::getenv("NWII_LOCKSTEP_PROFILE"); // hidden runs have no picture
    static int left = 4000;
    static std::string last;
    if (tell && left > 0) {
        std::string text;
        for (; text.size() < 70; ++a) { const uint8_t* c = ctx.mmu.get_ptr(a); if (!c || !*c) break; text += (char)*c; }
        if (text != last && text.size() > 1) { std::printf("[Screen] %llu %s\n", (unsigned long long)lockstep::frame(), text.c_str()); last = text; --left; }
    }
}
void on_fetch(CPUContext& ctx) {
    refresh(ctx);
    note_title(ctx, ctx.gpr[3]);
    ctx.gpr[3] = swap(ctx, ctx.gpr[3], own_copies::device((int)input::g_device.load()));
    tell_screen(ctx, ctx.gpr[3]);
}
void on_length(CPUContext& ctx) {
    refresh(ctx);
    length_device = own_copies::device((int)input::g_device.load());
    ctx.gpr[3] = swap(ctx, ctx.gpr[3], length_device);
}
void on_build(CPUContext& ctx) {
    tell_screen(ctx, ctx.gpr[6]);
    // Same device as when it was measured: the letters were counted for that one.
    ctx.gpr[6] = swap(ctx, ctx.gpr[6], length_device);
}
}
