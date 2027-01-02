#pragma once
#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace nwii::runtime::online {
struct Endpoint {
    uint32_t ip = 0;   // host byte order
    uint16_t port = 0;
    bool operator==(const Endpoint& o) const { return ip == o.ip && port == o.port; }
};
std::string to_text(const Endpoint& e);

// Codes players send each other. An invite holds the addresses the host can be
// reached at and a fresh 128-bit secret. A reply holds only addresses.
struct Code {
    bool invite = true;
    std::array<uint8_t, 16> secret{};
    std::vector<Endpoint> endpoints; // the public address first, if known
};
std::string write_code(const Code& code);
// Ignores spaces, dashes, line breaks and letter case.
bool read_code(const std::string& text, Code& code);
}
