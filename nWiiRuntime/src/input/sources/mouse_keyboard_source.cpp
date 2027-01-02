#include "mouse_keyboard_source.h"
#include "input/active_device.h"
#include "runtime/config.h"
#include "runtime/overlay.h"
#include "runtime/name_typing.h"
#include <algorithm>
#include <cmath>
#include <SDL.h>
#include <atomic>
#include <cstdlib>
#include <iostream>

namespace nwii::runtime::input {

// Preserve short A presses that begin and end between SDL polls.
static Uint32 wii_a_until = 0;
static std::atomic<bool> wii_a_pending{false};
// Keep click coordinates until the guest reads the press, even at low frame rates.
// Track in-window motion so an off-window desktop cursor cannot move the Wii pointer.
static int pointer_x = -1, pointer_y = -1;
static bool mouse_moved = false;
bool MouseKeyboardSource::take_mouse_moved() { bool m = mouse_moved; mouse_moved = false; return m; }
// Window placement in desktop coordinates, published by the main thread.
static std::atomic<int> window_x{0}, window_y{0}, window_w{640}, window_h{480};
static std::atomic<bool> window_hovered{false};
static std::atomic<int> area_x{0}, area_y{0}, area_w{640}, area_h{480};
void MouseKeyboardSource::set_picture_area(int x, int y, int w, int h) {
    area_x.store(x); area_y.store(y);
    if (w > 0) area_w.store(w);
    if (h > 0) area_h.store(h);
}
// Pointer value last reported by this source, used to notice another source
// (a gamepad stick) having moved the pointer.
static std::atomic<float> reported_x{0.5f}, reported_y{0.5f};

// The centre of the pixel under the mouse hotspot, as a fraction of the window.
static float window_fraction(int pixel, int size) {
    if (size <= 0) return 0.5f;
    if (pixel < 0) pixel = 0;
    if (pixel >= size) pixel = size - 1;
    return ((float)pixel + 0.5f) / (float)size;
}

void MouseKeyboardSource::track_window(SDL_Window* window) {
    int x = 0, y = 0, w = 0, h = 0;
    SDL_GetWindowPosition(window, &x, &y);
    SDL_GetWindowSize(window, &w, &h);
    window_x.store(x); window_y.store(y);
    if (w > 0) window_w.store(w);
    if (h > 0) window_h.store(h);
    window_hovered.store(SDL_GetMouseFocus() == window);
}

void MouseKeyboardSource::refresh_pointer(float& ir_x, float& ir_y) {
    // A click keeps the position where the button went down, and the mouse
    // only drives the pointer while it is over the game window.
    if (wii_a_pending.load() || !window_hovered.load()) return;
    if (ir_x != reported_x.load() || ir_y != reported_y.load()) return;
    int x = 0, y = 0;
    SDL_GetGlobalMouseState(&x, &y);
    x -= window_x.load(); y -= window_y.load();
    const int w = window_w.load(), h = window_h.load();
    if (x < 0 || y < 0 || x >= w || y >= h) return;
    ir_x = window_fraction(x - area_x.load(), area_w.load());
    ir_y = window_fraction(y - area_y.load(), area_h.load());
}
void MouseKeyboardSource::acknowledge_a() { wii_a_pending.store(false); }
void MouseKeyboardSource::handle_event(const SDL_Event& event) {
    // Ignore tiny movements, such as a rumbling pad on the same desk.
    if ((event.type == SDL_KEYDOWN && !event.key.repeat &&
         event.key.keysym.scancode != SDL_SCANCODE_F1 && event.key.keysym.scancode != SDL_SCANCODE_F9) || event.type == SDL_MOUSEBUTTONDOWN ||
        (event.type == SDL_MOUSEMOTION && std::abs(event.motion.xrel) + std::abs(event.motion.yrel) > 3))
        g_device.store(Device::KeyboardMouse);
    if (event.type == SDL_KEYDOWN && !event.key.repeat && event.key.keysym.scancode == SDL_SCANCODE_F1) {
        if (overlay::visible()) overlay::hide();
        else overlay::show(controls_card(g_device.load()), 60);
    }
    if (event.type == SDL_MOUSEMOTION) {
        // Use the real window size, which the player can change.
        if (event.motion.x >= 0 && event.motion.y >= 0 &&
            event.motion.x < window_w.load() && event.motion.y < window_h.load()) {
            pointer_x = event.motion.x;
            pointer_y = event.motion.y;
            mouse_moved = true;
        }
    }
    if (event.type == SDL_TEXTINPUT) name_typing::type(event.text.text);
    if (event.type == SDL_KEYDOWN) {
        const SDL_Scancode key = event.key.keysym.scancode;
        if (key == SDL_SCANCODE_BACKSPACE) name_typing::type("\b");
        if ((key == SDL_SCANCODE_RETURN || key == SDL_SCANCODE_KP_ENTER) && !event.key.repeat) name_typing::type("\n");
    }
    if ((event.type == SDL_KEYDOWN && event.key.keysym.scancode == SDL_SCANCODE_SPACE && !event.key.repeat && !name_typing::active()) ||
        (event.type == SDL_MOUSEBUTTONDOWN && event.button.button == SDL_BUTTON_LEFT))
    {
        wii_a_until = SDL_GetTicks() + 150;
        if (event.type == SDL_MOUSEBUTTONDOWN) {
            pointer_x = event.button.x;
            pointer_y = event.button.y;
            mouse_moved = true;
        }
        wii_a_pending.store(true);
        if (std::getenv("NWII_INPUT_DEBUG")) std::cout << "[Host] Wii A event" << std::endl;
    }
}

void MouseKeyboardSource::update(GameCubePadState pads[4], WiimoteState motes[4]) {
    uint32_t mouse_state = SDL_GetMouseState(NULL, NULL);
    int key_count = 0;
    const Uint8 *keys = SDL_GetKeyboardState(&key_count);
    static const Uint8 no_keys[SDL_NUM_SCANCODES] = {};
    if (name_typing::keys_blocked(std::any_of(keys, keys + key_count, [](Uint8 k) { return k != 0; }))) keys = no_keys;
    bool a_pending = wii_a_pending.load();

    motes[0].err = 0; 
    motes[0].ir_x = pointer_x < 0 ? 0.5f : window_fraction(pointer_x - area_x.load(), area_w.load());
    motes[0].ir_y = pointer_y < 0 ? 0.5f : window_fraction(pointer_y - area_y.load(), area_h.load());
    reported_x.store(motes[0].ir_x);
    reported_y.store(motes[0].ir_y);

    if (a_pending || (wii_a_until && !SDL_TICKS_PASSED(SDL_GetTicks(), wii_a_until)) ||
        (mouse_state & SDL_BUTTON(SDL_BUTTON_LEFT)) || keys[SDL_SCANCODE_SPACE]) motes[0].buttons |= 0x0800; 
    // Keyboard and mouse stand in for a Wii Remote with a Nunchuk.
    namespace wb = wii_button;
    auto down = [&](SDL_Scancode key) { return keys[key] != 0; };
    uint32_t& held = motes[0].buttons;
    if ((mouse_state & SDL_BUTTON(SDL_BUTTON_RIGHT)) || down(SDL_SCANCODE_B)) held |= wb::B;
    if (down(SDL_SCANCODE_UP)) held |= wb::Up;
    if (down(SDL_SCANCODE_DOWN)) held |= wb::Down;
    if (down(SDL_SCANCODE_LEFT)) held |= wb::Left;
    if (down(SDL_SCANCODE_RIGHT)) held |= wb::Right;
    if (down(SDL_SCANCODE_RETURN)) held |= wb::Plus;
    if (down(SDL_SCANCODE_BACKSPACE)) held |= wb::Minus;
    if (down(SDL_SCANCODE_1)) held |= wb::One;
    if (down(SDL_SCANCODE_2)) held |= wb::Two;
    if (down(SDL_SCANCODE_LSHIFT)) held |= wb::Z;
    if (down(SDL_SCANCODE_LCTRL) || down(SDL_SCANCODE_C)) held |= wb::C;
    float sx = (down(SDL_SCANCODE_D) ? 1.f : 0.f) - (down(SDL_SCANCODE_A) ? 1.f : 0.f);
    float sy = (down(SDL_SCANCODE_W) ? 1.f : 0.f) - (down(SDL_SCANCODE_S) ? 1.f : 0.f);
    if (sx != 0 && sy != 0) { sx *= 0.7071f; sy *= 0.7071f; }
    // A key is all or nothing. A full tilt in Dizzy Race throws you to the other side.
    motes[0].stick_x = g_balancing ? sx * 0.5f : sx;
    motes[0].stick_y = sy;
    const bool both = down(SDL_SCANCODE_F);
    motes[0].shake_nunchuk = both || down(SDL_SCANCODE_Q);
    motes[0].shake_remote = both || down(SDL_SCANCODE_E);

    // Moving the mouse quickly swings the remote. Keys tilt it, easing in and
    // out over about a sixth of a second as a wrist would.
    static float last_x = 0.5f, last_y = 0.5f;
    static Uint32 last_tick = 0;
    const Uint32 now = SDL_GetTicks();
    const float seconds = last_tick ? (now - last_tick) / 1000.f : 0.f;
    if (seconds > 0.f && seconds < 0.1f) {
        motes[0].swing_x = (motes[0].ir_x - last_x) / seconds;
        motes[0].swing_y = (motes[0].ir_y - last_y) / seconds;
    }
    last_x = motes[0].ir_x; last_y = motes[0].ir_y; last_tick = now;
    static float tilt_x = 0, tilt_y = 0;
    const float step = std::min(seconds, 0.1f) * 6.f;
    auto ease = [step](float& value, float target) {
        value += std::clamp(target - value, -step, step);
        return value;
    };
    motes[0].tilt_x = ease(tilt_x, (down(SDL_SCANCODE_X) ? 1.f : 0.f) - (down(SDL_SCANCODE_Z) ? 1.f : 0.f));
    motes[0].tilt_y = ease(tilt_y, (down(SDL_SCANCODE_R) ? 1.f : 0.f) - (down(SDL_SCANCODE_V) ? 1.f : 0.f));

    pads[0].err = 0; 
    if (keys[SDL_SCANCODE_SPACE]) pads[0].buttons |= 0x0100;
    if (keys[SDL_SCANCODE_RETURN]) pads[0].buttons |= 0x1000;
    if (keys[SDL_SCANCODE_UP]) pads[0].buttons |= 0x0008;
    if (keys[SDL_SCANCODE_DOWN]) pads[0].buttons |= 0x0004;
    if (keys[SDL_SCANCODE_LEFT]) pads[0].buttons |= 0x0001;
    if (keys[SDL_SCANCODE_RIGHT]) pads[0].buttons |= 0x0002;
    if (keys[SDL_SCANCODE_W]) pads[0].stick_y = 127;
    if (keys[SDL_SCANCODE_S]) pads[0].stick_y = -128;
    if (keys[SDL_SCANCODE_D]) pads[0].stick_x = 127;
    if (keys[SDL_SCANCODE_A]) pads[0].stick_x = -128;
}

} 
