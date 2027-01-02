#include "runtime/native_math.h"
#include "runtime/cpu_context.h"
#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>
#include <emmintrin.h>
#include <tmmintrin.h>

#if defined(__GNUC__) || defined(__clang__)
#define NWII_SSSE3 __attribute__((target("ssse3")))
#else
#define NWII_SSSE3
#endif

namespace nwii::runtime {
namespace {
// A guest range as host memory, or null when it is not plain RAM.
uint8_t* span(CPUContext& ctx, uint32_t address, uint64_t bytes) {
    auto& m = ctx.mmu;
    const uint32_t p = address & 0x3FFFFFFFu;
    if (address < 0x80000000u || address >= 0xD8000000u) return nullptr;
    if (p < m.mem1.size()) return bytes <= m.mem1.size() - p ? m.mem1.data() + p : nullptr;
    if (p >= 0x10000000u && p - 0x10000000u < m.mem2.size())
        return bytes <= m.mem2.size() - (p - 0x10000000u) ? m.mem2.data() + (p - 0x10000000u) : nullptr;
    return nullptr;
}
// How far a pointer from span() can be indexed.
size_t room(CPUContext& ctx, const uint8_t* p) {
    auto& m = ctx.mmu;
    if (p >= m.mem1.data() && p < m.mem1.data() + m.mem1.size()) return m.mem1.data() + m.mem1.size() - p;
    return m.mem2.data() + m.mem2.size() - p;
}
uint32_t be32(const uint8_t* p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
uint32_t be16(const uint8_t* p) { return (uint32_t)p[0] << 8 | p[1]; }
float bef(const uint8_t* p) { const uint32_t v = be32(p); float f; std::memcpy(&f, &v, 4); return f; }
void putf(uint8_t* p, float f) { uint32_t v; std::memcpy(&v, &f, 4); p[0] = v >> 24; p[1] = v >> 16; p[2] = v >> 8; p[3] = v; }

NWII_SSSE3 inline __m128i swap_mask() { return _mm_setr_epi8(3, 2, 1, 0, 7, 6, 5, 4, 11, 10, 9, 8, -1, -1, -1, -1); }
// Reads 16 bytes: the caller leaves four spare bytes after the last vector.
NWII_SSSE3 inline __m128 load3(const uint8_t* p) {
    return _mm_castsi128_ps(_mm_shuffle_epi8(_mm_loadu_si128((const __m128i*)p), swap_mask()));
}
NWII_SSSE3 inline void store3(uint8_t* p, __m128 v) {
    const __m128i b = _mm_shuffle_epi8(_mm_castps_si128(v), swap_mask());
    _mm_storel_epi64((__m128i*)p, b);
    const int z = _mm_cvtsi128_si32(_mm_srli_si128(b, 8));
    std::memcpy(p + 8, &z, 4);
}
bool plain_floats(const CPUContext& ctx) { return (ctx.gqr[0] & 0x00070007u) == 0; }
bool done(CPUContext& ctx) { ctx.pc = ctx.lr; return true; }
} // namespace

// GEO_SKN_ComputeNormals(object, positions): sums each triangle's normal into its
// three vertices, then normalises. Triangles come as strips or as a list.
NWII_SSSE3 bool native_compute_normals(CPUContext& ctx) {
    if (!plain_floats(ctx)) return false;
    const uint8_t* obj = span(ctx, ctx.gpr[3], 72);
    if (!obj) return false;
    const uint32_t count = be32(obj + 8);
    if (!count) return done(ctx);
    if (count > 0x20000) return false;
    const size_t bytes = (size_t)count * 12;
    const uint8_t* pos = span(ctx, ctx.gpr[4], bytes + 4);
    uint8_t* out = span(ctx, be32(obj + 16), bytes + 4);
    const uint8_t* rest = span(ctx, be32(obj + 12), bytes);
    const uint32_t elements = be32(obj + 32);
    const uint8_t* element = elements ? span(ctx, be32(obj + 36), (uint64_t)elements * 40) : obj;
    const uint8_t* globals = span(ctx, ctx.gpr[13] - 24168, 4);
    const uint8_t* state = globals ? span(ctx, be32(globals), 108) : nullptr;
    if (!pos || !out || !element || !state) return false;
    // Everything is checked before the first write, so a refusal leaves no trace.
    const bool mirrored = (be32(state + 104) & 0x8000u) != 0;
    const uint32_t flags = be32(obj + 64) | (mirrored ? 8u : 16u);
    const bool seam = (flags & 24u) == 24u;
    if (seam && !rest) return false;

    static thread_local std::vector<float> sums;
    sums.assign((size_t)count * 4, 0.f);
    static thread_local std::vector<float> points;
    points.resize((size_t)count * 4);
    for (uint32_t i = 0; i < count; ++i) _mm_storeu_ps(&points[i * 4], load3(pos + (size_t)i * 12));

    const __m128 flip_x = mirrored ? _mm_setzero_ps() : _mm_setr_ps(-0.f, 0.f, 0.f, 0.f);
    bool valid = true;
    auto triangle = [&](uint32_t a, uint32_t b, uint32_t c, bool negate) NWII_SSSE3 {
        if (a >= count || b >= count || c >= count) { valid = false; return; }
        const __m128 pa = _mm_loadu_ps(&points[a * 4]);
        const __m128 u = _mm_xor_ps(_mm_sub_ps(pa, _mm_loadu_ps(&points[b * 4])), flip_x);
        const __m128 v = _mm_xor_ps(_mm_sub_ps(pa, _mm_loadu_ps(&points[c * 4])), flip_x);
        // u x v
        const __m128 t = _mm_sub_ps(_mm_mul_ps(u, _mm_shuffle_ps(v, v, _MM_SHUFFLE(3, 0, 2, 1))),
                                    _mm_mul_ps(_mm_shuffle_ps(u, u, _MM_SHUFFLE(3, 0, 2, 1)), v));
        __m128 n = _mm_shuffle_ps(t, t, _MM_SHUFFLE(3, 0, 2, 1));
        if (negate) n = _mm_xor_ps(n, _mm_set1_ps(-0.f));
        for (uint32_t i : {a, b, c}) _mm_storeu_ps(&sums[i * 4], _mm_add_ps(_mm_loadu_ps(&sums[i * 4]), n));
    };
    for (uint32_t e = 0; e < elements && valid; ++e, element += 40) {
        if (const uint32_t strips = be32(element + 28)) {
            const uint32_t info = be32(element + 32), size = info & 0x0FFFFFFFu;
            const uint8_t* p = span(ctx, strips, (uint64_t)size + 16);
            if (!p) return false;
            const bool small = (info & 0x80000000u) != 0;
            const uint32_t step = (small ? 6 : 8) - ((info >> 30) & 1) - ((info >> 29) & 1);
            const uint8_t* const end = p + size;
            auto index = [small](const uint8_t* q) { return small ? (uint32_t)q[0] : be16(q); };
            while (p < end) {
                const uint8_t* const stop = p + 3 + (size_t)be16(p + 1) * step;
                p += 3;
                if (stop > end + 16) return false;
                uint32_t a = index(p), b = index(p + step);
                p += 2 * step;
                for (bool odd = false; p < stop; p += step, odd = !odd) {
                    const uint32_t c = index(p);
                    triangle(a, b, c, odd);
                    a = b; b = c;
                }
                while (p < end && *p == 0) ++p;
            }
        } else if (const uint32_t n = be32(element)) {
            const uint8_t* p = span(ctx, be32(element + 8), (uint64_t)n * 16);
            if (!p) return false;
            for (uint32_t i = 0; i < n; ++i, p += 16) triangle(be16(p), be16(p + 2), be16(p + 4), false);
        }
    }
    if (!valid) return false;

    ctx.mmu.write32(ctx.gpr[3] + 64, flags);
    for (uint32_t i = 0; i < count; ++i) {
        float* s = &sums[i * 4];
        if (seam) { const float x = bef(rest + (size_t)i * 12); if (x * x < 6.25e-6f) s[0] = 0.f; }
        const float length = s[0] * s[0] + s[1] * s[1] + s[2] * s[2];
        __m128 n = _mm_loadu_ps(s);
        n = length > 0.f ? _mm_mul_ps(n, _mm_set1_ps(1.f / std::sqrt(length))) : _mm_setzero_ps();
        store3(out + (size_t)i * 12, n);
    }
    return done(ctx);
}

// GC_MATH_SerialSkin(out, in, matrix, count, weights): out[i] += (matrix * in[i]) * weight.
// Each entry is a float whose low half is the vertex number.
NWII_SSSE3 bool native_serial_skin(CPUContext& ctx) {
    if (!plain_floats(ctx)) return false;
    const uint32_t count = ctx.gpr[6];
    if ((int32_t)count <= 0) return done(ctx);
    if (count > 0x100000) return false;
    uint8_t* out = span(ctx, ctx.gpr[3], 16);
    const uint8_t* in = span(ctx, ctx.gpr[4], 16);
    const uint8_t* mtx = span(ctx, ctx.gpr[5], 64);
    const uint8_t* w = span(ctx, ctx.gpr[7], (uint64_t)count * 4);
    if (!out || !in || !mtx || !w) return false;
    const size_t limit = 65535u * 12u + 16u;
    if (room(ctx, out) < limit || room(ctx, in) < limit) return false;
    const __m128 x = load3(mtx), y = load3(mtx + 16), z = load3(mtx + 32), t = load3(mtx + 48);
    for (uint32_t i = 0; i < count; ++i, w += 4) {
        const size_t at = (size_t)be16(w + 2) * 12;
        const __m128 p = load3(in + at);
        __m128 v = _mm_add_ps(_mm_add_ps(_mm_mul_ps(x, _mm_shuffle_ps(p, p, 0x00)), _mm_mul_ps(y, _mm_shuffle_ps(p, p, 0x55))),
                              _mm_add_ps(_mm_mul_ps(z, _mm_shuffle_ps(p, p, 0xAA)), t));
        v = _mm_mul_ps(v, _mm_set1_ps(bef(w)));
        store3(out + at, _mm_add_ps(load3(out + at), v));
    }
    return done(ctx);
}

// MATH_MulMatrixMatrix_Simple(out, a, b): four rows of three, each followed by a
// fourth float that is left alone.
bool native_mul_matrix_simple(CPUContext& ctx) {
    if (!plain_floats(ctx)) return false;
    uint8_t* out = span(ctx, ctx.gpr[3], 64);
    const uint8_t* a = span(ctx, ctx.gpr[4], 64);
    const uint8_t* b = span(ctx, ctx.gpr[5], 64);
    if (!out || !a || !b) return false;
    float A[4][3], B[4][3];
    for (int r = 0; r < 4; ++r)
        for (int c = 0; c < 3; ++c) { A[r][c] = bef(a + r * 16 + c * 4); B[r][c] = bef(b + r * 16 + c * 4); }
    // The game's code stores as it goes. An output overlapping an input would differ.
    if ((out < a + 64 && a < out + 64 && out != a) || (out < b + 64 && b < out + 64)) return false;
    if (out == a) return false;
    for (int r = 0; r < 4; ++r)
        for (int c = 0; c < 3; ++c) {
            float v = r == 3 ? (float)((double)B[0][c] * A[r][0] + B[3][c]) : (float)((double)B[0][c] * A[r][0]);
            v = (float)((double)B[1][c] * A[r][1] + v);
            v = (float)((double)B[2][c] * A[r][2] + v);
            putf(out + r * 16 + c * 4, v);
        }
    return done(ctx);
}

bool native_copy_longs(CPUContext& ctx) {
    const uint32_t n = ctx.gpr[5];
    if (n < 4 || n > 0x4000000u) return false;
    uint8_t* to = span(ctx, ctx.gpr[3], n);
    const uint8_t* from = span(ctx, ctx.gpr[4], n);
    if (!to || !from || (to < from + n && from < to + n)) return false;
    std::memcpy(to, from, n);
    return done(ctx);
}

std::string guest_callers(CPUContext& ctx) {
    std::string text;
    uint32_t frame = ctx.gpr[1];
    for (int i = 0; i < 16 && span(ctx, frame, 8); ++i) {
        const uint32_t next = ctx.mmu.read32(frame);
        if (next <= frame || !span(ctx, next, 8)) break;
        char part[16];
        std::snprintf(part, sizeof(part), " %08X", ctx.mmu.read32(next + 4));
        text += part;
        frame = next;
    }
    return text;
}

// Spider-Rabbid's rockets call SpOb_paf, a function of the street's objects, on
// whatever they touch. The game keeps the first function it found for a call, so
// on another rocket it ran with that rocket's smaller variables, wrote past their
// end, and the game died when it later unloaded the level.
bool native_skip_wrong_object_call(CPUContext& ctx) {
    const uint32_t node = ctx.gpr[3], name = node + 24;
    if (ctx.mmu.read32(name) != 0x53704F62u) return false;  // "SpOb"
    const auto same_name = [&](uint32_t other) {
        for (uint32_t i = 0; i < 64; ++i) {
            const uint8_t c = ctx.mmu.read8(name + i);
            if (c != ctx.mmu.read8(other + i)) return false;
            if (!c) return true;
        }
        return false;
    };
    const uint32_t instance = ctx.mmu.read32(0x80560B10u);  // AI_gpst_CurrentInstanceUltra
    const uint32_t model = instance ? ctx.mmu.read32(instance) : 0;
    const uint32_t lists = model ? ctx.mmu.read32(model + 20) : 0;
    for (uint32_t i = 0; i < lists; ++i) {
        const uint32_t list = ctx.mmu.read32(ctx.mmu.read32(model + 16) + i * 4);
        const uint32_t count = ctx.mmu.read16(list), functions = ctx.mmu.read32(list + 4);
        for (uint32_t k = 0; k < count; ++k)
            if (same_name(ctx.mmu.read32(functions + k * 24 + 8))) return false;
    }
    static int logged = 0;
    if (logged < 20) {
        ++logged;
        std::printf("[Script] Skipped a street object's function on another object (%08X)\n", instance);
    }
    ctx.gpr[3] = node + 24 + ctx.mmu.read32(node + 16) * 8;  // the next step of the script
    return done(ctx);
}

// v23 hung for minutes in one such copy after "Loading...". The size came from
// somewhere upstream; the log line is there to find out where.
bool native_refuse_copy(CPUContext& ctx) {
    if (ctx.gpr[5] <= 0x4000000u) return false;
    static int reports = 0;
    if (reports++ < 20) {
        std::printf("[Copy] refused %08X bytes from %08X to %08X, called from %08X%s\n", ctx.gpr[5],
                    ctx.gpr[4], ctx.gpr[3], ctx.lr, guest_callers(ctx).c_str());
        std::fflush(stdout);
    }
    return done(ctx);
}

bool native_fill_mem(CPUContext& ctx) {
    const uint32_t n = ctx.gpr[5];
    if (n < 32 || n > 0x4000000u) return false;
    uint8_t* to = span(ctx, ctx.gpr[3], n);
    if (!to) return false;
    std::memset(to, (int)(ctx.gpr[4] & 0xFF), n);
    return done(ctx);
}

// The game computes a correctly rounded square root bit by bit.
bool native_sqrt(CPUContext& ctx) {
    const double v = ctx.fpr[1];
    if (!(v >= 0.0) || std::isinf(v)) return false;
    ctx.fpr[1] = std::sqrt(v);
    return done(ctx);
}
// MATH_MakeOGLMatrix(out, in): a scaled matrix keeps its scale in the fourth
// column; the renderer wants it multiplied in.
bool native_make_ogl_matrix(CPUContext& ctx) {
    if (!plain_floats(ctx)) return false;
    uint8_t* const out = span(ctx, ctx.gpr[3], 68);
    const uint8_t* const in = span(ctx, ctx.gpr[4], 68);
    const uint8_t* const one = span(ctx, ctx.gpr[2] - 29908, 4);
    if (!out || !in || !one || (out != in && out < in + 68 && in < out + 68)) return false;
    if (be32(in + 64) & 8) {
        for (int r = 0; r < 3; ++r) {
            const float scale = bef(in + r * 16 + 12);
            for (int c = 0; c < 3; ++c) putf(out + r * 16 + c * 4, bef(in + r * 16 + c * 4) * scale);
            std::memset(out + r * 16 + 12, 0, 4);
        }
        std::memmove(out + 48, in + 48, 12);
        out[67] &= 0xF7;
    } else if (out != in) {
        std::memcpy(out, in, 68);
    }
    std::memcpy(out + 60, one, 4);
    return done(ctx);
}

// MATH_Orthonormalize(matrix), with the game's own steps and rounding.
bool native_orthonormalize(CPUContext& ctx) {
    if (!plain_floats(ctx)) return false;
    uint8_t* const m = span(ctx, ctx.gpr[3], 48);
    const uint8_t* const k = span(ctx, ctx.gpr[2] - 30000, 20);
    if (!m || !k || be32(k) || be32(k + 4)) return false; // compares with 0.0
    const float tiny = bef(k + 8), half = bef(k + 12), three = bef(k + 16);
    float v[3][3];
    for (int r = 0; r < 3; ++r) for (int c = 0; c < 3; ++c) v[r][c] = bef(m + r * 16 + c * 4);
    auto snap = [&](float* a) {
        if (a[0] == 0) a[1] = a[2] = tiny;
        else if (a[1] == 0) a[0] = a[2] = tiny;
        else if (a[2] == 0) a[0] = a[1] = tiny;
    };
    auto unit = [&](float* a) {
        if (a[0] == 0 && a[1] == 0 && a[2] == 0) return;
        const float xx = a[0] * a[0], yy = a[1] * a[1];
        const float sum = (float)((double)(float)((double)a[2] * a[2] + xx) + yy);
        const double root = frsqrte_estimate((double)sum);
        const float square = (float)(root * root), guess = (float)(root * half);
        const float scale = (float)(-((double)square * sum - three)) * guess;
        for (int c = 0; c < 3; ++c) a[c] *= scale;
        snap(a);
    };
    auto cross = [](float* o, const float* a, const float* b) { // b x a, as the game rounds it
        o[0] = (float)((double)b[1] * a[2] - (float)(a[1] * b[2]));
        o[1] = -(float)((double)b[0] * a[2] - (float)(a[0] * b[2]));
        o[2] = -(float)((double)b[1] * a[0] - (float)(a[1] * b[0]));
    };
    for (auto& row : v) snap(row);
    unit(v[0]);
    cross(v[1], v[0], v[2]);
    unit(v[1]);
    cross(v[2], v[1], v[0]);
    unit(v[2]);
    for (int r = 0; r < 3; ++r) for (int c = 0; c < 3; ++c) putf(m + r * 16 + c * 4, v[r][c]);
    return done(ctx);
}

// LIGHT_ComputeVertexColor without lighting: hands the object's own colours over.
bool native_plain_vertex_colors(CPUContext& ctx) {
    const uint32_t count = std::min(ctx.gpr[3], 5000u);
    const uint8_t* const global = span(ctx, ctx.gpr[13] - 24168, 4);
    if (!global || (int32_t)ctx.gpr[3] < 0) return false;
    const uint8_t* const light = span(ctx, be32(global), 964);
    if (!light || (be32(light + 104) & 0x100)) return false;
    const uint32_t work = be32(light + 960), to = work + 65536 - 25528;
    uint8_t* const result = span(ctx, work + 65536 + 14472, 4);
    const uint8_t* const from = span(ctx, work + 8, 20000);
    uint8_t* const out = span(ctx, to, 20000);
    if (!result || !from || !out) return false;
    ctx.mmu.write32(work + 65536 + 14472, to);
    std::memcpy(out, from, count * 4);
    return done(ctx);
}

// The loop of GXI_v_CopyColors_UI: indexed colours, changed by two masks, written
// to the display list being recorded. `b`, when given, supplies the alpha.
bool native_copy_colors(CPUContext& ctx, uint32_t a, uint32_t b, uint32_t set, uint32_t flip,
                        uint32_t list, uint32_t count) {
    if (count > 0x100000) return false;
    const uint8_t* const index = span(ctx, list, count * 2);
    const uint8_t* const A = span(ctx, a, 0x40000);
    const uint8_t* const B = b ? span(ctx, b, 0x40000) : nullptr;
    if (!index || !A || (b && !B)) return false;
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t at = be16(index + i * 2) * 4u;
        uint32_t v = (be32(A + at) | set) ^ flip;
        if (B) v = (v & 0xFFFFFF) | be32(B + at);
        GX_WGPIPE_Write32(std::rotl(v & 0x00FF00FF, 24) | std::rotl(v & 0xFF00FF00, 8));
    }
    return true;
}

} // namespace nwii::runtime
