#include "runtime/button_art.h"
#include "runtime/texture_cache_gl.h"
#include "input/active_device.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <map>
#include <tuple>
#include <vector>
#include "button_art_data.inc"

namespace nwii::runtime::button_art {
std::atomic<int> g_style{kUsual};
std::atomic<int> g_prompt[4]{};
namespace {
// Order of the pictures in the packed data.
enum Role { A, B, X, Y, LB, RB, LT, LS, RS, DPad, Plus, Minus, One, Two, Circle };
enum Picture { kNone, kGlossySheet, kFlatSheet, kPair, kPhotoPair, kRemote, kNoteRemote, kNoteNunchuk,  kPanel1, kPanel2, kPanel3, kPanel4, kBigRemote,
               kPlate1, kPlate2, kPlate3, kPlate4,
               kFluteIdle, kFluteLit, kFluteWrong, kFluteRight };

struct Known { uint64_t texels; uint32_t size; int picture; };
constexpr Known kKnown[] = {
    {0x826b88375cb487d0ull, 256, kGlossySheet}, {0x84f57b6434f98d7full, 256, kFlatSheet},
    {0xc07eeba3d92cd3ceull, 256, kPair}, {0xade8c232b9cd1ce0ull, 512, kPhotoPair},
    {0x307ff6480abf38e4ull, 128, kRemote}, {0xd37b2d289beaf25cull, 256, kBigRemote},
    {0xab6af3cacb682651ull, 128, kNoteRemote}, {0x732103a9bf2430b7ull, 128, kNoteNunchuk},
    {0xad64d8bae84accc8ull, 128, kPanel1}, {0x5afff4d8a66cc673ull, 128, kPanel2},
    {0x6450ba31c49ee993ull, 128, kPanel3}, {0xa28c8b1a63331715ull, 128, kPanel4},
    {0x403f015437175f9bull, 64, kPlate1}, {0x3d59f9c3f88b69f8ull, 128, kPlate2},
    {0xc1abcef42888d916ull, 128, kPlate3}, {0x25d0f6dd102df04eull, 128, kPlate4},
    {0x9a4776012e86c9b5ull, 64, kFluteIdle},
};

const std::vector<uint8_t>& indices() { // unpack once (LZ4 block)
    static const std::vector<uint8_t> out = [] {
        std::vector<uint8_t> o;
        o.reserve(size_t(kArtSize) * kArtSize * kArtRoles * kArtDevices);
        const uint8_t *p = kArtPacked, *end = p + sizeof(kArtPacked);
        while (p < end) {
            const uint8_t token = *p++;
            size_t n = token >> 4;
            if (n == 15) for (uint8_t b = 255; b == 255 && p < end;) n += (b = *p++);
            n = std::min(n, size_t(end - p));
            o.insert(o.end(), p, p + n);
            p += n;
            if (end - p < 2) break;
            const size_t back = p[0] | (p[1] << 8);
            p += 2;
            n = (token & 15) + 4;
            if ((token & 15) == 15) for (uint8_t b = 255; b == 255 && p < end;) n += (b = *p++);
            if (!back || back > o.size()) break;
            for (size_t from = o.size() - back; n--; ++from) o.push_back(o[from]);
        }
        o.resize(size_t(kArtSize) * kArtSize * kArtRoles * kArtDevices);
        return o;
    }();
    return out;
}

struct Canvas {
    uint32_t size;
    std::vector<uint8_t> px;
    explicit Canvas(uint32_t s) : size(s), px(size_t(s) * s * 4) {}
    // Draw a picture inside a box, keeping its shape. Averages the pixels it
    // covers, so small copies stay smooth.
    void put(int device, int role, float x0, float y0, float x1, float y1) {
        const uint8_t* art = indices().data() + size_t(device * kArtRoles + role) * kArtSize * kArtSize;
        const float side = std::min(x1 - x0, y1 - y0), left = (x0 + x1 - side) / 2, top = (y0 + y1 - side) / 2;
        const float step = kArtSize / side;
        for (int y = std::max(0, (int)top); y < std::min<float>((float)size, top + side); ++y)
            for (int x = std::max(0, (int)left); x < std::min<float>((float)size, left + side); ++x) {
                constexpr int N = 4;
                float sum[4] = {};
                for (int j = 0; j < N; ++j)
                    for (int i = 0; i < N; ++i) {
                        const int u = (int)((x + (i + .5f) / N - left) * step), v = (int)((y + (j + .5f) / N - top) * step);
                        if (u < 0 || v < 0 || u >= (int)kArtSize || v >= (int)kArtSize) continue;
                        const uint8_t* c = kArtPalette + 4 * art[v * kArtSize + u];
                        for (int k = 0; k < 3; ++k) sum[k] += c[k] * c[3] / 255.f;
                        sum[3] += c[3];
                    }
                const float a = sum[3] / (N * N * 255.f);
                if (a <= 0) continue;
                uint8_t* d = &px[(size_t(y) * size + x) * 4];
                const float under = d[3] / 255.f * (1 - a), all = a + under;
                for (int k = 0; k < 3; ++k) d[k] = (uint8_t)std::clamp((sum[k] / (N * N) + d[k] * under) / all + .5f, 0.f, 255.f);
                d[3] = (uint8_t)std::clamp(all * 255.f + .5f, 0.f, 255.f);
            }
    }
    void flip() { // the game stores its pictures bottom row first
        for (uint32_t y = 0; y < size / 2; ++y)
            std::swap_ranges(px.begin() + size_t(y) * size * 4, px.begin() + size_t(y + 1) * size * 4, px.begin() + size_t(size - 1 - y) * size * 4);
    }
    void mirror() {
        for (uint32_t y = 0; y < size; ++y)
            for (uint32_t x = 0; x < size / 2; ++x)
                std::swap_ranges(&px[(size_t(y) * size + x) * 4], &px[(size_t(y) * size + x) * 4] + 4, &px[(size_t(y) * size + size - 1 - x) * 4]);
    }
    // Smoothly enlarge a picture over the whole canvas.
    void stretch(const std::vector<uint8_t>& from, uint32_t side) {
        const float scale = (float)side / size, last = side - 1.001f;
        for (uint32_t y = 0; y < size; ++y)
            for (uint32_t x = 0; x < size; ++x) {
                const float u = std::clamp((x + .5f) * scale - .5f, 0.f, last), v = std::clamp((y + .5f) * scale - .5f, 0.f, last);
                const int i = (int)u, j = (int)v; const float fx = u - i, fy = v - j;
                for (int k = 0; k < 4; ++k) {
                    auto at = [&](int a, int b) { return (float)from[(size_t(b) * side + a) * 4 + k]; };
                    px[(size_t(y) * size + x) * 4 + k] = (uint8_t)((at(i, j) * (1 - fx) + at(i + 1, j) * fx) * (1 - fy) + (at(i, j + 1) * (1 - fx) + at(i + 1, j + 1) * fx) * fy + .5f);
                }
            }
    }
    // Two arrows chasing each other round a circle, turned by `turn` radians.
    void arrows(float cx, float cy, float radius, float half, float outline, float turn) {
        constexpr float kPi = 3.14159265f, kTail = 1.45f, kHead = .62f; // radians
        // How far outside an arrow a point is; inside is negative.
        auto outside = [&](float x, float y) {
            const float r = std::hypot(x - cx, y - cy);
            const float a = std::remainder(std::atan2(y - cy, x - cx) - turn, kPi) + kPi / 2; // 0 to pi, one arrow
            const float off = std::abs(r - radius);
            const float shaft = std::max({off - half, (.35f - a) * radius, (a - kTail) * radius});
            const float head = std::max(off - 2.3f * half * (kTail + kHead - a) / kHead, (kTail - a) * radius);
            return std::min(shaft, head);
        };
        const float reach = radius + 2.3f * half + outline + 1;
        for (int y = std::max(0, (int)(cy - reach)); y < std::min((int)size, (int)(cy + reach)); ++y)
            for (int x = std::max(0, (int)(cx - reach)); x < std::min((int)size, (int)(cx + reach)); ++x) {
                if (std::hypot(x - cx, y - cy) < radius - 2.3f * half - outline - 1) continue;
                const float d = outside(x + .5f, y + .5f);
                const float ink = std::clamp(outline + .5f - d, 0.f, 1.f), white = std::clamp(.5f - d, 0.f, 1.f);
                if (ink <= 0) continue;
                uint8_t* c = &px[(size_t(y) * size + x) * 4];
                for (int k = 0; k < 3; ++k) c[k] = (uint8_t)((c[k] * (1 - ink)) * (1 - white) + 255 * white + .5f);
                c[3] = std::max(c[3], (uint8_t)(ink * 255));
            }
    }
};

// A button's place on a sheet, as the game's own font table gives it.
struct Cell { float u0, v0, u1, v1; int role; };
// The free places hold what the instructions need: k shakes the remote, R the
// Nunchuk, c is the right shoulder, b the right stick.
constexpr Cell kGlossy[] = {
    {.016f, .008f, .535f, .523f, A}, {.273f, .719f, .414f, .863f, RS}, {.137f, .719f, .277f, .863f, RB},
    {.273f, .859f, .414f, 1.f, One}, {0.f, .719f, .141f, .863f, Plus}, {.004f, .547f, .203f, .711f, LT},
    {.203f, .543f, .336f, .719f, B}, {0.f, .859f, .141f, 1.f, Y}, {.410f, .871f, .578f, .996f, LB},
    {.410f, .719f, .551f, .863f, X}, {.332f, .566f, .477f, .711f, DPad}, {.785f, .039f, .949f, .199f, LS},
    {.137f, .859f, .277f, 1.f, A}, // small copies
    {.754f, .332f, .859f, .441f, RS}, {.652f, .332f, .758f, .441f, RB}, {.754f, .438f, .859f, .547f, One},
    {.551f, .332f, .656f, .441f, Plus}, {.555f, .215f, .707f, .336f, LT}, {.703f, .207f, .805f, .336f, B},
    {.555f, .094f, .676f, .215f, LS}, {.855f, .332f, .961f, .441f, X}, {.809f, .223f, .918f, .332f, DPad}};
constexpr Cell kFlat[] = {
    {.527f, .020f, .973f, .480f, A}, {.012f, .512f, .242f, .738f, RS}, {.012f, .262f, .242f, .488f, RB},
    {.262f, .512f, .492f, .738f, One}, {.512f, .512f, .742f, .738f, Plus}, {.008f, .008f, .309f, .254f, LT},
    {.543f, .758f, .711f, .992f, B}, {.762f, .512f, .992f, .738f, Y}, {.258f, .789f, .496f, .969f, LB},
    {.258f, .262f, .488f, .488f, X}, {.758f, .758f, .992f, .992f, DPad}, {.012f, .766f, .238f, .988f, LS}};

struct Original { std::vector<uint8_t> px; uint32_t size = 0; };
std::map<int, Original> originals;

// The rhythm game's score panel: keep it, but show the two buttons to press
// where the Nunchuk and the remote were.
void panel(Canvas& out, int picture, int device, int left, int right) {
    const auto it = originals.find(picture);
    if (it == originals.end() || it->second.size != 128) return;
    std::vector<uint8_t> px = it->second.px;
    const int boxes[2][4] = {{13, 68, 55, 116}, {76, 68, 119, 117}};
    for (const auto& b : boxes) {
        // The plate's colour is the brightest common one in the box.
        std::map<uint32_t, int> seen;
        for (int y = b[1]; y < b[3]; ++y)
            for (int x = b[0]; x < b[2]; ++x) {
                const uint8_t* c = &px[(y * 128 + x) * 4];
                if (c[3] > 200) ++seen[(uint32_t)(c[0] << 16 | c[1] << 8 | c[2])];
            }
        uint32_t plate = 0; int best = -1;
        for (const auto& [colour, count] : seen) {
            const int light = (int)((colour >> 16) + (colour >> 8 & 255) + (colour & 255));
            if (count >= 60 && light > best) { best = light; plate = colour; }
        }
        if (best < 0) continue;
        for (int y = b[1]; y < b[3]; ++y)
            for (int x = b[0]; x < b[2]; ++x) {
                uint8_t* c = &px[(y * 128 + x) * 4];
                c[0] = (uint8_t)(plate >> 16); c[1] = (uint8_t)(plate >> 8); c[2] = (uint8_t)plate; c[3] = 255;
            }
    }
    out.stretch(px, 128);
    const float m = out.size / 128.f;
    out.flip();
    out.put(device, left, 13 * m, (128 - 114) * m, 55 * m, (128 - 70) * m);
    out.put(device, right, 77 * m, (128 - 115) * m, 118 * m, (128 - 70) * m);
    out.flip();
}

// The plate that takes the score panel's place in the rhythm game's special
// sections. The game shows a remote and a Nunchuk moving in front of it.
void plate(Canvas& out, const Original& original, int device, int frame) {
    out.stretch(original.px, original.size);
    out.mirror(); // this one is stored top row first and seen from behind
    const float s = (float)out.size, turn = 2 * 3.14159265f * (frame % kFrames) / kFrames;
    auto put = [&](int role, float x, float y, float side) { out.put(device, role, (x - side / 2) * s, (y - side / 2) * s, (x + side / 2) * s, (y + side / 2) * s); };
    if (frame / kFrames == kTwirl) {
        out.arrows(.48f * s, .53f * s, .315f * s, .035f * s, .022f * s, turn);
        // The stick goes round; the keyboard's key is held down.
        const float sway = device ? .045f : 0.f;
        put(RS, .48f + sway * std::cos(turn), .53f + sway * std::sin(turn), .42f);
    } else if (frame / kFrames == kRock) {
        put(LS, .48f, .53f + .13f * std::sin(turn), .46f);
    } else if (frame / kFrames == kJump) {
        put(X, .48f, .46f + .1f * std::cos(turn), .46f); // hops
    } else {
        // Up and down, both at once or one after the other.
        const float y = .13f * std::sin(turn), other = frame / kFrames == kShakeTurns ? -y : y;
        put(device ? LB : Y, .29f, .53f + other, .42f);
        put(device ? RB : X, .68f, .53f + y, .42f);
    }
    out.mirror();
}

// Snake Charmer: three round badges, the ring and face in the colour of the state.
void flute(Canvas& out, int device, int picture) {
    constexpr uint8_t kRing[4][3] = {{70, 74, 90}, {0, 185, 233}, {230, 20, 20}, {0, 215, 40}};
    constexpr uint8_t kFace[4][3] = {{38, 40, 52}, {225, 248, 255}, {255, 205, 200}, {215, 255, 215}};
    const int state = picture - kFluteIdle;
    const float s = (float)out.size;
    const struct { int role; float x, y; } cells[] = {{A, .25f, .25f}, {device ? X : One, .75f, .25f}, {Circle, .25f, .75f}};
    for (const auto& c : cells) {
        for (int y = 0; y < (int)out.size / 2; ++y)
            for (int x = 0; x < (int)out.size / 2; ++x) {
                const int px = (int)((c.x - .25f) * s) + x, py = (int)((c.y - .25f) * s) + y;
                const float r = std::hypot((px + .5f) / s - c.x, (py + .5f) / s - c.y);
                const float t = std::clamp((r - .19f) * s, 0.f, 1.f);
                uint8_t* d = &out.px[(size_t(py) * out.size + px) * 4];
                for (int k = 0; k < 3; ++k) d[k] = (uint8_t)(kFace[state][k] * (1 - t) + kRing[state][k] * t);
                d[3] = 255;
            }
        const float half = state ? .165f : .14f;
        out.put(device, c.role, (c.x - half) * s, (c.y - half) * s, (c.x + half) * s, (c.y + half) * s);
    }
    if (!state) // buttons that are not wanted now are dim
        for (size_t i = 0; i < out.px.size(); ++i) if (i % 4 != 3) out.px[i] = (uint8_t)(out.px[i] * .55f);
    out.flip();
}
} // namespace

int identify_plain(const uint8_t* rgba, uint32_t width, uint32_t height) {
    if (width != 16 || height != 16) return kNone;
    for (int i = 4; i < 16 * 16 * 4; ++i) if (rgba[i] != rgba[i - 4]) return kNone;
    const struct { int r, g, b, picture; } colours[] = {{0, 0xb9, 0xe9, kFluteLit}, {0xff, 0, 0, kFluteWrong}, {0, 0xe5, 0, kFluteRight}};
    for (const auto& c : colours) // the console keeps 5 or 6 bits of each
        if (std::abs(rgba[0] - c.r) <= 8 && std::abs(rgba[1] - c.g) <= 8 && std::abs(rgba[2] - c.b) <= 8) return c.picture;
    return kNone;
}

int identify(uint64_t texels, uint32_t width, uint32_t height) {
    for (const auto& k : kKnown)
        if (k.texels == texels && k.size == width && k.size == height) return k.picture;
    return kNone;
}

void remember(int picture, const uint8_t* rgba, uint32_t width, uint32_t height) {
    if ((picture < kPanel1 || picture > kPanel4) && (picture < kPlate1 || picture > kPlate4)) return;
    auto& o = originals[picture];
    o.px.assign(rgba, rgba + size_t(width) * height * 4);
    o.size = width;
}

const uint8_t* draw(int picture, int device, int style, uint32_t& size, int frame) {
    static std::map<std::tuple<int, int, int, int>, Canvas> made;
    device = std::clamp(device, 0, (int)kArtDevices - 1);
    const auto key = std::make_tuple(picture, device, style, frame);
    if (auto it = made.find(key); it != made.end()) { size = it->second.size; return it->second.px.data(); }
    // The keyboard has no shoulder buttons: its shake keys play the rhythm game.
    const bool shoulders = style == kRhythm && device != 0;
    const int remote = shoulders ? RB : X, nunchuk = shoulders ? LB : Y;
    auto role = [&](int r) {
        if (style == kFlute && r == RS) return (int)Circle; // the 2 Button
        return r;
    };
    const bool sheet = picture == kGlossySheet || picture == kFlatSheet || picture == kPair || picture == kPhotoPair;
    Canvas c(picture == kPhotoPair || picture >= kFluteIdle || sheet || (picture >= kPanel1 && picture <= kPanel4) ? 512 : 256);
    const float s = (float)c.size;
    auto cells = [&](const Cell* list, size_t n) {
        for (size_t i = 0; i < n; ++i) {
            const Cell& k = list[i];
            c.put(device, role(k.role), k.u0 * s + 1, (1 - k.v1) * s + 1, k.u1 * s - 1, (1 - k.v0) * s - 1);
        }
        c.flip();
    };
    switch (picture) {
    case kGlossySheet: cells(kGlossy, std::size(kGlossy)); break;
    case kFlatSheet: cells(kFlat, std::size(kFlat)); break;
    case kPair: { const Cell k[] = {{.523f, .086f, 1.f, .926f, nunchuk}, {0.f, .008f, .539f, .996f, remote}}; cells(k, 2); break; }
    case kPhotoPair: { const Cell k[] = {{.154f, .158f, .414f, .898f, nunchuk}, {.516f, .037f, .809f, .979f, remote}}; cells(k, 2); break; }
    case kRemote: case kBigRemote: c.put(device, remote, 0, 0, s, s); c.flip(); break;
    case kNoteRemote: c.put(device, remote, 0, 0, s, s); c.flip(); break;
    case kNoteNunchuk: c.put(device, nunchuk, 0, 0, s, s); c.flip(); break;
    case kPlate1: case kPlate2: case kPlate3: case kPlate4: {
        const auto it = originals.find(picture);
        if ((style != kRhythm && style != kBull) || it == originals.end()) return nullptr;
        plate(c, it->second, device, frame);
        break;
    }
    case kFluteIdle: case kFluteLit: case kFluteWrong: case kFluteRight:
        if (style != kFlute) return nullptr;
        flute(c, device, picture);
        break;
    default:
        if (picture < kPanel1 || !originals.count(picture)) return nullptr;
        panel(c, picture, device, nunchuk, remote);
    }
    size = c.size;
    return made.emplace(key, std::move(c)).first->second.px.data();
}

static std::atomic<int64_t> plate_at{-1000000};
static int64_t milliseconds() { return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
bool plate_shown() { return milliseconds() - plate_at.load() < 500; }

static std::map<GLuint, int> scales;
int scale(unsigned texture) {
    if (scales.empty()) return 1;
    const auto it = scales.find(texture);
    return it == scales.end() ? 1 : it->second;
}

unsigned texture(int picture) {
    static std::map<std::tuple<int, int, int, int>, GLuint> textures;
    const int device = (int)input::g_device.load(), style = g_style.load();
    int frame = 0;
    if (picture >= kPlate1 && picture <= kPlate4 && (style == kRhythm || style == kBull)) {
        plate_at.store(milliseconds());
        // One round takes 0.7 seconds, an easy speed to copy.
        const auto ms = milliseconds();
        frame = g_prompt[picture - kPlate1].load() * kFrames + (int)(ms % 696 / (696 / kFrames));
    }
    const auto key = std::make_tuple(picture, device, style, frame);
    if (auto it = textures.find(key); it != textures.end()) return it->second;
    uint32_t size = 0;
    const uint8_t* px = draw(picture, device, style, size, frame);
    GLuint tex = 0;
    if (px) {
        uint32_t own = picture > kFluteIdle ? 16 : size;
        for (const auto& k : kKnown) if (k.picture == picture) own = k.size;
        glGenTextures(1, &tex);
        glBindTexture(GL_TEXTURE_2D, tex);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, size, size, 0, GL_RGBA, GL_UNSIGNED_BYTE, px);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        scales[tex] = (int)(size / own);
    }
    return textures[key] = tex;
}
} // namespace nwii::runtime::button_art
