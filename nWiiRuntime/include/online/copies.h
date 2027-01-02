#pragma once
#include "online/session.h"
#include "online/sync.h"
#include <atomic>
#include <chrono>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace nwii::runtime::online {

// Playing together while everyone runs the game on their own computer. Only controls travel.
// The lobby comes before the game starts: everybody has to run the same program on the
// same files, and gets a copy of the host's save.
class Copies {
public:
    struct Setup {
        uint64_t program = 0, files = 0;      // must be the same for everybody
        int device = 0;                       // whose names the buttons get in long texts
        bool wide = false;                    // this player looks at a wide picture
        std::filesystem::path save;           // host: the save to play with
        std::filesystem::path borrowed;       // guest: where the host's save goes. Emptied first!
        std::function<void(const std::string&)> log; // no codes or addresses are ever passed
    };
    // The same on every computer once the game has started.
    struct Agreed { int me = 1; unsigned seats = 1; int device = 0; bool wide = false; };
    struct View {
        std::vector<std::string> players;     // the lobby, one line each
        bool host = false, can_start = false, playing = false, starting = false;
        std::string problem;                  // why this can't go on
    };
    // What this player does now, and whether their menu is open.
    using Hands = std::function<input::WiimoteState(bool& menu_open)>;

    Copies(Session& net, Setup setup);
    ~Copies();
    void start();                             // host: everyone in the lobby is ready, begin
    View view() const;
    std::vector<std::string> take_news();
    std::string waiting() const;              // "Waiting for player 3", or empty
    int paused_by() const { return paused_by_; }

    // The game's thread. Both return false when there is nothing to play (any more).
    bool wait_for_start(Agreed& out, const std::function<bool()>& alive);
    bool step(const Hands& hands, bool in_main_menu, input::WiimoteState out[4], const std::function<bool()>& alive);
    void checksum(uint32_t sum);              // of this copy's memory, right before step()
    uint32_t steps() const { return steps_; }
    uint32_t split_at() const { return split_; }
    int delay() const;

private:
    using Clock = std::chrono::steady_clock;
    using Bytes = std::vector<uint8_t>;
    enum class Stage { Lobby, Sharing, Playing, Over };
    struct Friend { bool here = false, matches = false, told = false, ready = false; int device = 0; bool wide = false; std::string why; Clock::time_point sent{}; };
    void pump();
    void handle(int from, const Bytes& m);
    void lobby(Clock::time_point now, const Status& st);
    void play(Clock::time_point now, const Status& st);
    void begin_play();
    void over(const std::string& why);
    void say(const std::string& text) { if (setup_.log) setup_.log(text); }
    double ms(Clock::time_point t) const { return std::chrono::duration<double, std::milli>(t - epoch_).count(); }

    Session& net_;
    Setup setup_;
    mutable std::mutex m_;
    Sync sync_;
    Stage stage_ = Stage::Lobby;
    bool host_;
    Friend friends_[5];
    Agreed agreed_;
    Bytes blob_;
    std::vector<bool> parts_;
    size_t parts_have_ = 0;
    bool saved_ = false;
    std::string problem_;
    std::vector<std::string> news_;
    unsigned retired_ = 0;
    int waiting_for_ = 0, last_delay_ = 0;
    Clock::time_point epoch_ = Clock::now(), hello_{}, linked_{}, waiting_since_{}, summary_{}, next_step_{}, asked_{}, sent_[5]{};
    unsigned waits_ = 0;
    double waited_ = 0, longest_ = 0;
    std::atomic<int> paused_by_{0};
    std::atomic<uint32_t> steps_{0}, split_{0};
    std::atomic<bool> running_{true};
    std::thread pump_;
};

// Every file and folder in one piece of data, and back. False if it is not one of ours.
std::vector<uint8_t> pack_folder(const std::filesystem::path& folder);
bool unpack_folder(const std::vector<uint8_t>& data, const std::filesystem::path& folder);
}
