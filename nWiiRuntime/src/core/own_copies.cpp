#include "runtime/own_copies.h"
#include "../input/sources/mouse_keyboard_source.h"
#include "input/active_device.h"
#include "input/input_manager.h"
#include "runtime/config.h"
#include "runtime/cpu_context.h"
#include "runtime/lockstep.h"
#include "runtime/menu.h"
#include "runtime/motion_actions.h"
#include "runtime/overlay.h"
#include "runtime/settings.h"
#include "runtime/widescreen.h"
#include <SDL.h>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <future>
#include <memory>
#include <mutex>
#include <thread>
#ifdef _WIN32
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

namespace nwii::runtime::own_copies {
namespace fs = std::filesystem;
namespace {
std::atomic<bool> again{false}, together{false}, together_on{false};
std::mutex copies_mutex;
std::shared_ptr<online::Copies> copies;
std::atomic<int> agreed_device{-1};
int me = 0;                 // game thread only, 0 to 3
std::wstring own_saves;     // NWII_NAND_DIR as it was, for starting anew
fs::path folder;            // beside the program
struct Print { uint64_t program = 0, files = 0; };
std::shared_future<Print> print;

std::shared_ptr<online::Copies> current() { std::lock_guard<std::mutex> lock(copies_mutex); return copies; }

void write_log(const std::string& text) {
    static std::mutex m;
    static FILE* file = nullptr;
    static int lines = 0;
    std::lock_guard<std::mutex> lock(m);
    if (!file) {
        std::error_code e;
        fs::rename(folder / "online-log.txt", folder / "online-log-before.txt", e);
#ifdef _WIN32
        file = _wfopen((folder / "online-log.txt").wstring().c_str(), L"w");
#else
        file = std::fopen((folder / "online-log.txt").string().c_str(), "w");
#endif
    }
    if (++lines > 5000) return;
    const std::time_t t = std::time(nullptr);
    char when[32];
    std::strftime(when, sizeof(when), "%H:%M:%S", std::localtime(&t));
    std::printf("[Together] %s\n", text.c_str());
    if (file) { std::fprintf(file, "%s %s\n", when, text.c_str()); std::fflush(file); }
}

uint64_t mix(uint64_t h, const void* data, size_t size) {
    const auto* p = (const uint8_t*)data;
    for (; size >= 8; size -= 8, p += 8) { uint64_t w; std::memcpy(&w, p, 8); h = (h ^ w) * 0x9E3779B97F4A7C15ull; h ^= h >> 29; }
    for (; size; --size, ++p) h = (h ^ *p) * 0x100000001B3ull;
    return h ^ h >> 32;
}
// All of a small file, three pieces of a large one.
uint64_t mix_file(uint64_t h, const fs::path& path) {
    constexpr uint64_t kWhole = 80u << 20, kPiece = 65536;
    std::ifstream f(path, std::ios::binary | std::ios::ate);
    const uint64_t size = f ? (uint64_t)f.tellg() : 0;
    h = mix(h, &size, 8);
    std::vector<char> data;
    auto piece = [&](uint64_t at, uint64_t length) {
        data.resize((size_t)length);
        f.seekg((std::streamoff)at);
        f.read(data.data(), (std::streamsize)length);
        h = mix(h, data.data(), (size_t)std::max<std::streamsize>(0, f.gcount()));
    };
    if (size <= kPiece * 3) piece(0, size);
    else if (size <= kWhole && path.extension() != ".bik" && path.extension() != ".bf") piece(0, size);
    else for (uint64_t at : {(uint64_t)0, size / 2, size - kPiece}) piece(at, kPiece);
    return h;
}
Print fingerprint(fs::path program, fs::path game) {
    Print p;
    p.program = mix_file(mix_file(1, program), program.parent_path() / "control-text.txt");
    std::error_code e;
    std::vector<fs::path> files;
    for (fs::recursive_directory_iterator it(game, e), end; !e && it != end; it.increment(e))
        if (it->is_regular_file(e)) files.push_back(it->path());
    std::vector<std::pair<std::string, fs::path>> names;
    for (const auto& f : files) names.push_back({[&] { const auto s = fs::relative(f, game, e).generic_u8string(); return std::string(s.begin(), s.end()); }(), f});
    std::sort(names.begin(), names.end());
    p.files = 2;
    for (const auto& [name, f] : names) p.files = mix_file(mix(p.files, name.data(), name.size()), f);
    return p;
}

// Game memory, a little of it every step: all 88 MB would take too long.
constexpr size_t kPiece = 65536;
constexpr uint32_t kTurns = 64;
struct Sums { uint32_t step = 0; uint32_t registers = 0; std::vector<std::pair<uint32_t, uint32_t>> pieces; };
std::array<Sums, 256> sums;             // game thread only
uint32_t check_memory(CPUContext& ctx, uint32_t step) {
    Sums& s = sums[step % sums.size()];
    s.step = step; s.pieces.clear();
    s.registers = (uint32_t)mix(mix(ctx.inst_count.value, ctx.gpr.data(), sizeof(ctx.gpr)), ctx.fpr.data(), sizeof(ctx.fpr));
    const uint32_t first = (uint32_t)(ctx.mmu.MEM1_SIZE / kPiece), all = first + (uint32_t)(ctx.mmu.MEM2_SIZE / kPiece);
    uint32_t sum = s.registers;
    for (uint32_t i = step % kTurns; i < all; i += kTurns) {
        const uint8_t* p = i < first ? ctx.mmu.mem1.data() + (size_t)i * kPiece : ctx.mmu.mem2.data() + (size_t)(i - first) * kPiece;
        const uint32_t h = (uint32_t)mix(i, p, kPiece);
        s.pieces.push_back({i, h});
        sum = sum * 31 + h;
    }
    return sum;
}
// Both sides write the same step down, so the two logs show which memory differs.
void tell_split(uint32_t step) {
    for (uint32_t k = step; k < step + 3; ++k) {
        const Sums& s = sums[k % sums.size()];
        if (s.step != k) continue;
        char part[40];
        std::snprintf(part, sizeof(part), "step %u: registers %08x", k, s.registers);
        std::string line = part;
        for (auto [i, h] : s.pieces) { std::snprintf(part, sizeof(part), " %u:%08x", i, h); line += part; }
        write_log(line);
    }
}
} // namespace

bool on() { static const bool yes = lockstep::on() && std::getenv("NWII_COPIES"); return yes; }
void restart(bool with_friends) { together = with_friends; again = true; }
bool wants_restart() { return again; }

void start_anew() {
#ifdef _WIN32
    _putenv_s("NWII_LOCKSTEP", together ? "1" : "");
    _putenv_s("NWII_COPIES", together ? "1" : "");
    if (on()) _wputenv_s(L"NWII_NAND_DIR", own_saves.c_str());
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    si.hStdOutput = GetStdHandle(STD_OUTPUT_HANDLE);
    si.hStdError = GetStdHandle(STD_ERROR_HANDLE);
    PROCESS_INFORMATION pi{};
    std::wstring line = GetCommandLineW();
    wchar_t self[MAX_PATH * 2]{};
    GetModuleFileNameW(nullptr, self, MAX_PATH * 2);
    std::fflush(stdout);
    if (CreateProcessW(self, line.data(), nullptr, nullptr, TRUE, 0, nullptr, nullptr, &si, &pi)) {
        CloseHandle(pi.hThread); CloseHandle(pi.hProcess);
    } else std::printf("[Together] could not start anew: %lu\n", GetLastError());
#endif
}

void begin() {
    if (!on()) return;
    char* base = SDL_GetBasePath();
    folder = fs::u8path(base ? base : ".");
    SDL_free(base);
    const wchar_t* nand = _wgetenv(L"NWII_NAND_DIR");
    own_saves = nand ? nand : L"";
#ifdef _WIN32
    wchar_t self[MAX_PATH * 2]{};
    GetModuleFileNameW(nullptr, self, MAX_PATH * 2);
    print = std::async(std::launch::async, fingerprint, fs::path(self), fs::path(Config::get().game_dir)).share();
#endif
    online::session().set_copies(true);
    Menu::get().show(Menu::kOnline);
}

static void without_menu(const online::Copies::View& v);
void update() {
    if (!on()) return;
    without_menu(view());
    auto& net = online::session();
    const auto role = net.status().role;
    std::shared_ptr<online::Copies> old, c = current();
    if (!c && role != online::Role::None && print.valid() && print.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        online::Copies::Setup s;
        s.program = print.get().program; s.files = print.get().files;
        s.device = (int)input::g_device.load();
        s.wide = widescreen::g_on;
        s.save = own_saves.empty() ? fs::path(Config::get().game_dir).parent_path() / "save-data" : fs::path(own_saves);
        s.borrowed = folder / "friend-save";
        s.log = write_log;
        c = std::make_shared<online::Copies>(net, s);
        std::lock_guard<std::mutex> lock(copies_mutex);
        copies = c;
    } else if (c && role == online::Role::None && !together_on) {
        std::lock_guard<std::mutex> lock(copies_mutex); // left the lobby: another one can follow
        old.swap(copies);
        c.reset();
    }
    if (!c) return;
    const auto v = c->view();
    auto& menu = Menu::get();
    static bool playing = false, over = false;
    if (v.playing && !playing) { playing = true; menu.close(); overlay::show("Everyone is here. Have fun!", 3); }
    if (playing && !v.problem.empty() && !over) { over = true; menu.show(Menu::kOnline); }
    for (const auto& text : c->take_news()) overlay::show(text, 6);
    if (!playing || over) return;
    if (const std::string text = c->waiting(); !text.empty()) overlay::show(text, 0.3);
    else if (const int who = c->paused_by(); who && !menu.open()) overlay::show("Player " + std::to_string(who) + " paused the game", 0.3);
}

// Tests: no menu. The code goes through a file on this computer, and only local addresses are used.
static void without_menu(const online::Copies::View& v) {
    static const char* const file = std::getenv("NWII_COPIES_INVITE");
    if (!file) return;
    static const bool host = std::string(std::getenv("NWII_COPIES")) == "host";
    static bool asked = false, wrote = false, started = false;
    auto& net = online::session();
    if (!asked) {
        auto number = [](const char* name) { const char* v = std::getenv(name); return v ? std::atof(v) : 0; };
        net.set_test_conditions(number("NWII_COPIES_LOSS"), true, number("NWII_COPIES_DELAY"), number("NWII_COPIES_UNEVEN"));
        if (host) { net.host(); asked = true; }
        else {
            std::string code;
            std::ifstream(file) >> code;
            asked = !code.empty() && net.join(code);
        }
    }
    if (!host) return;
    const auto st = net.status();
    if (!wrote && !st.code.empty()) { wrote = true; std::ofstream(file) << st.code; }
    static const size_t players = std::getenv("NWII_COPIES_PLAYERS") ? (size_t)std::atoi(std::getenv("NWII_COPIES_PLAYERS")) : 2;
    if (!started && v.can_start && v.players.size() + 1 >= players) { started = true; start_game(); }
}

online::Copies::View view() { const auto c = current(); return c ? c->view() : online::Copies::View{}; }
void start_game() { if (const auto c = current()) c->start(); }
bool held() {
    if (!on()) return false;
    const auto c = current();
    return !c || c->paused_by() || !c->waiting().empty();
}
int device(int mine) { const int d = agreed_device.load(std::memory_order_relaxed); return d < 0 ? mine : d; }

void wait_for_start(CPUContext& ctx) {
    if (!on()) return;
    online::Copies::Agreed a;
    while (ctx.is_running) {
        const auto c = current();
        if (c && c->wait_for_start(a, [&] { return ctx.is_running && current() == c; })) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    if (!ctx.is_running) return;
    together_on = true;
    agreed_device = a.device;
    me = a.me - 1;
    widescreen::g_shared = a.wide;
#ifdef _WIN32
    if (a.me != 1) _wputenv_s(L"NWII_NAND_DIR", (folder / "friend-save").wstring().c_str());
#endif
}

bool next(CPUContext& ctx, input::WiimoteState motes[4]) {
    const auto c = current();
    if (!c) return false;
    auto alive = [&] { return (bool)ctx.is_running; };
    const uint32_t step = c->steps();
    c->checksum(check_memory(ctx, step));
    static bool told = false;
    if (const uint32_t split = c->split_at(); split && !told && step > split + 3) { told = true; tell_split(split); }
    auto hands = [&](bool& menu_open) {
        input::WiimoteState all[4];
        if (lockstep::replayed(all)) {
            // "at,count": this copy's menu is open for so many steps
            static const char* const menu = std::getenv("NWII_COPIES_PAUSE");
            static const uint32_t from = menu ? (uint32_t)std::atoi(menu) : 0, count = menu && std::strchr(menu, ',') ? (uint32_t)std::atoi(std::strchr(menu, ',') + 1) : 0;
            menu_open = count && c->steps() - from < count;
            all[me].err = 0;
            return all[me];
        }
        input::InputManager::get().waiting(all);
        input::WiimoteState& mine = all[0]; // one player on each computer
        menu_open = Menu::get().open();
        input::MouseKeyboardSource::refresh_pointer(mine.ir_x, mine.ir_y);
        mine.ir_x = widescreen::to_game(mine.ir_x);
        if (mine.buttons & 0x0800) input::MouseKeyboardSource::acknowledge_a();
        mine.err = 0; // a pad running out of battery must not take the player away
        return mine;
    };
    if (c->step(hands, g_main_menu.load(), motes, alive)) return true;
    // Over. Everything stays as it is behind the menu until the player chooses.
    while (ctx.is_running) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    return false;
}
}
