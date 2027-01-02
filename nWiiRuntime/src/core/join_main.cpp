// Join a friend's Rabbids 2 game. This program shows the friend's picture and
// sends back this player's controls. It contains no part of the game.
#include "runtime/own_copies.h"
#include "input/input_manager.h"
#include "input/sources/gamepad_source.h"
#include "input/sources/mouse_keyboard_source.h"
#include "online/session.h"
#include "online/stream_view.h"
#include "runtime/menu.h"
#include "runtime/overlay.h"
#include "runtime/settings.h"
#include <cstdint>
#define SDL_MAIN_HANDLED
#include <SDL.h>
#include <glad/glad.h>
#include <atomic>
#include <cstdio>
#include <memory>
#include <string>
#include <thread>

using namespace nwii::runtime;

// This program has no game in it, so nothing of src/core/own_copies.cpp either.
namespace nwii::runtime::own_copies {
bool on() { return false; }
void restart(bool) {}
online::Copies::View view() { return {}; }
void start_game() {}
bool next(CPUContext&, input::WiimoteState[4]) { return false; }
}

int main(int, char**) {
    SDL_SetMainReady();
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO | SDL_INIT_GAMECONTROLLER) != 0) {
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "Raving Recomp", SDL_GetError(), nullptr);
        return 1;
    }
    Settings& settings = Settings::get();
    char* base = SDL_GetBasePath();
    settings.path = std::string(base ? base : "") + "settings.ini";
    SDL_free(base);
    settings.load();
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 3);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);
    SDL_Window* window = SDL_CreateWindow("Raving Recomp - Join a friend", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, 960, 720,
                                          SDL_WINDOW_OPENGL | SDL_WINDOW_RESIZABLE);
    SDL_GLContext gl = window ? SDL_GL_CreateContext(window) : nullptr;
    if (!gl || !gladLoadGLLoader((GLADloadproc)SDL_GL_GetProcAddress)) {
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "Raving Recomp", "This computer needs OpenGL 3.3.", window);
        return 1;
    }
    SDL_GL_SetSwapInterval(1);
    auto& inputs = input::InputManager::get();
    inputs.add_source(std::make_unique<input::MouseKeyboardSource>());
    inputs.add_source(std::make_unique<input::GamepadSource>());

    SDL_AudioSpec want{}, have{};
    want.freq = 32000; want.format = AUDIO_S16SYS; want.channels = 2; want.samples = 512;
    want.callback = [](void*, Uint8* out, int size) {
        auto* samples = (int16_t*)out;
        online::session().take_sound(samples, (size_t)size / 4);
        const float v = Settings::get().volume;
        const int gain = (int)(v * v * 65536.f);
        for (int i = 0; i < size / 2; ++i) samples[i] = (int16_t)((samples[i] * gain) >> 16);
    };
    const SDL_AudioDeviceID audio = SDL_OpenAudioDevice(nullptr, 0, &want, &have, 0);
    if (audio) SDL_PauseAudioDevice(audio, 0);

    auto& net = online::session();
    Menu& menu = Menu::get();
    menu.join_only = true;
    menu.window_changed = [&] { SDL_SetWindowFullscreen(window, settings.fullscreen ? SDL_WINDOW_FULLSCREEN_DESKTOP : 0); };
    if (settings.fullscreen) menu.window_changed();
    menu.show(Menu::kOnline);
    online::StreamView view;
    bool quit = false, was = false;
    while (!quit && !menu.quit_requested()) {
        SDL_Event e;
        while (SDL_PollEvent(&e)) {
            if (e.type == SDL_QUIT) quit = true;
            if (!menu.handle_event(e)) input::MouseKeyboardSource::handle_event(e);
        }
        const auto status = net.status();
        const bool playing = status.role == online::Role::Guest && status.phase == online::Phase::Connected;
        if (playing && !was) { view.reset(); menu.close(); }
        if (!playing && !menu.open()) menu.show(Menu::kOnline);
        was = playing;
        for (const auto& text : net.take_news()) overlay::show(text, 4);
        SDL_ShowCursor(menu.open() ? SDL_ENABLE : SDL_DISABLE);
        int w = 0, h = 0;
        SDL_GetWindowSize(window, &w, &h);
        const auto area = online::fit_picture(w, h, settings.shape(true));
        input::MouseKeyboardSource::track_window(window);
        input::MouseKeyboardSource::set_picture_area(area.x, area.y, area.w, area.h);
        inputs.menu_open = menu.open();
        inputs.update();
        if (playing) {
            const auto mine = inputs.get_wiimote_state(0);
            if (mine.buttons & 0x0800) input::MouseKeyboardSource::acknowledge_a();
            net.send_controls(mine);
        }
        SDL_GL_GetDrawableSize(window, &w, &h);
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        glViewport(0, 0, w, h);
        glClearColor(0, 0, 0, 1);
        glClear(GL_COLOR_BUFFER_BIT);
        if (playing) view.draw(w, h, settings.shape(true));
        if (menu.open()) menu.draw(w, h);
        overlay::draw(w, h);
        SDL_GL_SwapWindow(window);
    }
    net.leave();
    settings.save();
    if (audio) SDL_CloseAudioDevice(audio);
    SDL_GL_DeleteContext(gl);
    SDL_DestroyWindow(window);
    SDL_Quit();
    return 0;
}
