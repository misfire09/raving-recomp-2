#include "runtime/menu.h"
#include "input/active_device.h"
#include "online/session.h"
#include "runtime/overlay.h"
#include "runtime/own_copies.h"
#include "runtime/settings.h"
#include "runtime/ui.h"
#include <SDL.h>
#include <algorithm>
#include <cmath>
#include <sstream>

namespace nwii::runtime {
namespace {
using ui::Color;
constexpr Color kDim{0.02f, 0.03f, 0.08f, 0.72f}, kPanel{0.09f, 0.11f, 0.20f, 0.97f}, kRow{0.15f, 0.18f, 0.31f, 1},
    kPick{0.98f, 0.80f, 0.18f, 1}, kInk{0.08f, 0.08f, 0.12f, 1}, kText{0.95f, 0.96f, 1, 1}, kQuiet{0.70f, 0.75f, 0.88f, 1},
    kBlue{0.36f, 0.72f, 0.98f, 1};
constexpr float kWide = 560, kTop = 40, kTall = 400, kRowHeight = 32;
const char* const kNames[Menu::kTabs] = {"Game", "Controls", "Settings", "Graphics", "Online"};

std::string percent(float v) { return std::to_string((int)std::lround(v * 100)) + "%"; }
// Break a long line where the panel ends.
std::vector<std::string> wrap(const std::string& text, float size, float width) {
    std::vector<std::string> out;
    std::istringstream words(text);
    std::string word, line;
    while (words >> word) {
        const std::string longer = line.empty() ? word : line + " " + word;
        if (!line.empty() && ui::Canvas::measure(size, longer) > width) { out.push_back(line); line = word; }
        else line = longer;
    }
    if (!line.empty()) out.push_back(line);
    return out;
}
std::string clipboard() {
    char* text = SDL_GetClipboardText();
    std::string out = text ? text : "";
    SDL_free(text);
    return out;
}
}

Menu& Menu::get() { static Menu m; return m; }

void Menu::show(int tab) {
    if (join_only) tab = tab < 0 ? kOnline : tab;
    if (tab >= 0) tab_ = tab;
    else if (online::session().status().role == online::Role::Guest) tab_ = kOnline;
    selected_ = 0; confirm_quit_ = false; notice_.clear(); dragging_ = -1;
    overlay::hide();
    open_ = true;
    build();
    if (!items_.empty() && !items_[0].press) move(1);
}
void Menu::close() {
    if (join_only && online::session().status().phase != online::Phase::Connected) return;
    if (own_copies::on() && !own_copies::view().playing) return; // there is no game to go back to
    open_ = false; dragging_ = -1;
    Settings::get().save();
}

void Menu::build() {
    items_.clear();
    auto add = [&](Item::Kind kind, const std::string& label) -> Item& {
        items_.push_back({}); items_.back().kind = kind; items_.back().label = label; return items_.back();
    };
    auto button = [&](const std::string& label, std::function<void()> f) { add(Item::Button, label).press = std::move(f); };
    auto note = [&](const std::string& text) { for (auto& l : wrap(text, 17, kWide - 48)) add(Item::Note, l); };
    Settings& s = Settings::get();
    auto slider = [&](const std::string& label, float& v, float low, float high, float step) {
        Item& i = add(Item::Slider, label);
        i.number = &v; i.low = low; i.high = high; i.step = step; i.value = percent(v); i.press = [] {};
    };
    auto toggle = [&](const std::string& label, bool& v, const char* on, const char* off, bool window) {
        Item& i = add(Item::Toggle, label);
        i.value = v ? on : off;
        i.press = [this, &v, window] { v = !v; Settings::get().apply(); if (window && window_changed) window_changed(); };
    };

    if (tab_ == kGame) {
        button("Resume", [this] { close(); });
        button("Play online", [this] { tab_ = kOnline; selected_ = 0; });
        if (confirm_quit_) {
            note("Anything since the game last saved will be lost.");
            button("Yes, quit the game", [this] { quit_ = true; });
        } else button("Quit game", [this] { confirm_quit_ = true; });
    } else if (tab_ == kControls) {
        const auto device = input::g_device.load();
        std::istringstream card(input::controls_card(device));
        std::string line;
        std::getline(card, line); // the card's own title
        add(Item::Heading, device == input::Device::KeyboardMouse ? "Keyboard and mouse" : "Controller");
        while (std::getline(card, line)) add(Item::Note, line);
        note("Open this menu: Escape, or the PS / Guide button or touchpad click.");
        note("The list follows whichever device you touched last.");
    } else if (tab_ == kSettings) {
        slider("Volume", s.volume, 0, 1, 0.05f);
        slider("Controller pointer speed", s.pointer_speed, 0.25f, 3, 0.05f);
        toggle("Gyro aiming", s.gyro, "On", "Off", false);
        if (s.gyro) slider("Gyro sensitivity", s.gyro_speed, 0.25f, 4, 0.05f);
        toggle("Discord status", s.discord, "On", "Off", false);
        slider("Song timing", s.song_timing, -100, 100, 10);
        const int ms = (int)std::lround(s.song_timing);
        items_.back().value = (ms > 0 ? "+" : "") + std::to_string(ms) + " ms";
        note("Song timing: go below 0 if you press ahead of the notes, above 0 if you press behind them. 0 is the game's own timing. Not used when everyone runs the game online.");
    } else if (tab_ == kGraphics) {
        Item& detail = add(Item::Toggle, "Picture detail");
        char size[40];
        std::snprintf(size, sizeof(size), s.detail == 1 ? "Original (640 x 480)" : "%dx (%d x %d)", s.detail, s.detail * 640, s.detail * 480);
        detail.value = size;
        detail.press = [&s] { s.detail = s.detail % 4 + 1; };
        toggle("Full screen (F11)", s.fullscreen, "On", "Off", true);
        Item& shape = add(Item::Toggle, "Picture shape");
        shape.value = s.widescreen ? "Widescreen 16:9" : s.original_shape ? "Original 4:3" : "Stretch to fill";
        shape.press = [this, &s] {
            s.next_shape();
            s.apply();
            if (window_changed) window_changed();
        };
        note(s.widescreen ? "Widescreen shows more of the scene at the sides. The game was made for 4:3, so some edges may look unfinished."
             : s.original_shape ? "The whole picture in the shape the game was made for." : "The 4:3 picture pulled wider, so everything looks fat. Widescreen shows more instead.");
        toggle("VSync", s.vsync, "On", "Off", false);
        toggle("FPS counter", s.show_fps, "On", "Off", false);
        note("Higher detail sharpens 3D shapes and smooths edges, and asks more of your graphics card. Movies and painted textures stay as they are on the Wii.");
    } else {
        auto& net = online::session();
        const online::Status st = net.status();
        using online::Phase; using online::Role;
        auto leave = [this, &net] { net.leave(); selected_ = 0; notice_.clear(); };
        auto copy = [this](const std::string& code, const char* what) {
            SDL_SetClipboardText(code.c_str());
            notice_ = what;
        };
        const bool copies = own_copies::on();
        const auto lobby = copies ? own_copies::view() : online::Copies::View{};
        if (copies && !lobby.problem.empty()) {
            note(lobby.problem);
            button("Play online again", [] { own_copies::restart(true); });
            button("Play alone", [] { own_copies::restart(false); });
        } else if (copies && lobby.playing) {
            note(lobby.host ? "You are hosting. Everyone runs the game on their own computer." : "You are player " + std::to_string(st.number) + ". Everyone runs the game on their own computer.");
            for (const auto& line : lobby.players) note(line);
            note("The game is paused for everybody while a menu is open.");
            button("Back to the game", [this] { close(); });
            button(lobby.host ? "Stop hosting" : "Leave", leave);
        } else if (copies && lobby.starting) {
            note("Starting together...");
            for (const auto& line : lobby.players) note(line);
            button("Cancel", leave);
        } else if (copies && st.role == Role::None) {
            note("Everyone runs the game on their own computer, two to four players. All need this version and the same game files. The host's save is used.");
            button("Host a game", [this, &net] { notice_.clear(); net.host(); selected_ = 0; });
            button("Join with the copied invite code", [this, &net] {
                if (net.join(clipboard())) { notice_.clear(); selected_ = 0; }
                else notice_ = "Copy your friend's invite code first, then press this again.";
            });
            button("Play alone", [] { own_copies::restart(false); });
            note("You connect straight to each other, so friends can see your internet address. Only share codes with people you trust.");
        } else if (st.role == Role::None) {
            if (!join_only) {
                button("Everyone runs the game", [] { own_copies::restart(true); });
                note("Best with friends who have the game too. The game starts again for this.");
                note("Or show your game to up to three friends who don't have its files. They see it live, with more delay.");
                button("Show my game", [this, &net] { notice_.clear(); net.host(); selected_ = 0; });
            } else note("Ask your friend for their invite code, and copy it.");
            button("Join with the copied invite code", [this, &net] {
                if (net.join(clipboard())) { notice_.clear(); selected_ = 0; }
                else notice_ = "Copy your friend's invite code first, then press this again.";
            });
            note("You connect straight to each other, so friends can see your internet address. Only share codes with people you trust.");
        } else if (st.phase == Phase::Failed) {
            note(st.problem);
            button("Back", leave);
        } else if (st.role == Role::Host) {
            if (st.phase == Phase::Starting) note("Preparing your invite...");
            else {
                const std::string code = st.code;
                button("Copy invite code", [copy, code] { copy(code, "Invite copied. Paste it to your friend in a message."); });
                button("Use a friend's copied reply code", [this, &net] {
                    notice_ = net.accept_reply(clipboard()) ? "Trying to reach your friend now."
                                                            : "Copy the reply code your friend sent, then press this again.";
                });
                if (!st.public_address) note("Your internet address could not be found, so only friends on your own network can join.");
                if (st.players.empty()) note(copies ? "Waiting for friends." : "Waiting for friends. Keep this open, or go back to playing.");
                for (const auto& line : lobby.players) note(line);
                if (lobby.can_start) button("Start the game", [] { own_copies::start_game(); });
                for (const auto& p : st.players) {
                    const int n = p.number;
                    button("Remove player " + std::to_string(n) + "   (" + std::to_string(p.ping) + " ms)", [&net, n] { net.remove(n); });
                }
            }
            button("Stop hosting", leave);
        } else if (st.phase == Phase::Connected) {
            note("You are player " + std::to_string(st.number) + ". Delay to your friend: " + std::to_string(st.ping) + " ms.");
            if (copies) note("Waiting for the host to start the game.");
            else button("Back to the game", [this] { close(); });
            button("Leave", leave);
        } else {
            note("Connecting to your friend...");
            if (st.phase == Phase::Waiting) {
                note("If this takes more than ten seconds, send your friend this reply code. They use it in their Online menu.");
                const std::string code = st.code;
                button("Copy reply code", [copy, code] { copy(code, "Reply copied. Paste it to your friend in a message."); });
            }
            button("Cancel", leave);
        }
        if (join_only) button("Quit", [this] { quit_ = true; });
    }
    if (!notice_.empty()) for (auto& l : wrap(notice_, 17, kWide - 48)) add(Item::Note, l).value = "notice";
    selected_ = std::clamp(selected_, 0, std::max(0, (int)items_.size() - 1));
}

void Menu::place(int width, int height) {
    width_ = std::max(1, width); height_ = std::max(1, height);
    left_ = (480.f * width_ / height_ - kWide) / 2;
    const float each = (kWide - 32) / kTabs;
    for (int i = 0; i <= kTabs; ++i) tab_x_[i] = left_ + 16 + each * i;
    float y = kTop + 62;
    for (size_t n = 0; n < items_.size(); ++n) {
        Item& i = items_[n];
        if (n && i.press && items_[n - 1].kind == Item::Note) y += 8;
        if (n && i.kind == Item::Note && items_[n - 1].press) y += 4;
        i.x = left_ + 16; i.w = kWide - 32;
        i.h = i.kind == Item::Note ? 22.f : i.kind == Item::Heading ? 28.f : kRowHeight;
        i.y = y;
        y += i.h + (i.kind == Item::Note ? 0 : 6);
    }
}

void Menu::draw(int width, int height) {
    build(); // the online page changes by itself
    place(width, height);
    if (!items_.empty() && !items_[selected_].press) move(1);
    auto& c = ui::canvas();
    c.begin(width, height);
    c.box(0, 0, c.width(), 480, kDim);
    c.box(left_, kTop, kWide, kTall, kPanel);
    c.box(left_, kTop, kWide, 4, kPick);
    for (int i = 0; i < kTabs; ++i) {
        if (join_only && i != kOnline && i != kControls) continue;
        const float w = tab_x_[i + 1] - tab_x_[i], size = 22, t = ui::Canvas::measure(size, kNames[i]);
        if (i == tab_) c.box(tab_x_[i] + 2, kTop + 14, w - 4, 34, kPick);
        c.text(tab_x_[i] + (w - t) / 2, kTop + 20, size, kNames[i], i == tab_ ? kInk : kQuiet);
    }
    for (int n = 0; n < (int)items_.size(); ++n) {
        const Item& i = items_[n];
        if (i.kind == Item::Note) { c.text(i.x + 8, i.y + 2, 17, i.label, i.value.empty() ? kQuiet : kPick); continue; }
        if (i.kind == Item::Heading) { c.text(i.x + 8, i.y + 2, 21, i.label, kBlue); continue; }
        const bool on = n == selected_;
        c.box(i.x, i.y, i.w, i.h, on ? kPick : kRow);
        const Color ink = on ? kInk : kText;
        c.text(i.x + 12, i.y + 6, 20, i.label, ink);
        const float t = ui::Canvas::measure(20, i.value);
        c.text(i.x + i.w - 12 - t, i.y + 6, 20, i.value, ink);
        if (i.kind == Item::Slider) {
            const float x = i.x + i.w * 0.55f, w = i.w * 0.28f, f = (*i.number - i.low) / (i.high - i.low);
            c.box(x, i.y + i.h / 2 - 2, w, 4, on ? Color{0.45f, 0.36f, 0.08f, 1} : Color{0.30f, 0.35f, 0.52f, 1});
            c.box(x, i.y + i.h / 2 - 2, w * f, 4, ink);
            c.box(x + w * f - 4, i.y + i.h / 2 - 8, 8, 16, ink);
        }
    }
    const bool pad = input::g_device.load() != input::Device::KeyboardMouse;
    c.text(left_ + 24, kTop + kTall - 28, 16,
           pad ? input::name_buttons("{A}: choose    {B}: close    {LB} / {RB}: change page", input::g_device.load())
               : "Mouse or arrow keys and Enter    Q / E: change page    Escape: close", kQuiet);
    c.end();
}

void Menu::move(int direction) {
    const int n = (int)items_.size();
    for (int i = 0, at = selected_; i < n; ++i) {
        at = (at + direction + n) % n;
        if (items_[at].press) { selected_ = at; return; }
    }
}
void Menu::switch_tab(int direction) {
    do tab_ = (tab_ + direction + kTabs) % kTabs;
    while (join_only && tab_ != kOnline && tab_ != kControls);
    selected_ = 0; confirm_quit_ = false; notice_.clear(); dragging_ = -1;
    build();
    if (!items_.empty() && !items_[0].press) move(1);
}
void Menu::change(Item& i, int direction) {
    if (i.kind == Item::Slider) {
        *i.number = std::clamp(std::round((*i.number + i.step * direction) / i.step) * i.step, i.low, i.high);
        Settings::get().apply();
    } else if (i.kind == Item::Toggle) i.press();
}
void Menu::press() {
    if (selected_ >= (int)items_.size()) return;
    const auto f = items_[selected_].press; // pressing may rebuild the list
    if (f) f();
    build();
}

void Menu::mouse(float px, float py, bool click, bool held) {
    build();
    place(width_, height_);
    const float x = px * 480.f / height_, y = py * 480.f / height_;
    if (!held) dragging_ = -1;
    if (dragging_ >= 0 && dragging_ < (int)items_.size() && items_[dragging_].number) {
        Item& i = items_[dragging_];
        const float f = std::clamp((x - (i.x + i.w * 0.55f)) / (i.w * 0.28f), 0.f, 1.f);
        *i.number = std::clamp(std::round((i.low + f * (i.high - i.low)) / i.step) * i.step, i.low, i.high);
        Settings::get().apply();
        return;
    }
    if (click && y >= kTop + 14 && y < kTop + 50)
        for (int t = 0; t < kTabs; ++t)
            if (x >= tab_x_[t] && x < tab_x_[t + 1] && !(join_only && t != kOnline && t != kControls)) {
                if (t != tab_) { tab_ = t; switch_tab(0); }
                return;
            }
    for (int n = 0; n < (int)items_.size(); ++n) {
        Item& i = items_[n];
        if (!i.press || x < i.x || x >= i.x + i.w || y < i.y || y >= i.y + i.h) continue;
        selected_ = n;
        if (!click) return;
        if (i.kind == Item::Slider) { dragging_ = n; if (x >= i.x + i.w * 0.5f) mouse(px, py, false, true); }
        else press();
        return;
    }
}

bool Menu::handle_event(const SDL_Event& e) {
    if (e.type == SDL_KEYDOWN && !e.key.repeat && e.key.keysym.scancode == SDL_SCANCODE_F11) {
        Settings::get().fullscreen = !Settings::get().fullscreen;
        if (window_changed) window_changed();
        Settings::get().save();
        return true;
    }
    const bool toggled = (e.type == SDL_KEYDOWN && !e.key.repeat && e.key.keysym.scancode == SDL_SCANCODE_ESCAPE) ||
        (e.type == SDL_CONTROLLERBUTTONDOWN && (e.cbutton.button == SDL_CONTROLLER_BUTTON_GUIDE ||
                                                e.cbutton.button == SDL_CONTROLLER_BUTTON_TOUCHPAD));
    if (toggled) { open() ? close() : show(); return true; }
    if (!open()) return false;
    switch (e.type) {
    case SDL_KEYDOWN:
        switch (e.key.keysym.scancode) {
        case SDL_SCANCODE_UP: case SDL_SCANCODE_W: move(-1); break;
        case SDL_SCANCODE_DOWN: case SDL_SCANCODE_S: move(1); break;
        case SDL_SCANCODE_LEFT: case SDL_SCANCODE_A: if (selected_ < (int)items_.size()) change(items_[selected_], -1); break;
        case SDL_SCANCODE_RIGHT: case SDL_SCANCODE_D: if (selected_ < (int)items_.size()) change(items_[selected_], 1); break;
        case SDL_SCANCODE_Q: if (!e.key.repeat) switch_tab(-1); break;
        case SDL_SCANCODE_E: case SDL_SCANCODE_TAB: if (!e.key.repeat) switch_tab(1); break;
        case SDL_SCANCODE_RETURN: case SDL_SCANCODE_KP_ENTER: case SDL_SCANCODE_SPACE: if (!e.key.repeat) press(); break;
        default: break;
        }
        return true;
    case SDL_CONTROLLERBUTTONDOWN:
        switch (e.cbutton.button) {
        case SDL_CONTROLLER_BUTTON_DPAD_UP: move(-1); break;
        case SDL_CONTROLLER_BUTTON_DPAD_DOWN: move(1); break;
        case SDL_CONTROLLER_BUTTON_DPAD_LEFT: if (selected_ < (int)items_.size()) change(items_[selected_], -1); break;
        case SDL_CONTROLLER_BUTTON_DPAD_RIGHT: if (selected_ < (int)items_.size()) change(items_[selected_], 1); break;
        case SDL_CONTROLLER_BUTTON_LEFTSHOULDER: switch_tab(-1); break;
        case SDL_CONTROLLER_BUTTON_RIGHTSHOULDER: switch_tab(1); break;
        case SDL_CONTROLLER_BUTTON_A: press(); break;
        case SDL_CONTROLLER_BUTTON_B: close(); break;
        default: break;
        }
        return true;
    case SDL_CONTROLLERAXISMOTION: {
        // The left stick steps through the list, once per push.
        static bool pushed = false;
        if (e.caxis.axis != SDL_CONTROLLER_AXIS_LEFTY) return true;
        const int v = e.caxis.value;
        if (std::abs(v) < 12000) pushed = false;
        else if (std::abs(v) > 20000 && !pushed) { pushed = true; move(v > 0 ? 1 : -1); }
        return true;
    }
    case SDL_MOUSEMOTION: mouse((float)e.motion.x, (float)e.motion.y, false, (e.motion.state & SDL_BUTTON_LMASK) != 0); return true;
    case SDL_MOUSEBUTTONDOWN: if (e.button.button == SDL_BUTTON_LEFT) mouse((float)e.button.x, (float)e.button.y, true, true); return true;
    case SDL_MOUSEBUTTONUP: dragging_ = -1; return true;
    default: return false;
    }
}
}
