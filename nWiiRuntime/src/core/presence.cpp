#include "runtime/presence.h"
#include "runtime/cpu_context.h"
#include <chrono>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <mutex>
#include <thread>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#endif

namespace nwii::runtime::presence {
std::atomic<bool> g_on{false};
namespace {
// From discord.com/developers/applications. Public, not a secret. Empty: no status.
constexpr const char* kApplicationId = "1588654176810967112";

// Level keys from the game's own list of minigames (PROC_InitMapsRRR2), with the names its menu shows.
constexpr struct { uint32_t level; const char* name; } kGames[] = {
    {0x5d000892u, "American Football"},
    {0x2a00016bu, "Swimsuit Edition"},
    {0x32002dafu, "The Office"},
    {0x9b000126u, "Laundry"},
    {0x93000227u, "Are We There Yet?"},
    {0x3200208fu, "Spitter Sells"},
    {0x6600071bu, "Singing In The Rain"},
    {0x3200235au, "Anesthetics"},
    {0x5d0004fbu, "Spider-Rabbid"},
    {0x5d0002aau, "Dial R for Rabbid"},
    {0x93000042u, "Usual Rabbids"},
    {0x6800175au, "Papa's Got..."},
    {0x6d001cf9u, "Big City Fights"},
    {0x99000018u, "Bike Race"},
    {0xac000094u, "Ice on ice"},
    {0x99000f2eu, "Snake Charmer"},
    {0x32002008u, "Little Chemist"},
    {0x89000e97u, "Burp"},
    {0x93000261u, "Chess"},
    {0x5d000128u, "Burgerinni"},
    {0x5d000e8cu, "Photo Booth"},
    {0x680012ddu, "Satisfaction"},
    {0xb50001a6u, "Paris, Mon Amour"},
    {0x660000e1u, "Baseball"},
    {0x9b0003c2u, "Plumber Rabbids"},
    {0xa0000373u, "Rabbid School"},
    {0x99000c97u, "Shopping Cart Downhill"},
    {0x6600067fu, "Spicy Chicken"},
    {0x32001f4au, "The China House"},
    {0x25002838u, "Smoke On The Water"},
    {0x68001e59u, "J-Pop"},
    {0xa1000161u, "Year Of The Rabbid"},
    {0x5d000004u, "Rodeo"},
    {0x6a0003f7u, "Timber!"},
    {0x930003dfu, "Bumper Cars"},
    {0x660005d3u, "Rolling Stone"},
    {0x5d000e85u, "Burgeritos"},
    {0x5d00126cu, "O.K. Corral"},
    {0xa00006d1u, "Yummy Butterflies"},
    {0x9b000716u, "Fart Wars"},
    {0x68000a7bu, "Celebration"},
    {0x6f000044u, "Greatest Hits"},
    {0x99000f91u, "Snail Race"},
    {0x5d000e1du, "Hot Cake"},
    {0x9b00037bu, "Voodoo Rabbids"},
    {0x5d0010c2u, "RRR Xtreme Beach Volley"},
    {0x32002d68u, "TNT"},
    {0x32002f5fu, "Trash Race"},
    {0xa000076au, "Dizzy Race"},
    {0x68001759u, "Teenager In Love"},
    {0x3c002026u, "Paris, Pour Toujours"},
    {0x68001539u, "Funky Town"},
};
// In the order of the game's PROC_DisplayCampaignName.
constexpr const char* kTrips[] = {"USA", "Europe", "Asia", "South America", "Tropics", "Around the World"};

// Variables of the game's universe script object, which lives as long as the game.
constexpr uint32_t kUniverse = 0x8046c7a0, kWorld = 0x8055fe98;
enum : uint32_t {
    kGameList = 0x8150,    // [70] level keys
    kGame = 0xb9d0,        // which of them is being played
    kInTrip = 0xcfb4,
    kTrip = 0xcfb8,
    kTripGames = 0xd02c,   // [6], the last is -1 in a trip of five
    kTripAt = 0xd048,      // from 0
    kCustom = 0xd224,      // a trip the player put together
    kCustomCount = 0xd228, // [3] games in each
    kCustomTrip = 0xd5b8,  // which of the three
    kTimeLimit = 0xd5bc,   // minutes, 0 without one
    kCustomAt = 0xd5c4,    // from 1
    kEnd = 0xd5c8,
};

bool in_memory(uint32_t a, uint32_t size) {
    return !(a & 3) && ((a >= 0x80000000u && a < 0x80000000u + MMU::MEM1_SIZE - size) ||
                        (a >= 0x90000000u && a < 0x90000000u + MMU::MEM2_SIZE - size));
}

std::mutex lock;
Status latest;
bool known = false;
}

bool describe(CPUContext& ctx, Status& out) {
    MMU& m = ctx.mmu;
    const uint32_t world = m.read32(kWorld);
    if (!in_memory(world, 0x220)) return false;
    char name[5] = {};
    for (int i = 0; i < 4; ++i) name[i] = (char)m.read8(world + 0x204 + i);
    if (!std::strcmp(name, "Menu") || !std::strcmp(name, "menu")) { out = {"In the menus", ""}; return true; }
    // Parts of a minigame load one by one; the start-up and the shared part have other names.
    if (std::strncmp(name, "MG", 2) && std::strncmp(name, "Dan", 3) && std::strncmp(name, "FPS", 3)) return false;

    const uint32_t universe = m.read32(kUniverse);
    const uint32_t vars = in_memory(universe, 68) ? m.read32(universe + 64) : 0;
    if (!in_memory(vars, kEnd)) return false;
    auto get = [&](uint32_t at) { return (int32_t)m.read32(vars + at); };
    // Lists start with their length, those of two dimensions with both.
    if (get(kGameList) != 70 || get(kTripGames) != 6 || get(kCustomCount) != 3) return false;
    const int32_t game = get(kGame);
    if (game < 0 || game >= 70) return false;
    const uint32_t level = m.read32(vars + kGameList + 4 + 4 * game);
    out = {};
    for (const auto& g : kGames) if (g.level == level) out.details = g.name;
    if (out.details.empty()) return false;

    if (!get(kInTrip)) { out.state = "Free Play"; return true; }
    std::string trip;
    int32_t at = 0, of = 0;
    if (get(kCustom)) {
        const int32_t slot = get(kCustomTrip);
        if (slot < 0 || slot >= 3) return false;
        trip = "Custom"; // its name was typed by the player and stays on this PC
        at = get(kCustomAt);
        if (!get(kTimeLimit)) of = get(kCustomCount + 4 + 4 * slot);
    } else {
        const int32_t which = get(kTrip);
        if (which < 0 || which >= 6) return false;
        trip = kTrips[which];
        at = get(kTripAt) + 1;
        of = get(kTripGames + 4 + 4 * 5) == -1 ? 5 : 6;
    }
    out.state = trip + " trip, game " + std::to_string(at);
    if (of) out.state += "/" + std::to_string(of);
    return true;
}

void sample(CPUContext& ctx) {
    static std::chrono::steady_clock::time_point last;
    const auto now = std::chrono::steady_clock::now();
    if (now - last < std::chrono::seconds(1)) return;
    last = now;
    Status s;
    if (describe(ctx, s)) {
        std::lock_guard<std::mutex> hold(lock);
        latest = s;
        known = true;
    }
}

void start() {
    if (*kApplicationId) std::thread([] { run("\\\\.\\pipe\\discord-ipc-", kApplicationId, 4000); }).detach();
}

std::string message(const Status& s, long long started, unsigned long pid, unsigned nonce) {
    std::string m = "{\"cmd\":\"SET_ACTIVITY\",\"nonce\":\"" + std::to_string(nonce) + "\",\"args\":{\"pid\":" + std::to_string(pid) +
                    ",\"activity\":{\"details\":\"" + s.details + "\"";
    if (!s.state.empty()) m += ",\"state\":\"" + s.state + "\"";
    return m + ",\"timestamps\":{\"start\":" + std::to_string(started) + "}}}}";
}

#ifdef _WIN32
namespace {
// Every message is its kind, its length and JSON.
enum : uint32_t { kHello, kFrame, kClose, kPing, kPong };

bool send(HANDLE pipe, uint32_t kind, const std::string& text) {
    std::string all(8, '\0');
    const uint32_t size = (uint32_t)text.size();
    std::memcpy(&all[0], &kind, 4);
    std::memcpy(&all[4], &size, 4);
    all += text;
    DWORD done = 0;
    return WriteFile(pipe, all.data(), (DWORD)all.size(), &done, nullptr) && done == all.size();
}

bool read(HANDLE pipe, void* to, uint32_t size) {
    for (DWORD got = 0; size; size -= got, to = (char*)to + got)
        if (!ReadFile(pipe, to, size, &got, nullptr) || !got) return false;
    return true;
}

// Reads what has come so far. False when the connection is over; refused when Discord said so.
bool answer(HANDLE pipe, bool& refused) {
    for (;;) {
        DWORD waiting = 0;
        if (!PeekNamedPipe(pipe, nullptr, 0, nullptr, &waiting, nullptr)) return false;
        if (waiting < 8) return true;
        uint32_t head[2];
        if (!read(pipe, head, 8) || head[1] > 65536) return false;
        std::string text(head[1], '\0');
        if (!read(pipe, text.data(), head[1])) return false;
        if (head[0] == kPing && !send(pipe, kPong, text)) return false;
        if (head[0] == kClose) {
            refused = text.find("4000") != std::string::npos; // "Invalid Client ID"
            return false;
        }
    }
}
}

void run(const char* pipe_name, const char* application_id, unsigned pause_ms) {
    const long long started = (long long)std::time(nullptr);
    HANDLE pipe = INVALID_HANDLE_VALUE;
    Status shown;
    unsigned nonce = 0;
    for (bool refused = false; !refused; Sleep(pause_ms)) {
        if (!g_on) { // Discord takes the status away when the connection ends
            if (pipe != INVALID_HANDLE_VALUE) { CloseHandle(pipe); pipe = INVALID_HANDLE_VALUE; }
            continue;
        }
        if (pipe == INVALID_HANDLE_VALUE) {
            for (char n = '0'; n <= '9' && pipe == INVALID_HANDLE_VALUE; ++n)
                // Identification only: whoever holds the pipe may not act as this user.
                pipe = CreateFileA((std::string(pipe_name) + n).c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr,
                                   OPEN_EXISTING, SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION, nullptr);
            if (pipe == INVALID_HANDLE_VALUE) continue;
            shown = {};
            // The status goes out on a later round, after Discord has answered this.
            if (send(pipe, kHello, std::string("{\"v\":1,\"client_id\":\"") + application_id + "\"}")) continue;
        } else if (answer(pipe, refused)) {
            Status now;
            { std::lock_guard<std::mutex> hold(lock); if (known) now = latest; }
            if (now == shown || send(pipe, kFrame, message(now, started, GetCurrentProcessId(), ++nonce))) { shown = now; continue; }
        }
        CloseHandle(pipe);
        pipe = INVALID_HANDLE_VALUE;
    }
}
#else
void run(const char*, const char*, unsigned) {}
#endif
}
