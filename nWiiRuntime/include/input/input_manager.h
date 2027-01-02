#pragma once
#include "input/input_source.h"
#include <cstdint>
#include <vector>
#include <memory>
#include <atomic>
#include <mutex>

namespace nwii::runtime::input {

enum class InputMode {
    GamepadClassic, 
    GamepadWiimote, 
    MouseKeyboard,  
    Touch,          
    Remote          
};

class InputManager {
public:
    static InputManager& get();

    void update();
    void set_mode(InputMode mode);
    InputMode get_mode() const { return current_mode; }

    void add_source(std::unique_ptr<IInputSource> source);

    GameCubePadState get_gcpad_state(int index);
    WiimoteState get_wiimote_state(int index);
    // Fits the controls to the minigame being played, after every device was read.
    void (*shape_controls)(WiimoteState motes[4]) = nullptr;
    std::atomic<bool> menu_open{false};

    // Lockstep: update() only collects. The game sees new controls when it is handed
    // them, on its own thread.
    void waiting(WiimoteState motes[4]);
    void latch(const WiimoteState motes[4]);

private:
    InputManager();
    ~InputManager() = default;

    InputMode current_mode = InputMode::GamepadClassic;

    std::mutex state_mutex;
    GameCubePadState gc_pads[4];
    WiimoteState wii_motes[4];
    WiimoteState collected[4];
    uint32_t tapped[4] = {};

    std::vector<std::unique_ptr<IInputSource>> sources;
};

} 

