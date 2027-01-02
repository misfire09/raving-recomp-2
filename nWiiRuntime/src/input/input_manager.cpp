#include "input/input_manager.h"
#include "runtime/lockstep.h"
#include <algorithm>
#include <iostream>
#include <algorithm>

namespace nwii::runtime::input {

InputManager& InputManager::get() {
    static InputManager instance;
    return instance;
}

InputManager::InputManager() {
    for (int i = 0; i < 4; ++i) {
        gc_pads[i] = {0, 0, 0, 0, 0, 0, 0, 0, 0, -1};
        wii_motes[i] = {0, 0.5f, 0.5f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, -1};
    }
}

void InputManager::add_source(std::unique_ptr<IInputSource> source) {
    if (source) {
        sources.push_back(std::move(source));
        std::cout << "[InputManager] Registered a new input source. Total sources: " << sources.size() << std::endl;
    }
}

void InputManager::set_mode(InputMode mode) {
    current_mode = mode;
    std::cout << "[InputManager] Switched input mode to " << (int)mode << std::endl;
}

void InputManager::waiting(WiimoteState motes[4]) {
    std::lock_guard<std::mutex> lock(state_mutex);
    std::copy_n(collected, 4, motes);
    // A tap between two reads still counts, once.
    for (int i = 0; i < 4; ++i) { motes[i].buttons |= tapped[i]; tapped[i] = 0; }
}

void InputManager::latch(const WiimoteState motes[4]) {
    std::lock_guard<std::mutex> lock(state_mutex);
    for (int i = 0; i < 4; ++i) {
        const uint32_t before = wii_motes[i].buttons;
        wii_motes[i] = motes[i];
        wii_motes[i].released = before; // until the buttons are settled below
    }
    if (shape_controls) shape_controls(wii_motes);
    for (auto& mote : wii_motes) {
        const uint32_t before = mote.released;
        mote.pressed = mote.buttons & ~before;
        mote.released = before & ~mote.buttons;
    }
}

void InputManager::update() {
    std::lock_guard<std::mutex> lock(state_mutex);
    WiimoteState shown[4];
    std::copy_n(wii_motes, 4, shown);
    uint32_t old_buttons[4];
    for (int i = 0; i < 4; ++i) old_buttons[i] = wii_motes[i].buttons;

    

    for (int i = 0; i < 4; ++i) {
        gc_pads[i].buttons = 0;
        gc_pads[i].stick_x = 0;
        gc_pads[i].stick_y = 0;
        gc_pads[i].substick_x = 0;
        gc_pads[i].substick_y = 0;
        gc_pads[i].trigger_l = 0;
        gc_pads[i].trigger_r = 0;
        gc_pads[i].analog_a = 0;
        gc_pads[i].analog_b = 0;
        gc_pads[i].err = -1; 

        wii_motes[i].buttons = 0;
        wii_motes[i].stick_x = wii_motes[i].stick_y = 0;
        wii_motes[i].shake_remote = wii_motes[i].shake_nunchuk = false;
        wii_motes[i].tilt_x = wii_motes[i].tilt_y = 0;
        wii_motes[i].swing_x = wii_motes[i].swing_y = 0;
        wii_motes[i].right_x = wii_motes[i].right_y = 0;
        wii_motes[i].pad_x = wii_motes[i].pad_b = false;
        wii_motes[i].nunchuk_tilt_y = 0;
        wii_motes[i].left_shoulder = wii_motes[i].right_shoulder = wii_motes[i].spinning = wii_motes[i].online = false;
        wii_motes[i].err = -1; 
    }

    for (auto& source : sources) {
        source->update(gc_pads, wii_motes);
    }
    if (lockstep::on()) {
        const bool menu = menu_open.load(std::memory_order_relaxed);
        for (int i = 0; i < 4; ++i) {
            collected[i] = menu ? released(wii_motes[i]) : wii_motes[i];
            tapped[i] = menu ? 0 : tapped[i] | collected[i].buttons;
        }
        std::copy_n(shown, 4, wii_motes);
        for (auto& pad : gc_pads) { pad = {}; pad.err = -1; }
        return;
    }
    if (shape_controls) shape_controls(wii_motes);
    // Nothing on this computer reaches the game while its menu is open. Friends play on.
    if (menu_open.load(std::memory_order_relaxed))
        for (auto& mote : wii_motes) {
            if (!mote.online) mote = released(mote);
            if (&mote == wii_motes) for (auto& pad : gc_pads) { const int8_t err = pad.err; pad = {}; pad.err = err; }
        }
    for (int i = 0; i < 4; ++i) {
        wii_motes[i].pressed = wii_motes[i].buttons & ~old_buttons[i];
        wii_motes[i].released = old_buttons[i] & ~wii_motes[i].buttons;
    }
}

GameCubePadState InputManager::get_gcpad_state(int index) {
    std::lock_guard<std::mutex> lock(state_mutex);
    if (index >= 0 && index < 4) return gc_pads[index];
    return {0,0,0,0,0,0,0,0,0,-1};
}

WiimoteState InputManager::get_wiimote_state(int index) {
    std::lock_guard<std::mutex> lock(state_mutex);
    if (index >= 0 && index < 4) return wii_motes[index];
    return {0,0.5f,0.5f,0,0,0,0,0,0,-1};
}

} 
