#include "runtime/cpu_context.h"
#include "runtime/lockstep.h"
#include "input/input_manager.h"
#include "input/wii_motion.h"
#include "runtime/name_typing.h"
#include "runtime/widescreen.h"
#include <chrono>
#include "../input/sources/mouse_keyboard_source.h"
#include <cstdlib>
#include <iostream>

using namespace nwii::runtime;
using namespace nwii::runtime::input;

static bool input_debug() {
    static const bool enabled = std::getenv("NWII_INPUT_DEBUG") != nullptr;
    return enabled;
}

extern "C" {

void PADInit(CPUContext& ctx) {}
void WPADInit(CPUContext& ctx) {}
void KPADInit(CPUContext& ctx) {}

void PADRead(CPUContext& ctx) {
    uint32_t pad_status_array_addr = ctx.gpr[3];
    GameCubePadState state = InputManager::get().get_gcpad_state(0);

    ctx.mmu.write16(pad_status_array_addr, state.buttons);
    ctx.mmu.write8(pad_status_array_addr + 2, (uint8_t)state.stick_x);
    ctx.mmu.write8(pad_status_array_addr + 3, (uint8_t)state.stick_y);
    ctx.mmu.write8(pad_status_array_addr + 4, (uint8_t)state.substick_x);
    ctx.mmu.write8(pad_status_array_addr + 5, (uint8_t)state.substick_y);
    ctx.mmu.write8(pad_status_array_addr + 6, state.trigger_l);
    ctx.mmu.write8(pad_status_array_addr + 7, state.trigger_r);
    ctx.mmu.write8(pad_status_array_addr + 8, state.buttons & 0x0100 ? 0xFF : 0);
    ctx.mmu.write8(pad_status_array_addr + 9, state.buttons & 0x0200 ? 0xFF : 0);
    ctx.mmu.write8(pad_status_array_addr + 10, state.err);
    ctx.mmu.write8(pad_status_array_addr + 11, 0);

    for (int i = 1; i < 4; i++) {
        uint32_t offset = pad_status_array_addr + (i * 12);
        ctx.mmu.write16(offset, 0);
        ctx.mmu.write8(offset + 10, (uint8_t)-1); 
    }
}

void WPADRead(CPUContext& ctx) {
    int32_t chan = (int32_t)ctx.gpr[3];
    uint32_t data_ptr = ctx.gpr[4];

    if (chan >= 0 && chan < 4 && data_ptr != 0) {
        WiimoteState state = InputManager::get().get_wiimote_state(chan);
        ctx.mmu.write32(data_ptr + 0x00, state.err);
        ctx.mmu.write32(data_ptr + 0x04, state.buttons);
    }
    ctx.gpr[3] = 0; 
}

// Deliver the connection event when the host remote is already present.
// The game registers this callback before it marks the remote ready.
// Tell the game when a remote comes or goes, as the hardware would. Friends
// can join at any time.
static uint32_t g_connect_callbacks[4] = {};
static bool g_connected[4] = {};
static void notice_connection(CPUContext& ctx, int32_t chan, bool connected) {
    if (g_connected[chan] == connected) return;
    g_connected[chan] = connected;
    if (g_connect_callbacks[chan])
        ctx.queue_callback(g_connect_callbacks[chan], (uint32_t)chan, connected ? 0 : (uint32_t)-1);
}

void WPADSetConnectCallback(CPUContext& ctx) {
    auto& callbacks = g_connect_callbacks;
    int32_t chan = (int32_t)ctx.gpr[3];
    uint32_t callback = ctx.gpr[4];
    if (chan < 0 || chan >= 4) { ctx.gpr[3] = 0; return; }
    uint32_t previous = callbacks[chan];
    callbacks[chan] = callback;
    if (callback && callback != previous &&
        InputManager::get().get_wiimote_state(chan).err == 0) {
        if (input_debug())
            std::cout << "[WPAD] Queue connect chan=" << chan << " callback=0x"
                      << std::hex << callback << std::dec << std::endl;
        g_connected[chan] = true;
        ctx.queue_callback(callback, (uint32_t)chan, 0);
    }
    ctx.gpr[3] = previous;
}

// Present the host controller as a Wii Remote on channel zero.
void WPADProbe(CPUContext& ctx) {
    static unsigned probes = 0;
    if (input_debug() && probes++ < 12)
        std::cout << "[WPADProbe] chan=" << ctx.gpr[3] << " lr=" << std::hex << ctx.lr << std::dec << std::endl;
    int32_t chan = (int32_t)ctx.gpr[3];
    uint32_t type_ptr = ctx.gpr[4];
    bool connected = chan >= 0 && chan < 4 &&
        InputManager::get().get_wiimote_state(chan).err == 0;
    // A Nunchuk is always attached: the keyboard or pad supplies its controls.
    if (connected && type_ptr) ctx.mmu.write32(type_ptr, 1);
    ctx.gpr[3] = connected ? 0 : (uint32_t)-1;
}

// This game's KPADStatus is 0x84 bytes. The hardware samples 200 times a second
// and the game's gesture code counts samples, so return one for every 5 ms since
// the last read, newest first. Button edges belong to the newest sample.
void KPADRead(CPUContext& ctx) {
    int32_t chan = (int32_t)ctx.gpr[3];
    uint32_t out = ctx.gpr[4], count = ctx.gpr[5];
    if (chan < 0 || chan >= 4 || !out || !count) { ctx.gpr[3] = 0; return; }
    WiimoteState state = InputManager::get().get_wiimote_state(chan);
    notice_connection(ctx, chan, state.err == 0);
    // Read the mouse now, not at the last host frame, so the game's pointer
    // trails the hand by as little as possible.
    if (chan == 0 && !lockstep::on()) MouseKeyboardSource::refresh_pointer(state.ir_x, state.ir_y);
    if (chan == 0 && (state.buttons & 0x0800))
        MouseKeyboardSource::acknowledge_a();
    if (widescreen::g_shared < 0) state.ir_x = widescreen::to_game(state.ir_x); // else done where the controls are read
    // shortcut: no keyboard typing of names in lockstep, until letters travel with the controls.
    if (chan == 0 && !lockstep::on()) name_typing::apply(state.buttons, state.ir_x, state.ir_y);
    using Clock = GameClock;
    static const auto epoch = Clock::now();
    const double now = std::chrono::duration<double>(Clock::now() - epoch).count();
    // The game reads the same remote from two places: its main input reader and
    // its shake detector. Give each its own history. Sharing one made them take
    // samples and button presses from each other, so shakes needed mashing.
    struct Reader { uint32_t lr; uint32_t buttons[4]; double last[4]; };
    static Reader readers[8] = {};
    Reader* reader = readers;
    while (reader != readers + 7 && reader->lr && reader->lr != ctx.lr) ++reader;
    reader->lr = ctx.lr;
    const double elapsed = now - reader->last[chan];
    // The hardware has nothing new yet. The game keeps its previous reading.
    if (state.err == 0 && elapsed < 0.005) { ctx.gpr[3] = 0; return; }
    // Compare guest samples so a host frame between reads cannot lose an edge.
    state.pressed = state.buttons & ~reader->buttons[chan];
    state.released = reader->buttons[chan] & ~state.buttons;
    reader->buttons[chan] = state.buttons;
    static unsigned reads = 0;
    if (input_debug() && (reads++ < 12 || state.buttons || state.pressed || state.released))
        std::cout << "[KPADRead] chan=" << chan << " hold=" << std::hex << state.buttons
                  << " pressed=" << state.pressed << " release=" << state.released
                  << " lr=" << ctx.lr << std::dec << std::endl;
    if (state.err != 0) { ctx.gpr[3] = 0; return; }
    static MotionModel motion[4];
    motion[chan].advance(state, now);
    reader->last[chan] = now;
    const uint32_t samples = std::clamp<uint32_t>((uint32_t)std::min(elapsed / 0.005, 16.0),
                                                  1, std::min(count, 16u));
    const float roll = motion[chan].roll();
    for (uint32_t n = 0; n < samples; ++n) {
        const uint32_t at = out + n * 0x84;
        const double t = now - n * 0.005;
        for (uint32_t i = 0; i < 0x84; i += 4) ctx.mmu.write32(at + i, 0);
        auto put = [&](uint32_t offset, float v) { ctx.mmu.write_f32(at + offset, v); };
        // acceleration, its length, and its change since the previous sample
        auto put_acc = [&](uint32_t offset, Vec3 a, Vec3 before) {
            put(offset, a.x); put(offset + 4, a.y); put(offset + 8, a.z);
            put(offset + 12, std::sqrt(a.x * a.x + a.y * a.y + a.z * a.z));
            a.x -= before.x; a.y -= before.y; a.z -= before.z;
            put(offset + 16, std::sqrt(a.x * a.x + a.y * a.y + a.z * a.z));
        };
        ctx.mmu.write32(at + 0x00, state.buttons);
        if (n == 0) {
            ctx.mmu.write32(at + 0x04, state.pressed);
            ctx.mmu.write32(at + 0x08, state.released);
        }
        put_acc(0x0c, motion[chan].remote(t), motion[chan].remote(t - 0.005));
        put(0x20, state.ir_x * 2.0f - 1.0f);
        put(0x24, state.ir_y * 2.0f - 1.0f);
        put(0x34, std::cos(roll)); // horizon
        put(0x38, std::sin(roll));
        ctx.mmu.write8(at + 0x5c, 1); // Wii Remote with Nunchuk
        ctx.mmu.write8(at + 0x5d, 0); // no error
        ctx.mmu.write8(at + 0x5e, state.pointer_lost ? 0 : 1); // pointer available
        ctx.mmu.write8(at + 0x5f, 5); // buttons, acceleration and pointer, with Nunchuk
        put(0x60, state.stick_x);
        put(0x64, state.stick_y);
        put_acc(0x68, motion[chan].nunchuk(t), motion[chan].nunchuk(t - 0.005));
    }
    ctx.gpr[3] = samples;
}

} 
