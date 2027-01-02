#include "runtime/texture_cache_gl.h"
#include "runtime/movie_frame_pacer.h"
#include "runtime/button_art.h"
#include <iostream>
#include <cstring>
#include <cstdlib>
#include <cstdio>
#include <algorithm>
#include <vector>
#include <chrono>
#include <algorithm>

// GX texture decoding, kept bit-exact with Dolphin's TextureDecoder:




namespace nwii::runtime::hle {

using gx::g_state;

// Bink planes change every frame. Keep one GL object per plane address and
// update it in place instead of retaining a new texture for every frame.
struct VideoPlane {
    GLuint texture = 0;
    std::vector<uint8_t> previous;
};
static std::unordered_map<TextureKey, VideoPlane, TextureKeyHash> video_planes;
static std::vector<uint32_t> video_pixels;


// This opt-in diagnostic observes the texture revision associated with each
// window swap. It does not measure monitor scanout or modify playback timing.
struct MovieSwapSample {
    using Clock = std::chrono::steady_clock;
    bool seen = false, initialized = false;
    uint64_t epoch = 0, revision = 0, previous_revision = 0;
    uint64_t swaps = 0, changes = 0, short_intervals = 0, long_intervals = 0, skipped = 0;
    uint32_t numerator = 25, denominator = 1;
    double min_ms = 0, max_ms = 0;
    Clock::time_point report{}, last_change{}, last_seen{};
};
static MovieSwapSample movie_swap;
static bool movie_swap_trace() {
    static const bool enabled = std::getenv("NWII_VIDEO_PRESENT_TIMING") != nullptr;
    return enabled;
}

void finish_movie_video_swap() {
    if (!movie_swap_trace()) return;
    auto& s = movie_swap;
    const auto now = MovieSwapSample::Clock::now();
    if (!s.seen) {
        if (s.initialized && now - s.last_seen > std::chrono::milliseconds(750))
            s = MovieSwapSample{};
        return;
    }
    s.seen = false;
    s.last_seen = now;
    if (!s.initialized || s.previous_revision > s.revision) {
        s.initialized = true;
        s.previous_revision = s.revision;
        s.report = s.last_change = now;
    }
    ++s.swaps;
    if (s.revision != s.previous_revision) {
        const double ms = std::chrono::duration<double, std::milli>(now - s.last_change).count();
        const double expected = 1000.0 * s.denominator / s.numerator;
        if (!s.changes || ms < s.min_ms) s.min_ms = ms;
        if (!s.changes || ms > s.max_ms) s.max_ms = ms;
        ++s.changes;
        if (ms < expected * 0.625) ++s.short_intervals;
        if (ms > expected * 1.625) ++s.long_intervals;
        if (s.revision - s.previous_revision > 1)
            s.skipped += s.revision - s.previous_revision - 1;
        s.previous_revision = s.revision;
        s.last_change = now;
    }
    if (now - s.report >= std::chrono::seconds(3)) {
        std::printf("[Video swaps] swaps=%llu changes=%llu interval=%.1f..%.1fms short=%llu long=%llu unshown=%llu\n",
                    (unsigned long long)s.swaps, (unsigned long long)s.changes, s.min_ms, s.max_ms,
                    (unsigned long long)s.short_intervals, (unsigned long long)s.long_intervals,
                    (unsigned long long)s.skipped);
        s.report = now;
        s.swaps = s.changes = s.short_intervals = s.long_intervals = s.skipped = 0;
        s.min_ms = s.max_ms = 0;
    }
}

bool get_paced_movie_textures(CPUContext& ctx, const gx::TexStage& y,
                              const gx::TexStage& cb, const gx::TexStage& cr,
                              const MovieVideoTiming& timing, std::array<GLuint, 3>& textures) {
    const std::array<const gx::TexStage*, 3> stages{&y, &cb, &cr};
    std::array<const uint8_t*, 3> planes{};
    for (size_t i = 0; i < stages.size(); ++i) {
        uint32_t physical = stages[i]->base_addr & 0x3fffffffu;
        size_t size = MovieFramePacer::plane_sizes[i];
        bool in_ram = (physical < ctx.mmu.mem1.size() && size <= ctx.mmu.mem1.size() - physical) ||
            (physical >= 0x10000000u && physical - 0x10000000u < ctx.mmu.mem2.size() &&
             size <= ctx.mmu.mem2.size() - (physical - 0x10000000u));
        if (!in_ram || !physical) return false;
        planes[i] = ctx.mmu.get_ptr(stages[i]->base_addr);
        if (!planes[i]) return false;
    }

    static MovieFramePacer pacer;
    static MovieVideoTiming previous{UINT64_MAX, 0, 0};
    static std::array<GLuint, 3> objects{};
    static uint64_t uploaded_revision = 0;
    auto now = MovieFramePacer::Clock::now();
    if (previous.epoch != timing.epoch || previous.numerator != timing.numerator ||
        previous.denominator != timing.denominator ||
        (pacer.last_seen() != MovieFramePacer::Time{} &&
         now - pacer.last_seen() > std::chrono::milliseconds(750))) {
        pacer.reset(timing.epoch, timing.numerator, timing.denominator);
        previous = timing;
    }
    pacer.submit(planes);
    pacer.advance(now);
    if (pacer.current().empty()) return false;
    if (uploaded_revision != pacer.revision()) {
        size_t offset = 0;
        for (size_t i = 0; i < objects.size(); ++i) {
            glActiveTexture(GL_TEXTURE0 + (i == 0 ? 0 : i + 2));
            bool create = !objects[i];
            if (create) glGenTextures(1, &objects[i]);
            glBindTexture(GL_TEXTURE_2D, objects[i]);
            int width = i == 0 ? 640 : 320, height = i == 0 ? 448 : 224;
            const uint8_t* data = pacer.current().data() + offset;
            if (create) {
                // One byte per pixel, expanded to RGBA by the texture swizzle.
                glTexImage2D(GL_TEXTURE_2D, 0, GL_R8, width, height, 0, GL_RED, GL_UNSIGNED_BYTE, data);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_R, GL_RED);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_G, GL_RED);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_B, GL_RED);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_A, GL_RED);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
            } else {
                glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, width, height, GL_RED, GL_UNSIGNED_BYTE, data);
            }
            offset += MovieFramePacer::plane_sizes[i];
        }
        uploaded_revision = pacer.revision();
    }
    textures = objects;
    if (movie_swap_trace()) {
        if (movie_swap.epoch != timing.epoch) movie_swap = MovieSwapSample{};
        movie_swap.seen = true;
        movie_swap.epoch = timing.epoch;
        movie_swap.revision = pacer.revision();
        movie_swap.numerator = pacer.numerator();
        movie_swap.denominator = pacer.denominator();
    }
    static const bool trace = std::getenv("NWII_VIDEO_CADENCE") != nullptr;
    if (trace) {
        static auto report = now;
        static uint64_t old_submitted = 0, old_dropped = 0, old_revision = 0;
        if (now - report >= std::chrono::seconds(3)) {
            std::printf("[Paced video] source=%u/%u received=%llu presented=%llu dropped=%llu pending=%zu\n",
                        timing.numerator, timing.denominator,
                        (unsigned long long)(pacer.submitted() - old_submitted),
                        (unsigned long long)(pacer.revision() - old_revision),
                        (unsigned long long)(pacer.dropped() - old_dropped), pacer.pending());
            report = now;
            old_submitted = pacer.submitted();
            old_dropped = pacer.dropped();
            old_revision = pacer.revision();
        }
    }
    return true;
}

TextureCache& TextureCache::get() {
    static TextureCache instance;
    return instance;
}

void TextureCache::begin_frame() {
    ++frame_id;
    frame_cache.clear();
    // Reclaim old textures between frames, when no pending batch can use them.
    // Evict the oldest entries gradually instead of clearing the entire cache.
    if (cache.size() > 1024) {
        std::vector<std::pair<uint64_t, TextureKey>> ages;
        ages.reserve(cache.size());
        for (const auto& entry : cache) ages.emplace_back(entry.second.last_frame, entry.first);
        std::sort(ages.begin(), ages.end(), [](const auto& a, const auto& b) {
            return a.first < b.first;
        });
        for (size_t i = 0; i < ages.size() - 768; ++i) {
            auto it = cache.find(ages[i].second);
            if (it != cache.end()) {
                glDeleteTextures(1, &it->second.texture);
                cache.erase(it);
            }
        }
    }
}

void TextureCache::invalidate_frame_cache() { frame_cache.clear(); }

void TextureCache::clear() {
    frame_cache.clear();
    for (auto& pair : cache) {
        glDeleteTextures(1, &pair.second.texture);
    }
    cache.clear();
    for (auto& entry : video_planes)
        if (entry.second.texture) glDeleteTextures(1, &entry.second.texture);
    video_planes.clear();
    // efb_textures deliberately survive: their GL objects are owned by the
    // renderer's copy path and re-filled every EFB copy.
}

} // namespace nwii::runtime::hle
namespace nwii::runtime { extern CPUContext* g_ctx_ptr; }
namespace nwii::runtime::hle {
// A copy never reaches guest memory here, so the bytes at its address change
// only when the game reuses that memory. Sample them to notice. Without this,
// a movie or texture later loaded there showed the old picture forever.
static uint64_t efb_memory_mark(uint32_t physical, uint32_t bytes) {
    if (!g_ctx_ptr || bytes < 8) return 0;
    auto& mmu = g_ctx_ptr->mmu;
    const uint8_t* base;
    size_t room;
    if (physical < mmu.mem1.size()) {
        base = mmu.mem1.data() + physical; room = mmu.mem1.size() - physical;
    } else if (physical >= 0x10000000u && physical - 0x10000000u < mmu.mem2.size()) {
        base = mmu.mem2.data() + (physical - 0x10000000u); room = mmu.mem2.size() - (physical - 0x10000000u);
    } else {
        return 0;
    }
    const size_t span = std::min<size_t>(bytes, room);
    if (span < 8) return 0;
    uint64_t mark = 14695981039346656037ull;
    constexpr size_t count = 64;
    for (size_t i = 0; i < count; ++i) {
        uint64_t word;
        std::memcpy(&word, base + (span - 8) * i / (count - 1), sizeof(word));
        mark = (mark ^ word) * 1099511628211ull;
    }
    return mark;
}

void TextureCache::register_efb_texture(uint32_t addr, GLuint tex, uint32_t bytes) {
    addr &= 0x3FFFFFFF;
    efb_textures[addr] = {tex, bytes, efb_memory_mark(addr, bytes), true};
}

GLuint TextureCache::efb_storage(uint32_t addr) const {
    auto it = efb_textures.find(addr & 0x3FFFFFFF);
    return it == efb_textures.end() ? 0 : it->second.texture;
}

GLuint TextureCache::find_efb_texture(uint32_t addr) const {
    auto it = efb_textures.find(addr & 0x3FFFFFFF);
    if (it == efb_textures.end() || !it->second.valid) return 0;
    if (efb_memory_mark(it->first, it->second.bytes) != it->second.mark) {
        it->second.valid = false;
        static unsigned notes = 0;
        if (notes < 64 && ++notes)
            std::printf("[EFB copy] address %08X was reused by the game, copy dropped\n", it->first);
        return 0;
    }
    return it->second.texture;
}

// 5/6/4/3-bit channel expansion, matching Dolphin's ConvertNTo8 tables.
static inline uint8_t c5to8(uint32_t v) { return (uint8_t)((v << 3) | (v >> 2)); }
static inline uint8_t c6to8(uint32_t v) { return (uint8_t)((v << 2) | (v >> 4)); }
static inline uint8_t c4to8(uint32_t v) { return (uint8_t)((v << 4) | v); }
static inline uint8_t c3to8(uint32_t v) { return (uint8_t)((v << 5) | (v << 2) | (v >> 1)); }

uint32_t texture_data_size(uint32_t width, uint32_t height, uint32_t format) {
    uint32_t tw, th, bpp;
    switch ((TextureFormat)format) {
        case TextureFormat::I4:     tw = 8; th = 8; bpp = 4;  break;
        case TextureFormat::I8:     tw = 8; th = 4; bpp = 8;  break;
        case TextureFormat::IA4:    tw = 8; th = 4; bpp = 8;  break;
        case TextureFormat::IA8:    tw = 4; th = 4; bpp = 16; break;
        case TextureFormat::RGB565: tw = 4; th = 4; bpp = 16; break;
        case TextureFormat::RGB5A3: tw = 4; th = 4; bpp = 16; break;
        case TextureFormat::RGBA8:  tw = 4; th = 4; bpp = 32; break;
        case TextureFormat::C4:     tw = 8; th = 8; bpp = 4;  break;
        case TextureFormat::C8:     tw = 8; th = 4; bpp = 8;  break;
        case TextureFormat::C14X2:  tw = 4; th = 4; bpp = 16; break;
        case TextureFormat::CMPR:   tw = 8; th = 8; bpp = 4;  break;
        default:                    tw = 4; th = 4; bpp = 16; break;
    }
    uint32_t wt = (width + tw - 1) / tw;
    uint32_t ht = (height + th - 1) / th;
    return wt * ht * tw * th * bpp / 8;
}

GLuint TextureCache::get_texture(CPUContext& ctx, const gx::TexStage& stage, bool linear_i8) {
    // Movie planes are always decoded pictures, never copies of the screen.
    if (GLuint efb = linear_i8 ? 0 : find_efb_texture(stage.base_addr)) {
        static const bool trace_efb = std::getenv("NWII_EFB_TRACE") != nullptr;
        static std::unordered_map<uint64_t, bool> seen;
        uint64_t key = (uint64_t(stage.base_addr) << 32) ^
                       (uint64_t(stage.width) << 16) ^ stage.height ^ (uint64_t(stage.format) << 48);
        if (trace_efb && seen.size() < 4096 && seen.emplace(key, true).second)
            printf("[EFB SAMPLE] addr=%08X size=%ux%u fmt=%u tex=%u\n",
                   stage.base_addr, stage.width, stage.height, stage.format, efb);
        return efb;
    }

    if (linear_i8 && stage.format == 1) {
        const uint64_t size = uint64_t(stage.width) * stage.height;
        const uint32_t phys = stage.base_addr & 0x3FFFFFFF;
        const bool in_ram = (phys < 0x01800000u && size <= 0x01800000ull - phys)
            || (phys >= 0x10000000u && phys < 0x14000000u
                && size <= 0x14000000ull - phys);
        if (size && in_ram) {
            if (const uint8_t* src = ctx.mmu.get_ptr(stage.base_addr)) {
                TextureKey key = {stage.base_addr, stage.width, stage.height,
                                  stage.format, 0, 0, 0, true};
                auto& plane = video_planes[key];
                if (plane.texture && plane.previous.size() == size &&
                    std::memcmp(plane.previous.data(), src, size) == 0)
                    return plane.texture;
                plane.previous.assign(src, src + size);
                // Expand the saved copy so the upload cannot mix samples
                // from two guest frames while the decoder writes the plane.
                video_pixels.resize(size);
                for (size_t i = 0; i < size; ++i)
                    video_pixels[i] = uint32_t(plane.previous[i]) * 0x01010101u;
                if (stage.width == 640 && stage.height == 448 &&
                    std::getenv("NWII_VIDEO_CADENCE")) {
                    using Clock = std::chrono::steady_clock;
                    static auto last = Clock::time_point{};
                    static auto report = Clock::now();
                    static unsigned count = 0, slow = 0, very_slow = 0;
                    static double max_ms = 0;
                    auto now = Clock::now();
                    if (last != Clock::time_point{}) {
                        double ms = std::chrono::duration<double, std::milli>(now - last).count();
                        max_ms = std::max(max_ms, ms);
                        if (ms > 42) ++slow;
                        if (ms > 65) ++very_slow;
                    }
                    last = now;
                    ++count;
                    if (now - report >= std::chrono::seconds(3)) {
                        std::printf("[Video cadence] updates=%u gaps>42ms=%u gaps>65ms=%u max=%.1fms\n",
                                    count, slow, very_slow, max_ms);
                        report = now;
                        count = slow = very_slow = 0;
                        max_ms = 0;
                    }
                }
                if (!plane.texture) {
                    glGenTextures(1, &plane.texture);
                    glBindTexture(GL_TEXTURE_2D, plane.texture);
                    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, stage.width,
                                 stage.height, 0, GL_RGBA, GL_UNSIGNED_BYTE,
                                 video_pixels.data());
                    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
                    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
                } else {
                    glBindTexture(GL_TEXTURE_2D, plane.texture);
                    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, stage.width,
                                    stage.height, GL_RGBA, GL_UNSIGNED_BYTE,
                                    video_pixels.data());
                }
                return plane.texture;
            }
        }
    }
    TextureKey frame_key = {stage.base_addr, stage.width, stage.height,
                            stage.format, stage.tlut_offset, stage.tlut_format, 0, linear_i8};
    auto frame_hit = frame_cache.find(frame_key);
    if (frame_hit != frame_cache.end()) return frame_hit->second;

    uint32_t size = texture_data_size(stage.width, stage.height, stage.format);
    uint64_t hash = 14695981039346656037ull;
    auto hash_bytes = [&](const uint8_t* p, uint32_t length) {
        uint32_t off = 0;
        for (; off + 8 <= length; off += 8) {
            uint64_t word;
            std::memcpy(&word, p + off, sizeof(word));
            hash = (hash ^ word) * 1099511628211ull;
        }
        for (; off < length; ++off) hash = (hash ^ p[off]) * 1099511628211ull;
    };
    uint32_t physical = stage.base_addr & 0x3FFFFFFFu;
    bool in_ram = (physical < ctx.mmu.mem1.size() && size <= ctx.mmu.mem1.size() - physical) ||
        (physical >= 0x10000000u && physical - 0x10000000u < ctx.mmu.mem2.size() &&
         size <= ctx.mmu.mem2.size() - (physical - 0x10000000u));
    const uint8_t* source = in_ram ? ctx.mmu.get_ptr(stage.base_addr) : nullptr;
    if (!source || !size) return 0;
    hash_bytes(source, size);
    const uint64_t texels = hash; // the picture without its palette

    // hash exactly like the texel data (Dolphin XORs a TLUT hash into its

    
    
    uint32_t palette_entries = 0;
    if (stage.format == 8)        
        palette_entries = 16;
    else if (stage.format == 9)   
        palette_entries = 256;
    else if (stage.format == 10)  
        palette_entries = 16384;

    {
        uint32_t tl_bytes = palette_entries * 2;
        uint32_t tl_off = stage.tlut_offset;
        if (tl_off < sizeof(gx::g_state.tlutMem)) {
            uint32_t avail = (uint32_t)sizeof(gx::g_state.tlutMem) - tl_off;
            if (tl_bytes > avail) tl_bytes = avail;
            const uint8_t* tp = gx::g_state.tlutMem + tl_off;
            hash_bytes(tp, tl_bytes);
        }
    }

    TextureKey key = {stage.base_addr, stage.width, stage.height,
                      stage.format, stage.tlut_offset, stage.tlut_format, hash, linear_i8};
    auto it = cache.find(key);
    if (it != cache.end()) {
        it->second.last_frame = frame_id;
        GLuint tex = it->second.texture;
        if (it->second.picture)
            if (GLuint own = button_art::texture(it->second.picture)) tex = own;
        frame_cache[frame_key] = tex;
        return tex;
    }

    Image img = decode_texture(ctx, stage, linear_i8);
    GLuint tex;
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, stage.width, stage.height, 0, GL_RGBA, GL_UNSIGNED_BYTE, img.data);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    static const char* const dump = std::getenv("NWII_TEX_DUMP");
    if (dump) {
        char name[300];
        std::snprintf(name, sizeof(name), "%s/%016llx_%ux%u_%u.rgba", dump, (unsigned long long)texels, stage.width, stage.height, stage.format);
        if (FILE* f = std::fopen(name, "wb")) { std::fwrite(img.data, 4, stage.width * stage.height, f); std::fclose(f); }
    }
    int picture = button_art::identify(texels, stage.width, stage.height);
    if (!picture) picture = button_art::identify_plain((const uint8_t*)img.data, stage.width, stage.height);
    if (picture) button_art::remember(picture, (const uint8_t*)img.data, stage.width, stage.height);
    UnloadImage(img);

    cache[key] = {tex, frame_id, picture};
    if (picture)
        if (GLuint own = button_art::texture(picture)) tex = own;
    frame_cache[frame_key] = tex;
    return tex;
}

Image TextureCache::decode_texture(CPUContext& ctx, const gx::TexStage& stage, bool linear_i8) {
    uint32_t width = stage.width, height = stage.height;
    Image img = GenImageColor(width, height, BLANK);
    Color* pixels = (Color*)img.data;
    uint32_t addr = stage.base_addr;

    switch ((TextureFormat)stage.format) {
        case TextureFormat::I4:     decode_i4(ctx, addr, width, height, pixels); break;
        case TextureFormat::I8:
            if (linear_i8) {
                for (uint32_t y = 0; y < height; ++y)
                    for (uint32_t x = 0; x < width; ++x) {
                        uint8_t v = ctx.mmu.read8(addr + y * width + x);
                        pixels[y * width + x] = {v, v, v, v};
                    }
            } else {
                decode_i8(ctx, addr, width, height, pixels);
            }
            break;
        case TextureFormat::IA4:    decode_ia4(ctx, addr, width, height, pixels); break;
        case TextureFormat::IA8:    decode_ia8(ctx, addr, width, height, pixels); break;
        case TextureFormat::RGB565: decode_rgb565(ctx, addr, width, height, pixels); break;
        case TextureFormat::RGB5A3: decode_rgb5a3(ctx, addr, width, height, pixels); break;
        case TextureFormat::RGBA8:  decode_rgba8(ctx, addr, width, height, pixels); break;
        case TextureFormat::C4:
        case TextureFormat::C8:
        case TextureFormat::C14X2:  decode_paletted(ctx, stage, pixels); break;
        case TextureFormat::CMPR:   decode_cmpr(ctx, addr, width, height, pixels); break;
        default:
            std::cout << "[TextureCache] Unknown texture format: "
                      << (int)stage.format << std::endl;
            for (uint32_t i = 0; i < width * height; i++) pixels[i] = MAGENTA;
            break;
    }

    return img;
}

static uint32_t get_tile_address(uint32_t x, uint32_t y, uint32_t bw, uint32_t bh, uint32_t bpp, uint32_t width) {
    uint32_t tiles_x = (width + bw - 1) / bw;
    uint32_t tx = x / bw;
    uint32_t ty = y / bh;
    uint32_t in_tile_x = x % bw;
    uint32_t in_tile_y = y % bh;

    uint32_t tile_idx = ty * tiles_x + tx;
    uint32_t tile_offset = tile_idx * bw * bh * bpp / 8;
    uint32_t in_tile_offset = (in_tile_y * bw + in_tile_x) * bpp / 8;

    return tile_offset + in_tile_offset;
}

void TextureCache::decode_i4(CPUContext& ctx, uint32_t addr, uint32_t width, uint32_t height, Color* out) {

    for (uint32_t y = 0; y < height; y++) {
        for (uint32_t x = 0; x < width; x+=2) {
            uint32_t offset = get_tile_address(x, y, 8, 8, 4, width);
            uint8_t b = ctx.mmu.read8(addr + offset);
            uint8_t i1 = c4to8(b >> 4);
            uint8_t i2 = c4to8(b & 0x0F);
            out[y * width + x] = {i1, i1, i1, i1};
            if (x+1 < width) out[y * width + x + 1] = {i2, i2, i2, i2};
        }
    }
}

void TextureCache::decode_i8(CPUContext& ctx, uint32_t addr, uint32_t width, uint32_t height, Color* out) {
    
    for (uint32_t y = 0; y < height; y++) {
        for (uint32_t x = 0; x < width; x++) {
            uint32_t offset = get_tile_address(x, y, 8, 4, 8, width);
            uint8_t i = ctx.mmu.read8(addr + offset);
            out[y * width + x] = {i, i, i, i};
        }
    }

}

void TextureCache::decode_ia4(CPUContext& ctx, uint32_t addr, uint32_t width, uint32_t height, Color* out) {
    
    for (uint32_t y = 0; y < height; y++) {
        for (uint32_t x = 0; x < width; x++) {
            uint32_t offset = get_tile_address(x, y, 8, 4, 8, width);
            uint8_t b = ctx.mmu.read8(addr + offset);
            uint8_t a = c4to8(b >> 4);
            uint8_t i = c4to8(b & 0x0F);
            out[y * width + x] = {i, i, i, a};
        }
    }
}

void TextureCache::decode_ia8(CPUContext& ctx, uint32_t addr, uint32_t width, uint32_t height, Color* out) {
    
    for (uint32_t y = 0; y < height; y++) {
        for (uint32_t x = 0; x < width; x++) {
            uint32_t offset = get_tile_address(x, y, 4, 4, 16, width);
            uint8_t a = ctx.mmu.read8(addr + offset);
            uint8_t i = ctx.mmu.read8(addr + offset + 1);
            out[y * width + x] = {i, i, i, a};
        }
    }
}

static inline Color unpack_rgb565(uint16_t c) {
    return { c5to8((c >> 11) & 0x1F), c6to8((c >> 5) & 0x3F), c5to8(c & 0x1F), 255 };
}

static inline Color unpack_rgb5a3(uint16_t c) {
    if (c & 0x8000) { 
        return { c5to8((c >> 10) & 0x1F), c5to8((c >> 5) & 0x1F), c5to8(c & 0x1F), 255 };
    }
    return { c4to8((c >> 8) & 0xF), c4to8((c >> 4) & 0xF), c4to8(c & 0xF),
             c3to8((c >> 12) & 0x7) };
}

void TextureCache::decode_rgb565(CPUContext& ctx, uint32_t addr, uint32_t width, uint32_t height, Color* out) {
    
    for (uint32_t y = 0; y < height; y++) {
        for (uint32_t x = 0; x < width; x++) {
            uint32_t offset = get_tile_address(x, y, 4, 4, 16, width);
            out[y * width + x] = unpack_rgb565(ctx.mmu.read16(addr + offset));
        }
    }
}

void TextureCache::decode_rgb5a3(CPUContext& ctx, uint32_t addr, uint32_t width, uint32_t height, Color* out) {
    
    for (uint32_t y = 0; y < height; y++) {
        for (uint32_t x = 0; x < width; x++) {
            uint32_t offset = get_tile_address(x, y, 4, 4, 16, width);
            out[y * width + x] = unpack_rgb5a3(ctx.mmu.read16(addr + offset));
        }
    }
}

void TextureCache::decode_rgba8(CPUContext& ctx, uint32_t addr, uint32_t width, uint32_t height, Color* out) {
    
    uint32_t tiles_x = (width + 3) / 4;
    for (uint32_t y = 0; y < height; y++) {
        for (uint32_t x = 0; x < width; x++) {
            uint32_t tx = x / 4;
            uint32_t ty = y / 4;
            uint32_t tile_idx = ty * tiles_x + tx;
            uint32_t tile_offset = tile_idx * 64; 

            uint32_t in_tile_x = x % 4;
            uint32_t in_tile_y = y % 4;
            uint32_t in_tile_offset = (in_tile_y * 4 + in_tile_x) * 2;

            uint16_t ar = ctx.mmu.read16(addr + tile_offset + in_tile_offset);
            uint16_t gb = ctx.mmu.read16(addr + tile_offset + 32 + in_tile_offset);

            out[y * width + x] = {
                (uint8_t)(ar & 0xFF),
                (uint8_t)(gb >> 8),
                (uint8_t)(gb & 0xFF),
                (uint8_t)(ar >> 8)
            };
        }
    }
}

void TextureCache::decode_paletted(CPUContext& ctx, const gx::TexStage& stage, Color* out) {

    uint32_t width = stage.width, height = stage.height, addr = stage.base_addr;
    auto lookup = [&](uint32_t index) -> Color {
        uint32_t off = stage.tlut_offset + index * 2;
        if (off + 1 >= sizeof(g_state.tlutMem)) return MAGENTA;
        uint16_t entry = (g_state.tlutMem[off] << 8) | g_state.tlutMem[off + 1];
        switch (stage.tlut_format) {
            case 0: { 
                uint8_t a = entry >> 8, i = entry & 0xFF;
                return {i, i, i, a};
            }
            case 1: return unpack_rgb565(entry);
            default: return unpack_rgb5a3(entry);
        }
    };

    for (uint32_t y = 0; y < height; y++) {
        for (uint32_t x = 0; x < width; x++) {
            uint32_t index;
            switch ((TextureFormat)stage.format) {
                case TextureFormat::C4: {
                    uint32_t offset = get_tile_address(x & ~1u, y, 8, 8, 4, width);
                    uint8_t b = ctx.mmu.read8(addr + offset);
                    index = (x & 1) ? (b & 0x0F) : (b >> 4);
                    break;
                }
                case TextureFormat::C8: {
                    uint32_t offset = get_tile_address(x, y, 8, 4, 8, width);
                    index = ctx.mmu.read8(addr + offset);
                    break;
                }
                default: { 
                    uint32_t offset = get_tile_address(x, y, 4, 4, 16, width);
                    index = ctx.mmu.read16(addr + offset) & 0x3FFF;
                    break;
                }
            }
            out[y * width + x] = lookup(index);
        }
    }
}

// GX CMPR interpolates the two endpoint colors with 5/8 and 3/8 weights.
// This differs from the one-third interpolation used by standard DXT1.
static constexpr uint8_t cmpr_interpolate(uint8_t dominant, uint8_t other) {
    return static_cast<uint8_t>((5 * dominant + 3 * other) >> 3);
}
static_assert(cmpr_interpolate(255, 0) == 159 && cmpr_interpolate(0, 255) == 95);
static_assert(cmpr_interpolate(17, 17) == 17);

void TextureCache::decode_cmpr(CPUContext& ctx, uint32_t addr, uint32_t width, uint32_t height, Color* out) {

    
    uint32_t tiles_x = (width + 7) / 8;
    for (uint32_t y = 0; y < height; y+=8) {
        for (uint32_t x = 0; x < width; x+=8) {
            uint32_t tx = x / 8;
            uint32_t ty = y / 8;
            uint32_t tile_offset = (ty * tiles_x + tx) * 32;

            for (int by = 0; by < 2; by++) {
                for (int bx = 0; bx < 2; bx++) {
                    uint32_t block_offset = tile_offset + (by * 2 + bx) * 8;
                    uint16_t c0 = ctx.mmu.read16(addr + block_offset);
                    uint16_t c1 = ctx.mmu.read16(addr + block_offset + 2);
                    uint32_t indices = ctx.mmu.read32(addr + block_offset + 4);

                    Color pal[4];
                    pal[0] = unpack_rgb565(c0);
                    pal[1] = unpack_rgb565(c1);
                    if (c0 > c1) {
                        pal[2] = { (uint8_t)(cmpr_interpolate(pal[0].r, pal[1].r)), (uint8_t)(cmpr_interpolate(pal[0].g, pal[1].g)), (uint8_t)(cmpr_interpolate(pal[0].b, pal[1].b)), 255 };
                        pal[3] = { (uint8_t)(cmpr_interpolate(pal[1].r, pal[0].r)), (uint8_t)(cmpr_interpolate(pal[1].g, pal[0].g)), (uint8_t)(cmpr_interpolate(pal[1].b, pal[0].b)), 255 };
                    } else {

                        pal[2] = { (uint8_t)((pal[0].r + pal[1].r)/2), (uint8_t)((pal[0].g + pal[1].g)/2), (uint8_t)((pal[0].b + pal[1].b)/2), 255 };
                        pal[3] = { pal[2].r, pal[2].g, pal[2].b, 0 };
                    }

                    for (int py = 0; py < 4; py++) {
                        for (int px = 0; px < 4; px++) {
                            int shift = 30 - 2 * (py * 4 + px); 
                            int idx = (indices >> shift) & 3;
                            uint32_t out_x = x + bx * 4 + px;
                            uint32_t out_y = y + by * 4 + py;
                            if (out_x < width && out_y < height) {
                                out[out_y * width + out_x] = pal[idx];
                            }
                        }
                    }
                }
            }
        }
    }
}

} 
