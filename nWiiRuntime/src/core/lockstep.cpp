#include "runtime/lockstep.h"
#include "input/input_manager.h"
#include "runtime/cpu_context.h"
#include "runtime/event_scheduler.h"
#include "runtime/own_copies.h"
#include "runtime/hw/hw.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <random>
#include <string>
#include <thread>
#include <vector>

namespace nwii::runtime {
static CPUContext* g_game = nullptr;
namespace hw { void pe_signal_finish(); void pe_signal_token(uint32_t token, bool raise_interrupt); }

GameClock::time_point GameClock::now() {
    if (!lockstep::on()) return std::chrono::steady_clock::now();
    const uint64_t t = g_game ? g_game->read_timebase() : 0, f = g_game ? g_game->tb_freq : 1;
    // An hour in, so that "long ago" stays before the start.
    return time_point(std::chrono::duration_cast<duration>(std::chrono::seconds(3600 + t / f) + std::chrono::nanoseconds(t % f * 1000000000 / f)));
}

namespace lockstep {
namespace {
const char* text(const char* name) { const char* v = std::getenv(name); return v && *v ? v : nullptr; }
uint64_t number(const char* name, uint64_t otherwise) { const char* v = text(name); return v ? std::strtoull(v, nullptr, 10) : otherwise; }

// One controller, before the minigame's own arrangement. Written to files as it is.
#pragma pack(push, 1)
struct Packet {
    uint32_t buttons = 0;
    float ir_x = .5f, ir_y = .5f, stick_x = 0, stick_y = 0, tilt_x = 0, tilt_y = 0, swing_x = 0, swing_y = 0, right_x = 0, right_y = 0;
    uint8_t flags = 0;
    int8_t err = -1;
};
#pragma pack(pop)
static_assert(sizeof(Packet) == 46);
Packet pack(const input::WiimoteState& s) {
    return {s.buttons, s.ir_x, s.ir_y, s.stick_x, s.stick_y, s.tilt_x, s.tilt_y, s.swing_x, s.swing_y, s.right_x, s.right_y,
            (uint8_t)(s.shake_remote | s.shake_nunchuk << 1 | s.left_shoulder << 2 | s.right_shoulder << 3 | s.pad_x << 4 | s.pad_b << 5), s.err};
}
input::WiimoteState unpack(const Packet& p) {
    input::WiimoteState s{};
    s.buttons = p.buttons; s.ir_x = p.ir_x; s.ir_y = p.ir_y; s.stick_x = p.stick_x; s.stick_y = p.stick_y;
    s.tilt_x = p.tilt_x; s.tilt_y = p.tilt_y; s.swing_x = p.swing_x; s.swing_y = p.swing_y; s.right_x = p.right_x; s.right_y = p.right_y;
    s.shake_remote = p.flags & 1; s.shake_nunchuk = p.flags & 2; s.left_shoulder = p.flags & 4;
    s.right_shoulder = p.flags & 8; s.pad_x = p.flags & 16; s.pad_b = p.flags & 32; s.err = p.err;
    return s;
}

constexpr size_t kRegion = 65536;
uint64_t checksum(const void* data, size_t size) {
    uint64_t h[4] = {1, 2, 3, 4};
    const auto* p = (const uint8_t*)data;
    for (; size >= 32; size -= 32, p += 32)
        for (int i = 0; i < 4; ++i) { uint64_t w; std::memcpy(&w, p + i * 8, 8); h[i] = (h[i] ^ w) * 0x9E3779B97F4A7C15ull; h[i] ^= h[i] >> 29; }
    for (; size; --size, ++p) h[0] = (h[0] ^ *p) * 0x9E3779B97F4A7C15ull;
    for (int i = 1; i < 4; ++i) h[0] = (h[0] ^ h[i] ^ h[i] >> 32) * 0x9E3779B97F4A7C15ull;
    return h[0];
}

uint64_t frames = 0, next_blank = 0;
FILE *replay = nullptr, *record = nullptr, *log = nullptr;
std::string log_path;

void write_log(CPUContext& ctx) {
    const uint64_t dump = number("NWII_LOCKSTEP_DUMP", 0);
    static const uint64_t every = std::max<uint64_t>(1, number("NWII_LOCKSTEP_EVERY", 10));
    if (frames % every == 0) {
        // Frame, clock, registers, then each 64 KB of both memories.
        std::vector<uint64_t> line{frames, ctx.read_timebase(), ctx.pc,
            checksum(ctx.gpr.data(), sizeof(ctx.gpr)) ^ checksum(ctx.fpr.data(), sizeof(ctx.fpr))};
        for (size_t at = 0; at < ctx.mmu.MEM1_SIZE; at += kRegion) line.push_back(checksum(ctx.mmu.mem1.data() + at, kRegion));
        for (size_t at = 0; at < ctx.mmu.MEM2_SIZE; at += kRegion) line.push_back(checksum(ctx.mmu.mem2.data() + at, kRegion));
        std::fwrite(line.data(), 8, line.size(), log);
        std::fflush(log);
    }
    if (dump && (frames == dump || frames == dump + 1)) // two in a row: what one frame changes
        if (FILE* f = std::fopen((log_path + "." + std::to_string(frames) + ".mem").c_str(), "wb")) {
            std::fwrite(ctx.mmu.mem1.data(), 1, ctx.mmu.MEM1_SIZE, f);
            std::fwrite(ctx.mmu.mem2.data(), 1, ctx.mmu.MEM2_SIZE, f);
            std::fclose(f);
        }
}

// A 60th of a second of game time has passed: the only place controls come in.
void next_frame(CPUContext& ctx) {
    static const uint64_t last = number("NWII_LOCKSTEP_FRAMES", 0);
    ++frames;
    auto& manager = input::InputManager::get();
    input::WiimoteState motes[4];
    if (own_copies::on()) { // it waits for everybody's controls and keeps the pace itself
        static int leaving = 0;
        if (own_copies::next(ctx, motes)) {
            manager.latch(motes);
            static const uint64_t slow = number("NWII_COPIES_SLOW", 0);
            if (slow) std::this_thread::sleep_for(std::chrono::milliseconds(slow));
            if (log) write_log(ctx);
            if (last && frames >= last) {
                if (log) std::fflush(log);
                std::this_thread::sleep_for(std::chrono::seconds(2)); // others may still need our last controls
                std::_Exit(0);
            }
        } else {
            // The window is closed and all is saved, or about to be. Some minigames never return.
            std::this_thread::sleep_for(std::chrono::milliseconds(16));
            if (++leaving > 120) std::_Exit(0);
        }
        return;
    }
    manager.waiting(motes);
    Packet all[4];
    for (int i = 0; i < 4; ++i) all[i] = pack(motes[i]);
    if (replay && std::fread(all, sizeof(all), 1, replay) != 1)
        for (Packet& p : all) { const int8_t err = p.err; p = {}; p.err = err; } // over: nothing is held any more
    if (record) std::fwrite(all, sizeof(all), 1, record);
    for (int i = 0; i < 4; ++i) motes[i] = unpack(all[i]);
    manager.latch(motes);
    if (log) write_log(ctx);

    static const bool chaos = text("NWII_LOCKSTEP_CHAOS"), fast = text("NWII_LOCKSTEP_FAST");
    if (chaos) {
        static std::mt19937 dice{std::random_device{}()};
        if (dice() % 4 == 0) std::this_thread::sleep_for(std::chrono::milliseconds(dice() % 12));
    }
    if (!fast) {
        using Real = std::chrono::steady_clock;
        static auto due = Real::now();
        due += std::chrono::nanoseconds(1000000000 / 60);
        if (Real::now() - due > std::chrono::milliseconds(100)) due = Real::now();
        std::this_thread::sleep_until(due);
    }
    if (last && frames >= last) {
        for (FILE* f : {record, log}) if (f) std::fflush(f);
        ctx.is_running = false;
        if (frames >= last + 60) std::_Exit(0); // some minigames never return to the outer loop that checks it
    }
}

std::atomic<uint64_t> parsed{0};
uint64_t sent = 0;
} // namespace

std::atomic<bool> drawing{false};
bool on() { static const bool yes = text("NWII_LOCKSTEP") != nullptr; return yes; }
uint64_t frame() { return frames; }
bool replayed(input::WiimoteState motes[4]) {
    if (!replay) return false;
    Packet all[4];
    if (std::fread(all, sizeof(all), 1, replay) != 1) for (Packet& p : all) p = {};
    for (int i = 0; i < 4; ++i) motes[i] = unpack(all[i]);
    return true;
}

void start(CPUContext& ctx) {
    if (!on()) return;
    g_game = &ctx;
#ifdef _WIN32
    _set_FMA3_enable(0); // sin and the like differ in the last digit between processors otherwise
#endif
    if (const char* p = text("NWII_LOCKSTEP_REPLAY"))
        if (!(replay = std::fopen(p, "rb"))) { std::printf("[Lockstep] cannot read %s\n", p); std::exit(2); }
    if (const char* p = text("NWII_LOCKSTEP_RECORD")) record = std::fopen(p, "wb");
    if (const char* p = text("NWII_LOCKSTEP_LOG")) { log_path = p; log = std::fopen(p, "wb"); }
    std::printf("[Lockstep] on\n");
}

// The game only waits: go straight to whatever happens next.
void skip_ahead(CPUContext& ctx) {
    uint64_t& now = ctx.inst_count.value;
    uint64_t next = next_blank; // what is already due may have to wait for something later
    const uint64_t timer = ctx.dec_written_tb + ctx.dec_value, event = EventScheduler::get().next_due();
    if (ctx.dec_irq_pending && timer > now) next = std::min(next, timer);
    if (event > now) next = std::min(next, event);
    if (next > now) now = next | 1;
}

uint32_t choose_world(uint32_t key) {
    auto keys = [](const char* name) {
        std::vector<uint32_t> v;
        for (const char* p = text(name); p && *p;) { char* end; v.push_back((uint32_t)std::strtoul(p, &end, 16)); p = *end ? end + 1 : end; }
        return v;
    };
    static const std::vector<uint32_t> from = keys("NWII_LOCKSTEP_FROM"), to = keys("NWII_LOCKSTEP_TO");
    static size_t next = 0;
    if (number("NWII_LOCKSTEP_PROFILE", 0)) std::printf("[Lockstep] frame %llu loads %08x%s", (unsigned long long)frames, key, "\n");
    if (next < to.size() && std::find(from.begin(), from.end(), key) != from.end()) {
        std::printf("[Lockstep] level %08x becomes %08x\n", key, to[next]);
        return to[next++];
    }
    return key;
}

void poll(CPUContext& ctx) {
    // shortcut: a guess at how fast the Wii would be, to be measured in play. Too high
    // and busy scenes drop to half speed, too low and waiting loops take long.
    static const uint64_t rate = std::max<uint64_t>(2, number("NWII_LOCKSTEP_RATE", 8)) & ~1ull;
    uint64_t& now = ctx.inst_count.value; // stays odd, see GuestCounter
    now += rate;
    static const uint64_t profile = number("NWII_LOCKSTEP_PROFILE", 0);
    if (profile) { // where the game spends its time
        static std::map<uint32_t, uint64_t> where;
        static uint64_t polls = 0, shown = 0;
        ++where[ctx.pc]; ++polls;
        if (frames >= shown + profile) {
            std::vector<std::pair<uint64_t, uint32_t>> top;
            for (auto& [pc, n] : where) top.push_back({n, pc});
            std::sort(top.rbegin(), top.rend());
            std::printf("[Lockstep] frame %llu, %llu polls:", (unsigned long long)frames, (unsigned long long)polls);
            for (size_t i = 0; i < top.size() && i < 8; ++i) std::printf(" %08x %llu", top[i].second, (unsigned long long)top[i].first);
            std::printf("\n"); std::fflush(stdout);
            where.clear(); polls = 0; shown = frames;
        }
    }
    const uint64_t period = ctx.tb_freq / 60;
    if (!next_blank) next_blank = now + period;
    if (ctx.pc == 0x800B7D34 || ctx.pc == 0x800B7D44) skip_ahead(ctx); // the scheduler's idle loop
    if (now >= next_blank) {
        next_blank += period;
        next_frame(ctx);
        ctx.vblank_pending = true;
    }
}

// The graphics chip tells the game when it has drawn everything. Here that comes
// a fixed time after the game asks, however long this PC takes.
void gx_write(uint64_t value, int bytes) {
    static bool command = false;
    const bool load = command && bytes == 4;
    command = bytes == 1 && value == 0x61;
    if (!load) return;
    const uint32_t reg = (uint32_t)value >> 24, v = (uint32_t)value & 0xFFFFFF;
    const bool finish = reg == 0x45 && (v & 0xF) == 2;
    if (!finish && reg != 0x47 && reg != 0x48) return;
    ++sent;
    EventScheduler::get().schedule_after(g_game->tb_freq / 1000, [=, mine = sent](CPUContext&, uint64_t) {
        // The parser reads the game's memory. Give it time to finish before the game reuses it.
        for (int i = 0; drawing && parsed < mine && i < 100; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        if (finish) hw::pe_signal_finish(); else hw::pe_signal_token(v & 0xFFFF, reg == 0x48);
    });
}
void gx_signal_parsed() { ++parsed; }
} // namespace lockstep
} // namespace nwii::runtime
