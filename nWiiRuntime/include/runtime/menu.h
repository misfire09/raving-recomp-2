#pragma once
#include <atomic>
#include <functional>
#include <string>
#include <vector>
union SDL_Event;

namespace nwii::runtime {
// The Escape menu: game, controls, settings and online play. Works with the
// mouse, the keyboard or a controller.
class Menu {
public:
    static Menu& get();
    bool open() const { return open_.load(std::memory_order_relaxed); }
    void show(int tab = -1);
    void close();
    // Returns true if the menu used the event.
    bool handle_event(const SDL_Event& event);
    // Draw with a window of this many pixels. Returns true if the player quit.
    void draw(int width, int height);
    bool quit_requested() const { return quit_; }
    // The window became, or stopped being, full screen, or changed shape.
    std::function<void()> window_changed;
    bool join_only = false; // the small program for friends without the game

    enum Tab { kGame, kControls, kSettings, kGraphics, kOnline, kTabs };
private:
    struct Item {
        enum Kind { Button, Slider, Toggle, Heading, Note } kind = Note;
        std::string label, value;
        std::function<void()> press;
        float* number = nullptr;
        float low = 0, high = 1, step = 0.1f;
        float x = 0, y = 0, w = 0, h = 0;
    };
    void build();
    void change(Item& item, int direction);
    void press();
    void move(int direction);
    void switch_tab(int direction);
    void place(int width, int height);
    void mouse(float x, float y, bool click, bool held);
    std::atomic<bool> open_{false};
    bool quit_ = false, confirm_quit_ = false;
    int tab_ = kGame, selected_ = 0, dragging_ = -1;
    float left_ = 0, tab_x_[kTabs + 1]{};
    int width_ = 640, height_ = 480;
    std::string notice_;
    std::vector<Item> items_;
};
}
