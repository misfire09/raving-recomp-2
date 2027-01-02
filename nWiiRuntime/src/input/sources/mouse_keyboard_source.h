#pragma once
#include "input/input_source.h"
union SDL_Event;
struct SDL_Window;

namespace nwii::runtime::input {

class MouseKeyboardSource : public IInputSource {
public:
    MouseKeyboardSource() = default;
    ~MouseKeyboardSource() override = default;

    static void handle_event(const SDL_Event& event);
    static void acknowledge_a();
    // Call once per host frame with the game window.
    static void track_window(SDL_Window* window);
    // The part of the window that shows the picture, in window units.
    static void set_picture_area(int x, int y, int w, int h);
    // Replace a mouse-driven pointer position with the mouse's position right
    // now. Callable from the guest CPU thread.
    static void refresh_pointer(float& ir_x, float& ir_y);
    // True after the mouse has moved since the last call. Lets a controller
    // stick and the mouse share one pointer: whichever moved last has it.
    static bool take_mouse_moved();
    void update(GameCubePadState pads[4], WiimoteState motes[4]) override;
};

} 
