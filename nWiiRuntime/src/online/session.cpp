#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <mstcpip.h>
#include <bcrypt.h>
#pragma comment(lib, "ws2_32.lib")
#pragma comment(lib, "bcrypt.lib")
#else
#include <arpa/inet.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <sys/random.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
#endif
#include "online/session.h"
#include "online/codec.h"
#include "monocypher.h"
#include <algorithm>
#include <atomic>
#include <bitset>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <map>
#include <mutex>
#include <thread>

#if defined(_WIN32) && !defined(SIO_UDP_CONNRESET)
#define SIO_UDP_CONNRESET _WSAIOW(IOC_VENDOR, 12)
#endif

namespace nwii::runtime::online {
namespace {
using Clock = std::chrono::steady_clock;
using Time = Clock::time_point;
using std::chrono::milliseconds;
using Bytes = std::vector<uint8_t>;
using Key = std::array<uint8_t, 32>;
double ms_since(Time t) { return std::chrono::duration<double, std::milli>(Clock::now() - t).count(); }

constexpr uint8_t kVersion = 2;
constexpr uint8_t kCopiesVersion = 101; // friends who run their own copies
constexpr uint8_t kMagic[4] = {'R', 'R', '2', 'P'};
constexpr size_t kChunk = 1100;   // stays below common packet limits
constexpr uint16_t kPort = 27520; // tried first, so a router can forward it
enum Packet : uint8_t { kHello = 1, kWelcome = 2, kData = 3, kKnock = 4 };
enum Message : uint8_t { kVideo = 'V', kSound = 'A', kInput = 'I', kMissing = 'N', kNeedKey = 'K',
                         kPing = 'P', kPong = 'Q', kReport = 'S', kBye = 'B', kCopies = 'C' };

#ifdef _WIN32
using Socket = SOCKET;
const Socket kNoSocket = INVALID_SOCKET;
void close_socket(Socket s) { closesocket(s); }
bool random_bytes(void* out, size_t size) {
    return BCryptGenRandom(nullptr, (PUCHAR)out, (ULONG)size, BCRYPT_USE_SYSTEM_PREFERRED_RNG) == 0;
}
void start_sockets() { static WSADATA data; static const int once = WSAStartup(MAKEWORD(2, 2), &data); (void)once; }
#else
using Socket = int;
const Socket kNoSocket = -1;
void close_socket(Socket s) { ::close(s); }
bool random_bytes(void* out, size_t size) { return getrandom(out, size, 0) == (ssize_t)size; }
void start_sockets() {}
#endif

sockaddr_in address_of(const Endpoint& e) {
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(e.ip);
    a.sin_port = htons(e.port);
    return a;
}

struct Writer {
    Bytes data;
    void u8(uint32_t v) { data.push_back((uint8_t)v); }
    void u16(uint32_t v) { u8(v); u8(v >> 8); }
    void u32(uint32_t v) { u16(v); u16(v >> 16); }
    void real(float v) { u16((uint16_t)(int16_t)std::lround(std::clamp(std::isfinite(v) ? v : 0.f, -7.9f, 7.9f) * 4096)); }
    void bytes(const uint8_t* p, size_t n) { data.insert(data.end(), p, p + n); }
};
struct Reader {
    const uint8_t* p;
    size_t left;
    bool ok = true;
    uint32_t u8() { if (!left) { ok = false; return 0; } --left; return *p++; }
    uint32_t u16() { const uint32_t a = u8(); return a | u8() << 8; }
    uint32_t u32() { const uint32_t a = u16(); return a | u16() << 16; }
    float real() { return (int16_t)u16() / 4096.f; }
};

// One encrypted, authenticated direction pair between two computers.
struct Channel {
    Key key{};
    bool host = false;
    uint64_t sent = 0, newest = 0;
    std::bitset<1024> seen;

    Bytes seal(uint8_t tag, const Bytes& plain) {
        const uint64_t counter = ++sent;
        uint8_t nonce[24] = {};
        nonce[0] = host ? 1 : 2;
        Bytes out(1 + 1 + 8 + 16 + plain.size());
        out[0] = kData; out[1] = tag;
        for (int i = 0; i < 8; ++i) out[2 + i] = nonce[8 + i] = (uint8_t)(counter >> (8 * i));
        crypto_aead_lock(out.data() + 26, out.data() + 10, key.data(), nonce, out.data(), 2, plain.data(), plain.size());
        return out;
    }
    bool open(const uint8_t* data, size_t size, Bytes& plain) {
        if (size < 26) return false;
        uint64_t counter = 0;
        uint8_t nonce[24] = {};
        nonce[0] = host ? 2 : 1;
        for (int i = 0; i < 8; ++i) { counter |= (uint64_t)data[2 + i] << (8 * i); nonce[8 + i] = data[2 + i]; }
        // Each packet counts once, so a recorded one cannot be played back.
        if (!counter || counter + seen.size() <= newest) return false;
        if (counter <= newest && seen[counter % seen.size()]) return false;
        plain.resize(size - 26);
        if (crypto_aead_unlock(plain.data(), data + 10, key.data(), nonce, data, 2, data + 26, size - 26) != 0) return false;
        if (counter > newest) {
            if (counter - newest >= seen.size()) seen.reset();
            else for (uint64_t c = newest + 1; c < counter; ++c) seen[c % seen.size()] = false;
            newest = counter;
        }
        seen[counter % seen.size()] = true;
        return true;
    }
};

Bytes seal_open_letter(uint8_t type, const Key& key, const Bytes& plain) {
    Bytes out(1 + 24 + 16 + plain.size());
    out[0] = type;
    if (!random_bytes(out.data() + 1, 24)) return {};
    crypto_aead_lock(out.data() + 41, out.data() + 25, key.data(), out.data() + 1, out.data(), 1, plain.data(), plain.size());
    return out;
}
bool read_open_letter(const Key& key, const uint8_t* data, size_t size, Bytes& plain) {
    if (size < 41) return false;
    plain.resize(size - 41);
    return crypto_aead_unlock(plain.data(), data + 25, key.data(), data + 1, data, 1, data + 41, size - 41) == 0;
}
Key derive(const void* a, size_t an, const uint8_t* b = nullptr, const uint8_t* c = nullptr) {
    Bytes in((const uint8_t*)a, (const uint8_t*)a + an);
    if (b) in.insert(in.end(), b, b + 16);
    if (c) in.insert(in.end(), c, c + 16);
    Key out;
    crypto_blake2b(out.data(), out.size(), in.data(), in.size());
    return out;
}

void write_controls(Writer& w, const input::WiimoteState& s) {
    w.u32(s.buttons);
    w.real(s.ir_x); w.real(s.ir_y); w.real(s.stick_x); w.real(s.stick_y);
    w.real(s.tilt_x); w.real(s.tilt_y); w.real(s.swing_x); w.real(s.swing_y);
    w.real(s.right_x); w.real(s.right_y);
    w.u8((s.shake_remote ? 1 : 0) | (s.shake_nunchuk ? 2 : 0) | (s.left_shoulder ? 4 : 0) |
         (s.right_shoulder ? 8 : 0) | (s.pad_x ? 16 : 0) | (s.pad_b ? 32 : 0));
}
input::WiimoteState read_controls(Reader& r) {
    input::WiimoteState s{};
    s.buttons = r.u32() & 0x7F1F; // the buttons a Wii Remote and Nunchuk have, without Home
    s.ir_x = std::clamp(r.real(), 0.f, 1.f); s.ir_y = std::clamp(r.real(), 0.f, 1.f);
    auto unit = [&] { return std::clamp(r.real(), -1.f, 1.f); };
    s.stick_x = unit(); s.stick_y = unit(); s.tilt_x = unit(); s.tilt_y = unit();
    s.swing_x = r.real(); s.swing_y = r.real();
    s.right_x = unit(); s.right_y = unit();
    const uint32_t f = r.u8();
    s.shake_remote = f & 1; s.shake_nunchuk = f & 2; s.left_shoulder = f & 4;
    s.right_shoulder = f & 8; s.pad_x = f & 16; s.pad_b = f & 32;
    return s;
}

struct Peer {
    int number = 0;
    Endpoint address;
    Channel channel;
    std::array<uint8_t, 16> client{}, server{};
    bool active = false;
    Time created = Clock::now(), heard = created, pinged{}, last_input{};
    int ping = 0;
    float loss = 0, uneven = 0;
    uint32_t input_sequence = 0;
    input::WiimoteState latest{};
    // Hold each press long enough for the game to read it, however brief.
    Time held[32]{}, shaken[2]{};
};

struct Picture {
    uint32_t id = 0;
    bool key = false;
    std::vector<Bytes> parts;
    Time made = Clock::now();
};
struct Arriving {
    std::vector<Bytes> parts;
    size_t have = 0;
    bool key = false;
    Time first = Clock::now(), asked{};
    bool complete() const { return !parts.empty() && have == parts.size(); }
};
}

struct Session::Impl {
    mutable std::mutex m;
    std::condition_variable picture_ready;
    std::thread net, encoder;
    std::atomic<bool> running{false};
    std::atomic<int> active_players{0};
    std::atomic<unsigned> local_players{0};
    Socket sock = kNoSocket;
    Status st;
    std::vector<std::string> news;
    Key base{};
    std::vector<Endpoint> targets, knock;
    Time knock_until{};
    double test_loss = 0, test_delay = 0, test_uneven = 0;
    std::multimap<Time, std::pair<Endpoint, Bytes>> held;
    bool local_only = false;
    bool copies = false, door_closed = false;
    std::deque<std::pair<int, Bytes>> messages;
    uint8_t version() const { return copies ? kCopiesVersion : kVersion; }
    void keep_message(int from, const Bytes& plain) {
        if (messages.size() < 4000) messages.emplace_back(from, Bytes(plain.begin() + 1, plain.end()));
    }

    // host
    std::vector<Peer> peers;
    Bytes waiting_picture;
    bool have_picture = false, want_key = false;
    uint32_t picture_id = 0;
    std::deque<Picture> recent;
    double bitrate = 3.5e6;
    std::vector<int16_t> sound_pending;
    int sound_steps[2] = {0, 0};
    uint32_t sound_id = 0;

    // guest
    std::array<uint8_t, 16> hello_id{};
    Peer server;
    std::map<uint32_t, Arriving> arriving;
    uint32_t next_picture = 0;
    bool need_key = true;
    Time asked_key{};
    VideoDecoder decoder;
    Bytes shown;
    bool new_picture = false;
    std::deque<int16_t> speaker;
    bool speaker_ready = false;
    uint32_t next_sound = 0, input_id = 0;
    input::WiimoteState sent_controls[2]{};

    // ---- sending -----------------------------------------------------------
    void send_raw(const Endpoint& to, const Bytes& data) {
        if (sock == kNoSocket || data.empty()) return;
        if (test_loss > 0) {
            uint32_t r = 0; random_bytes(&r, 4);
            if (r / 4294967296.0 < test_loss) return;
        }
        const sockaddr_in a = address_of(to);
        ::sendto(sock, (const char*)data.data(), (int)data.size(), 0, (const sockaddr*)&a, sizeof(a));
    }
    void send(Peer& p, const Bytes& message) { send_raw(p.address, p.channel.seal((uint8_t)p.number, message)); }

    bool open_socket() {
        start_sockets();
        sock = ::socket(AF_INET, SOCK_DGRAM, 0);
        if (sock == kNoSocket) return false;
        int size = 1 << 20;
        ::setsockopt(sock, SOL_SOCKET, SO_SNDBUF, (const char*)&size, sizeof(size));
        ::setsockopt(sock, SOL_SOCKET, SO_RCVBUF, (const char*)&size, sizeof(size));
#ifdef _WIN32
        // Without this one unreachable address makes every later read fail.
        BOOL off = FALSE; DWORD got = 0;
        WSAIoctl(sock, SIO_UDP_CONNRESET, &off, sizeof(off), nullptr, 0, &got, nullptr, nullptr);
        u_long nonblocking = 1; ioctlsocket(sock, FIONBIO, &nonblocking);
#else
        fcntl(sock, F_SETFL, O_NONBLOCK);
#endif
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_addr.s_addr = htonl(local_only ? INADDR_LOOPBACK : INADDR_ANY);
        a.sin_port = htons(st.role == Role::Host ? kPort : 0);
        if (::bind(sock, (sockaddr*)&a, sizeof(a)) == 0) return true;
        a.sin_port = 0;
        if (::bind(sock, (sockaddr*)&a, sizeof(a)) == 0) return true;
        close_socket(sock); sock = kNoSocket;
        return false;
    }
    uint16_t local_port() const {
        sockaddr_in a{};
        socklen_t size = sizeof(a);
        ::getsockname(sock, (sockaddr*)&a, &size);
        return ntohs(a.sin_port);
    }
    std::vector<Endpoint> local_addresses() const {
        std::vector<Endpoint> out;
        const uint16_t port = local_port();
        auto add = [&](uint32_t ip) {
            const Endpoint e{ip, port};
            if (ip >> 24 != 127 && ip >> 16 != 0xA9FE && ip && out.size() < 3 && std::find(out.begin(), out.end(), e) == out.end())
                out.push_back(e);
        };
        if (local_only) { out.push_back({0x7F000001, port}); return out; }
        // The address used for the internet first. Connecting a UDP socket sends nothing.
        const Socket probe = ::socket(AF_INET, SOCK_DGRAM, 0);
        if (probe != kNoSocket) {
            const sockaddr_in to = address_of({0x08080808, 53});
            sockaddr_in me{};
            socklen_t size = sizeof(me);
            if (::connect(probe, (const sockaddr*)&to, sizeof(to)) == 0 && ::getsockname(probe, (sockaddr*)&me, &size) == 0)
                add(ntohl(me.sin_addr.s_addr));
            close_socket(probe);
        }
        // Then others, such as a private network app that friends share.
        char name[256] = {};
        addrinfo want{}, *list = nullptr;
        want.ai_family = AF_INET;
        if (::gethostname(name, sizeof(name) - 1) == 0 && ::getaddrinfo(name, nullptr, &want, &list) == 0) {
            for (addrinfo* i = list; i; i = i->ai_next) add(ntohl(((sockaddr_in*)i->ai_addr)->sin_addr.s_addr));
            ::freeaddrinfo(list);
        }
        return out;
    }

    // Ask a public server which address our packets come from (RFC 5389).
    Endpoint find_public_address() {
        if (local_only) return {};
        static const char* const servers[][2] = {{"stun.l.google.com", "19302"}, {"stun.cloudflare.com", "3478"}};
        for (const auto& server : servers) {
            if (!running) return {};
            addrinfo want{}, *list = nullptr;
            want.ai_family = AF_INET; want.ai_socktype = SOCK_DGRAM;
            if (::getaddrinfo(server[0], server[1], &want, &list) != 0 || !list) continue;
            const sockaddr_in to = *(sockaddr_in*)list->ai_addr;
            ::freeaddrinfo(list);
            uint8_t ask[20] = {0, 1, 0, 0, 0x21, 0x12, 0xA4, 0x42};
            random_bytes(ask + 8, 12);
            for (int attempt = 0; attempt < 4 && running; ++attempt) {
                ::sendto(sock, (const char*)ask, sizeof(ask), 0, (const sockaddr*)&to, sizeof(to));
                const Time until = Clock::now() + milliseconds(400);
                while (Clock::now() < until && running) {
                    uint8_t in[2048];
                    Endpoint from;
                    const int n = receive(in, sizeof(in), from, 20);
                    if (n < 20 || in[0] != 1 || in[1] != 1 || std::memcmp(in + 4, ask + 4, 16) != 0) continue;
                    for (int at = 20; at + 4 <= n;) {
                        const int type = in[at] << 8 | in[at + 1], size = in[at + 2] << 8 | in[at + 3];
                        if (at + 4 + size > n) break;
                        if (type == 0x20 && size >= 8 && in[at + 5] == 1) {
                            Endpoint e;
                            e.port = (uint16_t)((in[at + 6] << 8 | in[at + 7]) ^ 0x2112);
                            e.ip = ((uint32_t)in[at + 8] << 24 | in[at + 9] << 16 | in[at + 10] << 8 | in[at + 11]) ^ 0x2112A442u;
                            return e;
                        }
                        at += 4 + ((size + 3) & ~3);
                    }
                }
            }
        }
        return {};
    }

    // Tests only: everything arrives `test_delay` ms late, and up to `test_uneven` more.
    int receive(uint8_t* data, size_t size, Endpoint& from, int wait_ms) {
        if (test_delay <= 0 && test_uneven <= 0) return receive_now(data, size, from, wait_ms);
        for (int n; (n = receive_now(data, size, from, wait_ms)) > 0; wait_ms = 0) {
            uint32_t r = 0; random_bytes(&r, 4);
            held.emplace(Clock::now() + std::chrono::microseconds((int64_t)((test_delay + test_uneven * (r / 4294967296.0)) * 1000)),
                         std::make_pair(from, Bytes(data, data + n)));
        }
        if (held.empty() || held.begin()->first > Clock::now()) return 0;
        const auto [sender, bytes] = held.begin()->second;
        held.erase(held.begin());
        from = sender;
        std::memcpy(data, bytes.data(), bytes.size());
        return (int)bytes.size();
    }
    int receive_now(uint8_t* data, size_t size, Endpoint& from, int wait_ms) {
        fd_set set;
        FD_ZERO(&set); FD_SET(sock, &set);
        timeval tv{0, wait_ms * 1000};
        if (::select((int)sock + 1, &set, nullptr, nullptr, &tv) <= 0) return 0;
        sockaddr_in a{};
        socklen_t length = sizeof(a);
        const int n = (int)::recvfrom(sock, (char*)data, (int)size, 0, (sockaddr*)&a, &length);
        from = {ntohl(a.sin_addr.s_addr), ntohs(a.sin_port)};
        return n;
    }

    void fail(const std::string& why) { st.phase = Phase::Failed; st.problem = why; }

    // ---- network thread ----------------------------------------------------
    void run() {
        const Endpoint outside = find_public_address();
        {
            std::lock_guard<std::mutex> lock(m);
            Code code;
            code.invite = st.role == Role::Host;
            code.secret = secret;
            if (outside.ip) code.endpoints.push_back(outside);
            for (const Endpoint& e : local_addresses()) if (!(e == outside)) code.endpoints.push_back(e);
            st.public_address = outside.ip != 0;
            if (code.endpoints.empty()) { fail("No network connection was found."); running = false; return; }
            st.code = write_code(code);
            st.phase = Phase::Waiting;
        }
        const Time began = Clock::now();
        Time hello{}, tick{}, report = began;
        std::vector<uint8_t> buffer(2048);
        while (running) {
            Endpoint from;
            // Drain what has arrived, then do timed work.
            int n = receive(buffer.data(), buffer.size(), from, 2);
            for (int i = 0; i < 400 && n > 0; ++i) {
                std::lock_guard<std::mutex> lock(m);
                st.role == Role::Host ? host_packet(buffer.data(), (size_t)n, from) : guest_packet(buffer.data(), (size_t)n, from);
                n = receive(buffer.data(), buffer.size(), from, 0);
            }
            std::unique_lock<std::mutex> lock(m);
            const Time now = Clock::now();
            if (st.phase == Phase::Failed) break;
            if (st.role == Role::Guest) {
                if (!server.active) {
                    if (now - hello >= milliseconds(250)) {
                        hello = now;
                        Writer w;
                        w.bytes(kMagic, 4); w.u8(version()); w.bytes(hello_id.data(), 16);
                        const Bytes letter = seal_open_letter(kHello, base, w.data);
                        for (const Endpoint& e : targets) send_raw(e, letter);
                    }
                    if (now - began > std::chrono::minutes(5)) fail("Your friend's game did not answer.");
                } else {
                    guest_work(now, lock);
                    if (now - server.heard > std::chrono::seconds(8)) fail("The connection to your friend was lost.");
                }
            } else {
                for (size_t i = 0; i < peers.size();) {
                    Peer& p = peers[i];
                    const bool gone = p.active ? now - p.heard > std::chrono::seconds(8) : now - p.created > std::chrono::seconds(8);
                    if (gone) drop(i, " lost connection"); else ++i;
                }
                if (now < knock_until && now - tick >= milliseconds(100)) {
                    // Sending first opens the way for the friend's packets.
                    tick = now;
                    Bytes b{kKnock};
                    for (const Endpoint& e : knock) send_raw(e, b);
                }
                if (now - report > std::chrono::seconds(1)) {
                    report = now;
                    float worst = 0;
                    bool any = false;
                    for (const Peer& p : peers) if (p.active) { worst = std::max(worst, p.loss); any = true; }
                    if (any) bitrate = std::clamp(bitrate * (worst > 0.05f ? 0.75 : worst < 0.015f ? 1.05 : 1.0), 0.8e6, 5e6);
                }
            }
            auto ping = [&](Peer& p) {
                if (!p.active || now - p.pinged < milliseconds(copies ? 200 : 500)) return;
                p.pinged = now;
                Writer w;
                w.u8(kPing); w.u32((uint32_t)std::chrono::duration_cast<milliseconds>(now - epoch).count());
                send(p, w.data);
            };
            if (st.role == Role::Host) for (Peer& p : peers) ping(p); else ping(server);
        }
        running = false;
        picture_ready.notify_all();
    }
    const Time epoch = Clock::now();
    std::array<uint8_t, 16> secret{};

    void count_players() {
        int n = 0;
        st.players.clear();
        for (const Peer& p : peers) if (p.active) { ++n; st.players.push_back({p.number, p.ping, p.loss, p.uneven}); }
        active_players = n;
        if (st.phase != Phase::Failed) st.phase = n ? Phase::Connected : Phase::Waiting;
    }
    void drop(size_t i, const char* why) {
        if (peers[i].active) news.push_back("Player " + std::to_string(peers[i].number) + why);
        peers.erase(peers.begin() + (long)i);
        count_players();
    }

    // ---- host --------------------------------------------------------------
    void host_packet(const uint8_t* data, size_t size, const Endpoint& from) {
        Bytes plain;
        if (data[0] == kHello) {
            if (!read_open_letter(base, data, size, plain) || plain.size() != 21 || std::memcmp(plain.data(), kMagic, 4) != 0) return;
            std::array<uint8_t, 16> id;
            std::copy_n(plain.begin() + 5, 16, id.begin());
            Peer* peer = nullptr;
            for (Peer& p : peers) if (p.client == id) peer = &p;
            int number = 0;
            if (peer) {
                if (peer->active) return;
                number = peer->number;
                peer->address = from;
            } else if (plain[4] == version() && !door_closed) {
                for (int n = 2; n <= 4 && !number; ++n) {
                    bool used = local_players >> (n - 1) & 1;
                    for (const Peer& p : peers) used |= p.number == n;
                    if (!used) number = n;
                }
                if (number) {
                    Peer p;
                    p.number = number; p.address = from; p.client = id;
                    if (!random_bytes(p.server.data(), 16)) return;
                    p.channel.host = true;
                    p.channel.key = derive(base.data(), base.size(), id.data(), p.server.data());
                    peers.push_back(p);
                    peer = &peers.back();
                }
            }
            Writer w; // number 0 means the game is full or a different version
            w.bytes(kMagic, 4); w.u8(version()); w.bytes(id.data(), 16);
            w.bytes(peer ? peer->server.data() : id.data(), 16); w.u8(number);
            send_raw(from, seal_open_letter(kWelcome, base, w.data));
            return;
        }
        if (data[0] != kData || size < 26) return;
        for (size_t i = 0; i < peers.size(); ++i) {
            Peer& p = peers[i];
            if (p.number != data[1] || !p.channel.open(data, size, plain)) continue;
            p.address = from;
            p.heard = Clock::now();
            if (!p.active) {
                p.active = true;
                want_key = true;
                news.push_back("Player " + std::to_string(p.number) + " joined");
                count_players();
            }
            Reader r{plain.data(), plain.size()};
            switch (r.u8()) {
            case kInput: {
                const uint32_t id = r.u32();
                const input::WiimoteState s = read_controls(r);
                if (!r.ok || (int32_t)(id - p.input_sequence) <= 0) break;
                p.input_sequence = id;
                p.latest = s;
                p.last_input = p.heard;
                for (int b = 0; b < 32; ++b) if (s.buttons >> b & 1) p.held[b] = p.heard;
                if (s.shake_remote) p.shaken[0] = p.heard;
                if (s.shake_nunchuk) p.shaken[1] = p.heard;
                break;
            }
            case kMissing: {
                const uint32_t id = r.u32();
                for (const Picture& pic : recent) {
                    if (pic.id != id) continue;
                    for (int k = 0; k < 200 && r.left >= 2; ++k) {
                        const uint32_t part = r.u16();
                        if (part < pic.parts.size()) send(p, pic.parts[part]);
                    }
                    break;
                }
                break;
            }
            case kNeedKey: want_key = true; break;
            case kReport: {
                const float loss = (float)r.u8() / 255.f;
                if (r.ok) p.loss = p.loss * 0.5f + loss * 0.5f;
                count_players();
                break;
            }
            case kBye: drop(i, " left"); break;
            case kCopies: if (copies) keep_message(p.number, plain); break;
            default: common(p, plain);
            }
            return;
        }
    }
    void common(Peer& p, const Bytes& plain) {
        Reader r{plain.data(), plain.size()};
        const uint32_t type = r.u8(), stamp = r.u32();
        if (!r.ok) return;
        const uint32_t now = (uint32_t)std::chrono::duration_cast<milliseconds>(Clock::now() - epoch).count();
        if (type == kPing) {
            Writer w; w.u8(kPong); w.u32(stamp);
            send(p, w.data);
        } else if (type == kPong && now - stamp < 5000) {
            const float off = p.ping ? std::abs((float)(now - stamp) - (float)p.ping) : 0;
            p.uneven = std::max(off * 0.5f, p.uneven * 0.97f); // up at once, down slowly
            p.ping = p.ping ? (p.ping * 3 + (int)(now - stamp) + 2) / 4 : std::max(1, (int)(now - stamp));
            if (st.role == Role::Host) count_players(); else st.ping = p.ping;
        }
    }
    void encode_loop() {
        VideoEncoder coder;
        Time last_key{};
        while (running) {
            Bytes picture;
            bool key;
            int target;
            {
                std::unique_lock<std::mutex> lock(m);
                picture_ready.wait_for(lock, milliseconds(100), [&] { return have_picture || !running; });
                if (!running) break;
                if (!have_picture) continue;
                picture.swap(waiting_picture);
                have_picture = false;
                // At most three key pictures a second, or they crowd out the rest.
                key = !picture_id || (want_key && ms_since(last_key) > 300);
                if (key) { want_key = false; last_key = Clock::now(); }
                target = (int)(bitrate / 8 / 60);
            }
            const Bytes coded = coder.encode(picture.data(), key, target);
            if (coded.empty()) continue;
            Picture out;
            out.key = key;
            const size_t count = (coded.size() + kChunk - 1) / kChunk;
            {
                std::lock_guard<std::mutex> lock(m);
                out.id = ++picture_id;
                for (size_t i = 0; i < count; ++i) {
                    Writer w;
                    w.u8(kVideo); w.u32(out.id); w.u8(key); w.u16((uint32_t)i); w.u16((uint32_t)count);
                    w.bytes(coded.data() + i * kChunk, std::min(kChunk, coded.size() - i * kChunk));
                    out.parts.push_back(std::move(w.data));
                }
                recent.push_back(out);
                while (recent.size() > 60) recent.pop_front();
            }
            // Send large pictures in small groups, so home routers can keep up.
            for (size_t i = 0; i < count; ++i) {
                if (i && i % 12 == 0) std::this_thread::sleep_for(milliseconds(1));
                std::lock_guard<std::mutex> lock(m);
                for (Peer& p : peers) if (p.active) send(p, out.parts[i]);
            }
        }
    }

    // ---- guest -------------------------------------------------------------
    void guest_packet(const uint8_t* data, size_t size, const Endpoint& from) {
        Bytes plain;
        if (data[0] == kWelcome && !server.active) {
            if (!read_open_letter(base, data, size, plain) || plain.size() != 38 || std::memcmp(plain.data(), kMagic, 4) != 0 ||
                std::memcmp(plain.data() + 5, hello_id.data(), 16) != 0) return;
            if ((plain[4] == kCopiesVersion) != copies) {
                fail(copies ? "Your friend is showing their game instead. Choose Play alone, then join from the Online page."
                            : "Your friend chose \"Everyone runs the game\". Choose that on the game's Online page, then join.");
                return;
            }
            if (plain[4] != version()) { fail("You and your friend have different versions of the game."); return; }
            if (!plain[37]) { fail("Your friend's game is already full."); return; }
            server.number = st.number = plain[37];
            server.address = from;
            server.channel.host = false;
            server.channel.key = derive(base.data(), base.size(), hello_id.data(), plain.data() + 21);
            server.active = true;
            server.heard = Clock::now();
            st.phase = Phase::Connected;
            news.push_back("Connected. You are player " + std::to_string(st.number));
            return;
        }
        if (data[0] != kData || !server.active || !server.channel.open(data, size, plain)) return;
        ++received_since;
        server.address = from;
        server.heard = Clock::now();
        Reader r{plain.data(), plain.size()};
        switch (r.u8()) {
        case kVideo: {
            const uint32_t id = r.u32();
            const bool key = r.u8() != 0;
            const uint32_t part = r.u16(), count = r.u16();
            if (!r.ok || !count || count > 1000 || part >= count || r.left > kChunk) break;
            if (next_picture && (int32_t)(id - next_picture) < 0) break;
            if (arriving.size() > 120) arriving.clear(), need_key = true;
            Arriving& a = arriving[id];
            if (a.parts.empty()) { a.parts.resize(count); a.key = key; }
            if (a.parts.size() != count || !a.parts[part].empty()) break;
            a.parts[part].assign(r.p, r.p + r.left);
            ++a.have;
            break;
        }
        case kSound: {
            const uint32_t id = r.u32();
            if (!r.ok || (next_sound && (int32_t)(id - next_sound) < 0)) break;
            int16_t block[kAudioBlock * 2];
            if (!decode_audio(r.p, r.left, block)) break;
            // Cover a short gap with silence, so sound stays in step.
            if (next_sound) for (uint32_t k = next_sound; k != id && k - next_sound < 8; ++k)
                speaker.insert(speaker.end(), kAudioBlock * 2, 0);
            next_sound = id + 1;
            speaker.insert(speaker.end(), block, block + kAudioBlock * 2);
            constexpr size_t ms = 64; // samples in a millisecond, both ears
            if (speaker.size() > 200 * ms) speaker.erase(speaker.begin(), speaker.end() - 70 * (long)ms);
            break;
        }
        case kBye: fail("Your friend ended the game."); break;
        case kCopies: if (copies) keep_message(1, plain); break;
        default: common(server, plain);
        }
    }
    Time reported = Clock::now();
    void guest_work(Time now, std::unique_lock<std::mutex>& lock) {
        // Show complete pictures in order. A key picture can be joined at any time.
        for (;;) {
            auto it = need_key ? std::find_if(arriving.begin(), arriving.end(), [](auto& a) {
                return a.second.key && a.second.complete(); }) : arriving.find(next_picture);
            if (it == arriving.end() || !it->second.complete()) {
                // Behind, but a newer key picture is ready: jump to it.
                it = std::find_if(arriving.begin(), arriving.end(), [&](auto& a) {
                    return a.second.key && a.second.complete() && (!next_picture || (int32_t)(a.first - next_picture) > 0); });
                if (it == arriving.end()) break;
            }
            Bytes all;
            for (const Bytes& part : it->second.parts) all.insert(all.end(), part.begin(), part.end());
            const bool key = it->second.key;
            next_picture = it->first + 1;
            arriving.erase(arriving.begin(), std::next(it));
            if (key) { decoder.reset(); need_key = false; }
            Bytes rgba;
            // Only this thread uses the decoder. Let the game in meanwhile.
            lock.unlock();
            const bool good = decoder.decode(std::move(all), rgba);
            lock.lock();
            if (good) { shown.swap(rgba); new_picture = true; }
            else need_key = true;
        }
        // Ask again for parts that newer ones have overtaken.
        const int patience = std::clamp(server.ping * 3 + 60, 120, 500);
        if (!arriving.empty()) {
            const uint32_t newest = arriving.rbegin()->first;
            if (!need_key && (int32_t)(newest - next_picture) > 0 && !arriving.count(next_picture)) arriving[next_picture];
            for (auto& [id, a] : arriving) {
                const double age = ms_since(a.first);
                if (a.complete()) continue;
                // After a break only a key picture is of use.
                if (need_key && !a.key) continue;
                if (!need_key && id == next_picture && age > patience) { need_key = true; break; }
                if ((id == newest && age < 25) || (a.asked != Time{} && ms_since(a.asked) < std::max(20, server.ping + 10))) continue;
                a.asked = now;
                Writer w; w.u8(kMissing); w.u32(id);
                if (a.parts.empty()) for (uint32_t k = 0; k < 60; ++k) w.u16(k);
                else for (size_t k = 0, n = 0; k < a.parts.size() && n < 200; ++k) if (a.parts[k].empty()) { w.u16((uint32_t)k); ++n; }
                send(server, w.data);
            }
        }
        if (need_key && !copies && now - asked_key > milliseconds(250)) {
            asked_key = now;
            Writer w; w.u8(kNeedKey);
            send(server, w.data);
        }
        if (now - reported > std::chrono::seconds(1)) {
            reported = now;
            const uint64_t gap = server.channel.newest - last_newest;
            const float loss = gap ? std::clamp(1.f - (float)received_since / (float)gap, 0.f, 1.f) : 0.f;
            last_newest = server.channel.newest; received_since = 0;
            Writer w; w.u8(kReport); w.u8((uint32_t)std::lround(loss * 255));
            send(server, w.data);
        }
    }
    uint64_t last_newest = 0, received_since = 0;

    void begin(Role role) {
        st = Status{};
        st.role = role;
        news.clear(); peers.clear(); targets.clear(); knock.clear(); knock_until = {};
        recent.clear(); arriving.clear(); speaker.clear(); sound_pending.clear();
        have_picture = want_key = new_picture = speaker_ready = false;
        picture_id = next_picture = next_sound = input_id = sound_id = 0;
        last_newest = received_since = 0;
        need_key = true; bitrate = 3.5e6; server = Peer{}; active_players = 0;
        shown.clear(); messages.clear(); door_closed = false;
        for (auto& c : sent_controls) c = {};
    }
    void stop() {
        {
            std::lock_guard<std::mutex> lock(m);
            const Bytes bye{(uint8_t)kBye};
            if (sock != kNoSocket)
                for (int i = 0; i < 3; ++i) {
                    if (st.role == Role::Host) for (Peer& p : peers) { if (p.active) send(p, bye); }
                    else if (server.active && st.phase == Phase::Connected) send(server, bye);
                }
        }
        running = false;
        picture_ready.notify_all();
        if (net.joinable()) net.join();
        if (encoder.joinable()) encoder.join();
        std::lock_guard<std::mutex> lock(m);
        if (sock != kNoSocket) { close_socket(sock); sock = kNoSocket; }
        begin(Role::None);
        crypto_wipe(secret.data(), secret.size());
        crypto_wipe(base.data(), base.size());
    }
};

Session::Session() : impl_(std::make_unique<Impl>()) {}
Session::~Session() { leave(); }

void Session::host() {
    leave();
    Impl& s = *impl_;
    std::lock_guard<std::mutex> lock(s.m);
    s.begin(Role::Host);
    if (!random_bytes(s.secret.data(), s.secret.size())) { s.fail("This computer could not make a secure code."); return; }
    s.base = derive(s.secret.data(), s.secret.size());
    if (!s.open_socket()) { s.fail("The network could not be opened."); return; }
    s.running = true;
    s.net = std::thread([&s] { s.run(); });
    s.encoder = std::thread([&s] { s.encode_loop(); });
}
bool Session::join(const std::string& invite) {
    Code code;
    if (!read_code(invite, code) || !code.invite) return false;
    leave();
    Impl& s = *impl_;
    std::lock_guard<std::mutex> lock(s.m);
    s.begin(Role::Guest);
    s.base = derive(code.secret.data(), code.secret.size());
    s.targets = code.endpoints;
    if (!random_bytes(s.hello_id.data(), s.hello_id.size()) || !s.open_socket()) { s.fail("The network could not be opened."); return true; }
    s.running = true;
    s.net = std::thread([&s] { s.run(); });
    return true;
}
bool Session::accept_reply(const std::string& reply) {
    Code code;
    if (!read_code(reply, code) || code.invite) return false;
    Impl& s = *impl_;
    std::lock_guard<std::mutex> lock(s.m);
    if (s.st.role != Role::Host) return false;
    s.knock = code.endpoints;
    s.knock_until = Clock::now() + std::chrono::minutes(2);
    return true;
}
void Session::remove(int number) {
    Impl& s = *impl_;
    std::lock_guard<std::mutex> lock(s.m);
    for (size_t i = 0; i < s.peers.size(); ++i)
        if (s.peers[i].number == number) {
            for (int k = 0; k < 3; ++k) s.send(s.peers[i], Bytes{(uint8_t)kBye});
            s.drop(i, " was removed");
            return;
        }
}
void Session::leave() { impl_->stop(); }
Status Session::status() const { std::lock_guard<std::mutex> lock(impl_->m); return impl_->st; }
std::vector<std::string> Session::take_news() {
    std::lock_guard<std::mutex> lock(impl_->m);
    std::vector<std::string> out;
    out.swap(impl_->news);
    return out;
}

bool Session::wants_picture() const { return !impl_->copies && impl_->active_players.load(std::memory_order_relaxed) > 0; }
void Session::set_copies(bool on) { std::lock_guard<std::mutex> lock(impl_->m); impl_->copies = on; }
void Session::close_door() { std::lock_guard<std::mutex> lock(impl_->m); impl_->door_closed = true; }
void Session::send_message(int number, const std::vector<uint8_t>& data) {
    Impl& s = *impl_;
    std::lock_guard<std::mutex> lock(s.m);
    Bytes out{(uint8_t)kCopies};
    out.insert(out.end(), data.begin(), data.end());
    if (s.st.role == Role::Guest) { if (number == 1 && s.server.active) s.send(s.server, out); }
    else for (Peer& p : s.peers) if (p.active && p.number == number) s.send(p, out);
}
bool Session::take_message(int& from, std::vector<uint8_t>& data) {
    std::lock_guard<std::mutex> lock(impl_->m);
    if (impl_->messages.empty()) return false;
    from = impl_->messages.front().first;
    data = std::move(impl_->messages.front().second);
    impl_->messages.pop_front();
    return true;
}
void Session::send_picture(std::vector<uint8_t> bgra) {
    Impl& s = *impl_;
    if (!s.running || !wants_picture() || bgra.size() != (size_t)kVideoWidth * kVideoHeight * 4) return;
    {
        std::lock_guard<std::mutex> lock(s.m);
        s.waiting_picture.swap(bgra); // a slow encoder skips to the newest picture
        s.have_picture = true;
    }
    s.picture_ready.notify_one();
}
void Session::send_sound(const int16_t* stereo, size_t frames) {
    Impl& s = *impl_;
    if (!s.running || !wants_picture()) return;
    std::lock_guard<std::mutex> lock(s.m);
    s.sound_pending.insert(s.sound_pending.end(), stereo, stereo + frames * 2);
    size_t at = 0;
    for (; at + kAudioBlock * 2 <= s.sound_pending.size(); at += kAudioBlock * 2) {
        Writer w;
        w.u8(kSound); w.u32(++s.sound_id);
        uint8_t coded[kAudioBytes];
        encode_audio(s.sound_pending.data() + at, coded, s.sound_steps);
        w.bytes(coded, sizeof(coded));
        for (Peer& p : s.peers) if (p.active) s.send(p, w.data);
    }
    s.sound_pending.erase(s.sound_pending.begin(), s.sound_pending.begin() + (long)at);
}
void Session::set_local_players(unsigned mask) { impl_->local_players = mask; }
bool Session::controls(int number, input::WiimoteState& state) {
    Impl& s = *impl_;
    if (!wants_picture()) return false;
    std::lock_guard<std::mutex> lock(s.m);
    for (const Peer& p : s.peers) {
        if (!p.active || p.number != number) continue;
        state = p.latest;
        // Let go of everything if the friend's packets stop arriving.
        const Time now = Clock::now();
        if (now - p.last_input > milliseconds(500)) {
            state = input::released(state);
        } else {
            for (int b = 0; b < 32; ++b) if (now - p.held[b] < milliseconds(50)) state.buttons |= 1u << b;
            if (now - p.shaken[0] < milliseconds(50)) state.shake_remote = true;
            if (now - p.shaken[1] < milliseconds(50)) state.shake_nunchuk = true;
        }
        state.err = 0;
        return true;
    }
    return false;
}

void Session::send_controls(const input::WiimoteState& state) {
    Impl& s = *impl_;
    std::lock_guard<std::mutex> lock(s.m);
    if (s.st.role != Role::Guest || !s.server.active) return;
    Writer w;
    w.u8(kInput); w.u32(++s.input_id);
    // Repeat what was pressed in the last two packets, so losing one packet
    // cannot lose a quick tap.
    input::WiimoteState now = state;
    for (const auto& before : s.sent_controls) {
        now.buttons |= before.buttons;
        now.shake_remote |= before.shake_remote; now.shake_nunchuk |= before.shake_nunchuk;
    }
    s.sent_controls[s.input_id % 2] = state;
    write_controls(w, now);
    s.send(s.server, w.data);
}
bool Session::take_picture(std::vector<uint8_t>& rgba) {
    Impl& s = *impl_;
    std::lock_guard<std::mutex> lock(s.m);
    if (!s.new_picture) return false;
    s.new_picture = false;
    rgba.swap(s.shown);
    return true;
}
void Session::take_sound(int16_t* stereo, size_t frames) {
    Impl& s = *impl_;
    std::memset(stereo, 0, frames * 4);
    std::lock_guard<std::mutex> lock(s.m);
    // Build up a little before starting, to ride out uneven arrival.
    if (!s.speaker_ready && s.speaker.size() < 60 * 64) return;
    s.speaker_ready = true;
    const size_t n = std::min(frames * 2, s.speaker.size());
    std::copy_n(s.speaker.begin(), n, stereo);
    s.speaker.erase(s.speaker.begin(), s.speaker.begin() + (long)n);
    if (n < frames * 2) s.speaker_ready = false;
}
void Session::set_test_conditions(double loss, bool local_only, double delay, double uneven) {
    std::lock_guard<std::mutex> lock(impl_->m);
    impl_->test_loss = loss; impl_->test_delay = delay; impl_->test_uneven = uneven; impl_->local_only = local_only;
}

Session& session() { static Session s; return s; }
}
