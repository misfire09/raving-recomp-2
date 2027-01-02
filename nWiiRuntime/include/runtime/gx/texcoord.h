#pragma once

#include <cstdint>
#include <cmath>

namespace nwii::runtime::gx {

// Generate a regular texture coordinate from a vertex UV. GX stores texture
// matrices in the same 4-float row bank as position matrices.
inline bool GenerateUvTexCoord(uint32_t info, uint8_t matrix_index,
                               const float (&bank)[256], const float uv[2],
                               float (&out)[3]) {
    unsigned type = (info >> 4) & 7;
    unsigned source = (info >> 7) & 31;
    if (type != 0 || source < 5 || source > 12) return false;
    unsigned base = unsigned(matrix_index & 63) * 4;
    bool project = (info & 2) != 0;
    if (base + (project ? 12 : 8) > 256) return false;
    const float* m = bank + base;
    // An uninitialized matrix is common in the guest's identity slots.
    bool initialized = false;
    for (unsigned i = 0; i < (project ? 12u : 8u); ++i) initialized |= m[i] != 0;
    if (!initialized) {
        out[0] = uv[0]; out[1] = uv[1]; out[2] = 1;
        return true;
    }
    auto row = [&](unsigned r) {
        return m[r * 4] * uv[0] + m[r * 4 + 1] * uv[1] +
               m[r * 4 + 2] + m[r * 4 + 3];
    };
    out[0] = row(0);
    out[1] = row(1);
    out[2] = project ? row(2) : 1;
    return true;
}

// Regular GX texture generation uses the untransformed vertex attributes.
// The optional dual transform uses a separate, wrapping 64-row matrix bank.
inline bool GenerateRegularTexCoord(uint32_t info, uint8_t matrix_index,
                                    const float (&bank)[256], uint32_t post_info,
                                    bool dual, const float (&post)[256],
                                    const uint8_t (&post_rows)[64],
                                    const float input[3], float (&out)[3]) {
    if (((info >> 4) & 7) != 0) return false;
    unsigned base = unsigned(matrix_index & 63) * 4;
    bool project = (info & 2) != 0;
    if (base + (project ? 12 : 8) > 256) return false;
    float xyz[3] = {input[0], input[1], (info & 4) ? input[2] : 1.f};
    const float* m = bank + base;
    bool initialized = false;
    for (unsigned i = 0; i < (project ? 12u : 8u); ++i) initialized |= m[i] != 0;
    if (!initialized) {
        out[0] = xyz[0]; out[1] = xyz[1]; out[2] = 1.f;
    } else {
        auto row = [&](unsigned r) {
            return m[r*4] * xyz[0] + m[r*4+1] * xyz[1] +
                   m[r*4+2] * xyz[2] + m[r*4+3];
        };
        out[0] = row(0); out[1] = row(1); out[2] = project ? row(2) : 1.f;
    }
    if (!dual) return true;
    unsigned idx = post_info & 63;
    unsigned r0 = idx, r1 = (idx + 1) & 63, r2 = (idx + 2) & 63;
    // Some guest setup paths rely on the identity slot without uploading it.
    if (post_rows[r0] != 15 || post_rows[r1] != 15 || post_rows[r2] != 15) return true;
    float v[3] = {out[0], out[1], out[2]};
    if (post_info & 0x100) {
        float len2 = v[0]*v[0] + v[1]*v[1] + v[2]*v[2];
        if (len2 > 0) {
            float inv = 1.f / std::sqrt(len2);
            v[0] *= inv; v[1] *= inv; v[2] *= inv;
        }
    }
    unsigned rows[3] = {r0, r1, r2};
    for (unsigned i = 0; i < 3; ++i) {
        const float* p = post + rows[i] * 4;
        out[i] = p[0]*v[0] + p[1]*v[1] + p[2]*v[2] + p[3];
    }
    return true;
}

} // namespace nwii::runtime::gx
