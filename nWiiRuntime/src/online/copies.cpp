#include "online/copies.h"
#include <algorithm>
#include <cstring>
#include <fstream>

namespace nwii::runtime::online {
namespace fs = std::filesystem;
namespace {
using std::chrono::milliseconds;
constexpr size_t kPart = 1000, kLargestSave = 16u << 20;
constexpr int kFirstDelay = 4;
void put(std::vector<uint8_t>& v, uint64_t x, int bytes) { for (int i = 0; i < bytes; ++i) v.push_back((uint8_t)(x >> 8 * i)); }
uint64_t get(const std::vector<uint8_t>& v, size_t at, int bytes) {
    uint64_t x = 0;
    if (at + bytes <= v.size()) for (int i = 0; i < bytes; ++i) x |= (uint64_t)v[at + i] << 8 * i;
    return x;
}
std::string utf8(const fs::path& p) { const auto s = p.generic_u8string(); return {s.begin(), s.end()}; } // names in any language
std::string player(int n) { return "Player " + std::to_string(n); }
}

std::vector<uint8_t> pack_folder(const fs::path& folder) {
    std::vector<uint8_t> out;
    std::error_code e;
    std::vector<fs::path> found;
    for (fs::recursive_directory_iterator it(folder, e), end; !e && it != end; it.increment(e)) found.push_back(it->path());
    std::sort(found.begin(), found.end());
    for (const fs::path& p : found) {
        const std::string name = utf8(fs::relative(p, folder, e));
        const bool dir = fs::is_directory(p, e);
        std::vector<char> data;
        if (!dir) { std::ifstream f(p, std::ios::binary); data.assign(std::istreambuf_iterator<char>(f), {}); }
        put(out, name.size(), 2);
        out.insert(out.end(), name.begin(), name.end());
        put(out, dir ? 0xFFFFFFFFu : data.size(), 4);
        out.insert(out.end(), data.begin(), data.end());
    }
    return out;
}
bool unpack_folder(const std::vector<uint8_t>& in, const fs::path& folder) {
    struct File { std::string name; size_t at, size; bool dir; };
    std::vector<File> files;
    for (size_t at = 0; at < in.size();) {
        const size_t length = (size_t)get(in, at, 2);
        at += 2;
        if (!length || length > 200 || at + length + 4 > in.size()) return false;
        File f{std::string(in.begin() + (long)at, in.begin() + (long)(at + length)), 0, 0, false};
        at += length;
        const uint32_t size = (uint32_t)get(in, at, 4);
        f.at = at += 4;
        f.dir = size == 0xFFFFFFFFu; f.size = f.dir ? 0 : size;
        if (f.size > in.size() - at) return false;
        at += f.size;
        // It comes from another computer: nothing outside the folder.
        for (unsigned char c : f.name) if (c < 32 || std::strchr("\\:*?\"<>|", c)) return false;
        if (f.name.front() == '/') return false;
        for (const auto& part : fs::u8path(f.name)) if (part == ".." || part == "." || utf8(part).back() == '.' || utf8(part).back() == ' ') return false;
        files.push_back(std::move(f));
    }
    std::error_code e;
    fs::remove_all(folder, e);
    fs::create_directories(folder, e);
    if (e) return false;
    for (const File& f : files) {
        const fs::path to = folder / fs::u8path(f.name);
        if (f.dir) { fs::create_directories(to, e); continue; }
        fs::create_directories(to.parent_path(), e);
        std::ofstream out(to, std::ios::binary);
        out.write((const char*)in.data() + f.at, (std::streamsize)f.size);
        if (!out) return false;
    }
    return true;
}

Copies::Copies(Session& net, Setup setup) : net_(net), setup_(std::move(setup)), host_(net.status().role == Role::Host) {
    pump_ = std::thread([this] { pump(); });
}
Copies::~Copies() {
    running_ = false;
    if (pump_.joinable()) pump_.join();
}

void Copies::over(const std::string& why) {
    if (stage_ == Stage::Over) return;
    if (stage_ == Stage::Playing)
        say("over after step " + std::to_string(sync_.step()) + ": " + why);
    stage_ = Stage::Over;
    problem_ = why;
}

void Copies::pump() {
    int from;
    Bytes m;
    while (running_) {
        while (net_.take_message(from, m)) { std::lock_guard<std::mutex> lock(m_); handle(from, m); }
        const Status st = net_.status();
        {
            std::lock_guard<std::mutex> lock(m_);
            const auto now = Clock::now();
            if (st.phase == Phase::Failed) over(st.problem);
            else if (st.role == Role::None) over("You left the game.");
            if (stage_ == Stage::Lobby || stage_ == Stage::Sharing) lobby(now, st);
            else if (stage_ == Stage::Playing) play(now, st);
        }
        std::this_thread::sleep_for(milliseconds(1));
    }
}

// 'h' hello: program u64, files u64, device u8, wide u8        guest, until the game starts
// 'l' answer: 0 fine, 1 other program, 2 other files           host
// 'b' begin: seats u8, device u8, wide u8, bytes in the save u32   host, until ready
// 'g' parts of the save this guest still needs, u16 each
// 'd' a part of the save: number u16, bytes
// 'r' ready                                                    guest, until 't'
// 't' controls, see Sync
void Copies::handle(int from, const Bytes& m) {
    if (m.empty() || from < 1 || from > 4) return;
    const uint8_t kind = m[0];
    if (kind == 't') {
        // The host's first controls mean that everybody is ready.
        if (!host_ && stage_ == Stage::Sharing && saved_) begin_play();
        if (stage_ == Stage::Playing) sync_.receive(from, m.data() + 1, m.size() - 1, ms(Clock::now()));
        return;
    }
    if (host_) {
        Friend& f = friends_[from];
        if (kind == 'h' && m.size() == 19 && stage_ == Stage::Lobby) {
            const bool program = get(m, 1, 8) == setup_.program, files = get(m, 9, 8) == setup_.files;
            const std::string why = !program ? "runs a different version" : !files ? "has different game files" : "";
            if (!f.here || f.why != why) say(player(from) + (why.empty() ? " is here and matches" : " is here, but " + why));
            f.here = true; f.matches = program && files; f.why = why;
            f.device = m[17]; f.wide = m[18] != 0;
            net_.send_message(from, {'l', (uint8_t)(!program ? 1 : !files ? 2 : 0)});
        } else if (kind == 'g' && stage_ == Stage::Sharing) {
            for (size_t at = 1; at + 2 <= m.size() && at < 100; at += 2) {
                const size_t part = (size_t)get(m, at, 2);
                if (part * kPart >= blob_.size()) continue;
                Bytes out{'d'};
                put(out, part, 2);
                out.insert(out.end(), blob_.begin() + (long)(part * kPart), blob_.begin() + (long)std::min(blob_.size(), (part + 1) * kPart));
                net_.send_message(from, out);
            }
        } else if (kind == 'r' && stage_ == Stage::Sharing) f.ready = true;
        return;
    }
    if (kind == 'l' && m.size() == 2 && stage_ == Stage::Lobby) {
        friends_[1].told = true;
        if (m[1] == 1) over("You and the host have different versions of Raving Recomp. Everyone needs the same one.");
        if (m[1] == 2) over("Your game files are not the same as the host's. Everyone needs the same release of the game.");
    } else if (kind == 'b' && m.size() == 8 && stage_ == Stage::Lobby) {
        const uint32_t size = (uint32_t)get(m, 4, 4);
        if (size > kLargestSave) { over("The host's save is too large to share."); return; }
        agreed_ = {net_.status().number, m[1], m[2], m[3] != 0};
        blob_.assign(size, 0);
        parts_.assign((size + kPart - 1) / kPart, false);
        stage_ = Stage::Sharing;
    } else if (kind == 'd' && m.size() > 3 && stage_ == Stage::Sharing && !saved_) {
        const size_t part = (size_t)get(m, 1, 2);
        if (part >= parts_.size() || parts_[part] || m.size() - 3 != std::min(kPart, blob_.size() - part * kPart)) return;
        std::copy(m.begin() + 3, m.end(), blob_.begin() + (long)(part * kPart));
        parts_[part] = true;
        ++parts_have_;
    }
}

void Copies::lobby(Clock::time_point now, const Status& st) {
    const bool due = now - hello_ >= milliseconds(250);
    if (due) hello_ = now;
    if (!host_) {
        if (st.phase != Phase::Connected) return;
        if (stage_ == Stage::Lobby) {
            if (!due) return;
            Bytes out{'h'};
            put(out, setup_.program, 8); put(out, setup_.files, 8);
            out.push_back((uint8_t)setup_.device); out.push_back(setup_.wide);
            net_.send_message(1, out);
            return;
        }
        if (parts_have_ < parts_.size()) {
            if (now - asked_ < milliseconds(std::max(30, st.ping + 20))) return;
            asked_ = now;
            Bytes out{'g'};
            for (size_t i = 0; i < parts_.size() && out.size() < 90; ++i) if (!parts_[i]) put(out, i, 2);
            net_.send_message(1, out);
            return;
        }
        if (!saved_) {
            if (!unpack_folder(blob_, setup_.borrowed)) { over("The host's save could not be stored on this computer."); return; }
            saved_ = true;
            say("got the host's save, " + std::to_string(blob_.size()) + " bytes");
        }
        if (due) net_.send_message(1, {'r'});
        return;
    }
    // Forget friends who went away.
    for (int n = 2; n <= 4; ++n) {
        const bool here = std::any_of(st.players.begin(), st.players.end(), [&](const Player& p) { return p.number == n; });
        if (!here && friends_[n].here) { say(player(n) + " left the lobby"); friends_[n] = {}; }
    }
    if (stage_ != Stage::Sharing) return;
    // The seats stay as announced; somebody who left meanwhile is let go in the first step.
    bool all = true, any = false;
    for (int n = 2; n <= 4; ++n) if ((agreed_.seats >> (n - 1) & 1) && friends_[n].here) { any = true; all &= friends_[n].ready; }
    if (!any) { over("Your friends left before the game could start."); return; }
    if (all) { begin_play(); return; }
    if (due) for (int n = 2; n <= 4; ++n) if (agreed_.seats >> (n - 1) & 1) {
        Bytes out{'b', (uint8_t)agreed_.seats, (uint8_t)agreed_.device, (uint8_t)agreed_.wide};
        put(out, blob_.size(), 4);
        net_.send_message(n, out);
    }
}

void Copies::start() {
    std::lock_guard<std::mutex> lock(m_);
    if (!host_ || stage_ != Stage::Lobby) return;
    agreed_ = {1, 1, setup_.device, setup_.wide};
    for (int n = 2; n <= 4; ++n) if (friends_[n].here && friends_[n].matches) { agreed_.seats |= 1u << (n - 1); agreed_.wide |= friends_[n].wide; }
    if (agreed_.seats == 1) return;
    net_.close_door();
    blob_ = pack_folder(setup_.save);
    if (blob_.size() > kLargestSave) { over("Your save is too large to share."); return; }
    stage_ = Stage::Sharing;
    say("sharing the save, " + std::to_string(blob_.size()) + " bytes");
}

void Copies::begin_play() {
    sync_.begin(agreed_.me, agreed_.seats, kFirstDelay);
    if (host_) for (int n = 2; n <= 4; ++n) if ((agreed_.seats >> (n - 1) & 1) && !friends_[n].here) sync_.retire(n);
    stage_ = Stage::Playing;
    last_delay_ = kFirstDelay;
    summary_ = Clock::now();
    say("start: player " + std::to_string(agreed_.me) + ", seats " + std::to_string(agreed_.seats) + ", wide " + std::to_string(agreed_.wide));
}

void Copies::play(Clock::time_point now, const Status& st) {
    if (host_ && now - linked_ >= milliseconds(500)) {
        linked_ = now;
        for (int n = 2; n <= 4; ++n) {
            if (!(agreed_.seats >> (n - 1) & 1) || sync_.retired(n)) continue;
            const auto p = std::find_if(st.players.begin(), st.players.end(), [&](const Player& x) { return x.number == n; });
            if (p == st.players.end()) sync_.retire(n);
            else sync_.link(n, p->ping / 2.0, p->uneven);
        }
    }
    for (int n = 2; n <= 4; ++n)
        if (sync_.retired(n) && !(retired_ >> n & 1)) {
            retired_ |= 1u << n;
            news_.push_back(player(n) + " is no longer in the game");
            say(player(n) + " left at step " + std::to_string(sync_.step()));
        }
    if (sync_.split_at() && !split_) {
        split_ = sync_.split_at();
        news_.push_back("The games no longer match. Go back to the main menu together and start again.");
        say("SPLIT at step " + std::to_string(sync_.split_at()) + " with player " + std::to_string(sync_.split_with()) + ", now at " + std::to_string(sync_.step()));
    }
    if (sync_.delay() != last_delay_) {
        say("delay " + std::to_string(last_delay_) + " -> " + std::to_string(sync_.delay()) + " at step " + std::to_string(sync_.step()));
        last_delay_ = sync_.delay();
    }
    if (now - summary_ >= std::chrono::minutes(1)) {
        summary_ = now;
        std::string pings;
        for (const Player& p : st.players) pings += " " + std::to_string(p.number) + ":" + std::to_string(p.ping) + "ms";
        if (!host_) pings = " " + std::to_string(st.ping) + "ms";
        say("step " + std::to_string(sync_.step()) + ", delay " + std::to_string(sync_.delay()) + ", ping" + pings + ", waits " + std::to_string(waits_) +
            ", " + std::to_string((int)waited_) + " ms in all, longest " + std::to_string((int)longest_));
        waits_ = 0; waited_ = longest_ = 0;
    }
    for (int n = 1; n <= 4; ++n) {
        if (n == agreed_.me || !(agreed_.seats >> (n - 1) & 1) || (!host_ && n != 1) || (host_ && sync_.retired(n))) continue;
        if (now - sent_[n] < milliseconds(sync_.fresh(n) ? 1 : 16)) continue;
        sent_[n] = now;
        Bytes out = sync_.message(n, ms(now));
        out.insert(out.begin(), 't');
        net_.send_message(n, out);
    }
}

Copies::View Copies::view() const {
    const Status st = net_.status();
    std::lock_guard<std::mutex> lock(m_);
    View v;
    v.host = host_; v.problem = problem_;
    v.playing = stage_ == Stage::Playing; v.starting = stage_ == Stage::Sharing;
    if (!host_) return v;
    bool any = false, all = true;
    for (const Player& p : st.players) {
        const Friend& f = friends_[p.number];
        const std::string state = !f.here ? "is joining" : f.why.empty() ? v.starting ? f.ready ? "is ready" : "is getting your save" : "is here" : f.why;
        v.players.push_back(player(p.number) + " " + state + " (" + std::to_string(p.ping) + " ms)");
        any |= f.matches; all &= f.here;
    }
    v.can_start = stage_ == Stage::Lobby && any && all;
    return v;
}
std::vector<std::string> Copies::take_news() {
    std::lock_guard<std::mutex> lock(m_);
    std::vector<std::string> out;
    out.swap(news_);
    return out;
}
std::string Copies::waiting() const {
    std::lock_guard<std::mutex> lock(m_);
    if (stage_ != Stage::Playing || !waiting_for_ || Clock::now() - waiting_since_ < milliseconds(400)) return {};
    // A guest hears everybody through the host.
    return "Waiting for " + std::string(!host_ && waiting_for_ == 1 ? "the host" : "player " + std::to_string(waiting_for_)) + "...";
}
int Copies::delay() const { std::lock_guard<std::mutex> lock(m_); return sync_.delay(); }

bool Copies::wait_for_start(Agreed& out, const std::function<bool()>& alive) {
    while (alive()) {
        {
            std::lock_guard<std::mutex> lock(m_);
            if (stage_ == Stage::Playing) { out = agreed_; next_step_ = Clock::now(); return true; }
        }
        std::this_thread::sleep_for(milliseconds(5));
    }
    return false;
}

void Copies::checksum(uint32_t sum) {
    std::lock_guard<std::mutex> lock(m_);
    if (stage_ == Stage::Playing && sync_.step()) sync_.checksum(sync_.step(), sum);
}

bool Copies::step(const Hands& hands, bool in_main_menu, input::WiimoteState out[4], const std::function<bool()>& alive) {
    for (;;) {
        std::this_thread::sleep_until(next_step_);
        bool menu = false;
        const input::WiimoteState mine = hands(menu);
        const Pad pad = write_pad(mine, menu);
        Pad pads[4];
        double pace = 0;
        for (bool blocked = false;;) {
            {
                std::lock_guard<std::mutex> lock(m_);
                if (stage_ != Stage::Playing) return false;
                sync_.offer(pad, in_main_menu); // again while waiting: a friend may have left meanwhile
                const auto now = Clock::now();
                const int who = sync_.missing();
                if (!who) {
                    if (blocked) {
                        const double took = ms(now) - ms(waiting_since_);
                        ++waits_; waited_ += took; longest_ = std::max(longest_, took);
                        if (took > 1000) say("waited " + std::to_string((int)took) + " ms for player " + std::to_string(waiting_for_) + " at step " + std::to_string(sync_.step()));
                        next_step_ = now; // this copy was ahead: keep the others' pace
                    }
                    waiting_for_ = 0;
                    sync_.take(pads);
                    steps_ = sync_.step();
                    pace = sync_.pace();
                    break;
                }
                if (!blocked) { blocked = true; waiting_since_ = now; }
                waiting_for_ = who;
            }
            if (!alive()) return false;
            std::this_thread::sleep_for(milliseconds(1));
        }
        next_step_ = std::max(next_step_ + std::chrono::microseconds((int)((1000.0 / 60 + pace) * 1000)), Clock::now() - milliseconds(50));
        int stop = 0;
        for (int i = 0; i < 4 && !stop; ++i) if (paused(pads[i])) stop = i + 1;
        paused_by_ = stop;
        if (stop) { if (!alive()) return false; continue; }
        for (int i = 0; i < 4; ++i) out[i] = read_pad(pads[i]);
        return true;
    }
}
}
