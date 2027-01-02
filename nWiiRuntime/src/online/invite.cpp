#include "online/invite.h"
#include <algorithm>

namespace nwii::runtime::online {
namespace {
const char kDigits[] = "0123456789ABCDEFGHJKMNPQRSTVWXYZ"; // no I, L, O or U
int digit(char c) {
    if (c >= 'a' && c <= 'z') c = (char)(c - 32);
    if (c == 'O') c = '0';
    if (c == 'I' || c == 'L') c = '1';
    for (int i = 0; i < 32; ++i) if (kDigits[i] == c) return i;
    return -1;
}
uint16_t checksum(const std::vector<uint8_t>& data, size_t size) {
    uint16_t crc = 0xFFFF;
    for (size_t i = 0; i < size; ++i) {
        crc ^= (uint16_t)(data[i] << 8);
        for (int b = 0; b < 8; ++b) crc = (uint16_t)(crc & 0x8000 ? crc << 1 ^ 0x1021 : crc << 1);
    }
    return crc;
}
constexpr size_t kMost = 4;
}

std::string to_text(const Endpoint& e) {
    return std::to_string(e.ip >> 24) + "." + std::to_string(e.ip >> 16 & 255) + "." +
           std::to_string(e.ip >> 8 & 255) + "." + std::to_string(e.ip & 255) + ":" + std::to_string(e.port);
}

std::string write_code(const Code& code) {
    std::vector<uint8_t> data{(uint8_t)(code.invite ? 0x11 : 0x12)};
    if (code.invite) data.insert(data.end(), code.secret.begin(), code.secret.end());
    const size_t count = std::min(code.endpoints.size(), kMost);
    data.push_back((uint8_t)count);
    for (size_t i = 0; i < count; ++i) {
        const Endpoint& e = code.endpoints[i];
        for (int s = 24; s >= 0; s -= 8) data.push_back((uint8_t)(e.ip >> s));
        data.push_back((uint8_t)(e.port >> 8)); data.push_back((uint8_t)e.port);
    }
    const uint16_t crc = checksum(data, data.size());
    data.push_back((uint8_t)(crc >> 8)); data.push_back((uint8_t)crc);
    std::string out;
    uint32_t bits = 0;
    int have = 0, group = 0;
    auto put = [&](uint32_t v) {
        if (group == 5) { out += '-'; group = 0; }
        out += kDigits[v]; ++group;
    };
    for (uint8_t byte : data) {
        bits = bits << 8 | byte; have += 8;
        while (have >= 5) { put(bits >> (have - 5) & 31); have -= 5; }
        bits &= (1u << have) - 1;
    }
    if (have) put(bits << (5 - have) & 31);
    return out;
}

bool read_code(const std::string& text, Code& code) {
    if (text.size() > 400) return false;
    std::vector<uint8_t> data;
    uint32_t bits = 0;
    int have = 0;
    for (char c : text) {
        if (c == '-' || c == ' ' || c == '\n' || c == '\r' || c == '\t') continue;
        const int d = digit(c);
        if (d < 0) return false;
        bits = bits << 5 | (uint32_t)d; have += 5;
        if (have >= 8) { data.push_back((uint8_t)(bits >> (have - 8))); have -= 8; }
        bits &= (1u << have) - 1;
    }
    if (bits || data.empty() || (data[0] != 0x11 && data[0] != 0x12)) return false;
    Code out;
    out.invite = data[0] == 0x11;
    size_t at = 1;
    if (out.invite) {
        if (data.size() < 18) return false;
        std::copy_n(data.begin() + 1, 16, out.secret.begin());
        at = 17;
    }
    if (at >= data.size()) return false;
    const size_t count = data[at++];
    if (!count || count > kMost || data.size() != at + count * 6 + 2) return false;
    if (checksum(data, data.size() - 2) != (data[data.size() - 2] << 8 | data[data.size() - 1])) return false;
    for (size_t i = 0; i < count; ++i, at += 6) {
        Endpoint e;
        e.ip = (uint32_t)data[at] << 24 | data[at + 1] << 16 | data[at + 2] << 8 | data[at + 3];
        e.port = (uint16_t)(data[at + 4] << 8 | data[at + 5]);
        if (!e.ip || !e.port || e.ip >> 28 >= 14) return false; // no multicast or broadcast
        out.endpoints.push_back(e);
    }
    code = out;
    return true;
}
}
