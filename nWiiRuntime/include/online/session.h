#pragma once
#include "input/input_source.h"
#include "online/invite.h"
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace nwii::runtime::online {

// Play with friends over a direct, encrypted connection. The host runs the game
// and sends its picture and sound. Friends send back their controls and become
// players two to four. No game data leaves the host's computer.
enum class Role { None, Host, Guest };
enum class Phase { Starting, Waiting, Connected, Failed };

struct Player { int number = 0; int ping = 0; float loss = 0; float uneven = 0; }; // times in ms
struct Status {
    Role role = Role::None;
    Phase phase = Phase::Starting;
    std::string code;            // the host's invite, or the guest's reply
    std::string problem;         // why it failed, in words
    bool public_address = false; // whether the code works across the internet
    int number = 0;              // this guest's player number
    int ping = 0;
    std::vector<Player> players; // host only
};

class Session {
public:
    Session();
    ~Session();
    Session(const Session&) = delete;

    void host();
    bool join(const std::string& invite);  // false if the code is not an invite
    bool accept_reply(const std::string& reply); // host: reach out to this friend
    void remove(int number);               // host: disconnect a player
    void leave();
    Status status() const;
    // Things worth telling the player, oldest first ("Player 2 joined").
    std::vector<std::string> take_news();

    // Host. Rows of `bgra` run from the bottom up, 640x480.
    bool wants_picture() const;
    void send_picture(std::vector<uint8_t> bgra);
    void send_sound(const int16_t* stereo, size_t frames);
    // Bits 1 to 3 are set for player numbers 2 to 4 already on this computer.
    void set_local_players(unsigned mask);
    bool controls(int number, input::WiimoteState& state); // number 2 to 4

    // Guest.
    void send_controls(const input::WiimoteState& state);
    bool take_picture(std::vector<uint8_t>& rgba); // newest, rows from the top
    void take_sound(int16_t* stereo, size_t frames);

    // Everyone runs their own copy: no picture or sound is sent, only the messages of
    // online/copies.h. Choose before host() or join().
    void set_copies(bool on);
    void close_door();                     // host: nobody else can join from now on
    void send_message(int number, const std::vector<uint8_t>& data); // the host is player 1
    bool take_message(int& from, std::vector<uint8_t>& data);

    // Tests only: drop this share of packets, and use only this computer.
    void set_test_conditions(double loss, bool local_only, double delay = 0, double uneven = 0);
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// The session the game uses.
Session& session();
}
