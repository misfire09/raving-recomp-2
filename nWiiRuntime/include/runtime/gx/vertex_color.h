#pragma once
#include <cstdint>

namespace nwii::runtime::gx {
// GX color formats RGB565, RGB8, RGBX8, RGBA4, RGBA6 and RGBA8.
inline constexpr unsigned VertexColorSize(uint8_t format) {
    constexpr unsigned sizes[8] = {2, 3, 4, 2, 3, 4, 4, 4};
    return sizes[format & 7];
}

inline void DecodeVertexColor(const uint8_t* p, uint8_t format, float out[4]) {
    auto norm = [](unsigned v, unsigned max) { return float(v) / float(max); };
    switch (format & 7) {
    case 0: {
        unsigned c = (unsigned(p[0]) << 8) | p[1];
        out[0] = norm((c >> 11) & 31, 31);
        out[1] = norm((c >> 5) & 63, 63);
        out[2] = norm(c & 31, 31); out[3] = 1; return;
    }
    case 1: case 2:
        out[0] = norm(p[0], 255); out[1] = norm(p[1], 255);
        out[2] = norm(p[2], 255); out[3] = 1; return;
    case 3: {
        unsigned c = (unsigned(p[0]) << 8) | p[1];
        out[0] = norm((c >> 12) & 15, 15); out[1] = norm((c >> 8) & 15, 15);
        out[2] = norm((c >> 4) & 15, 15); out[3] = norm(c & 15, 15); return;
    }
    case 4: {
        unsigned c = (unsigned(p[0]) << 16) | (unsigned(p[1]) << 8) | p[2];
        out[0] = norm((c >> 18) & 63, 63); out[1] = norm((c >> 12) & 63, 63);
        out[2] = norm((c >> 6) & 63, 63); out[3] = norm(c & 63, 63); return;
    }
    default:
        for (unsigned i = 0; i < 4; ++i) out[i] = norm(p[i], 255);
    }
}
} // namespace nwii::runtime::gx
