#pragma once

#include <glad/glad.h>
#include "runtime/cpu_context.h"
#include "runtime/gx_state.h"
#include "runtime/movie_audio.h"

#include <unordered_map>
#include <array>
#include <cstdint>
#include <cstdlib>

struct Color {
    uint8_t r, g, b, a;
};

struct Image {
    void *data;
    int width;
    int height;
    int mipmaps;
    int format;
};

inline Image GenImageColor(int width, int height, Color color) {
    Image img;
    img.width = width;
    img.height = height;
    img.data = malloc(width * height * sizeof(Color));
    for (int i=0; i<width*height; i++) ((Color*)img.data)[i] = color;
    return img;
}
inline void UnloadImage(Image img) { free(img.data); }

#define BLANK Color{0,0,0,0}
#define MAGENTA Color{255,0,255,255}

namespace nwii::runtime::hle {

enum class TextureFormat {
    I4 = 0, I8 = 1, IA4 = 2, IA8 = 3, RGB565 = 4, RGB5A3 = 5,
    RGBA8 = 6, C4 = 8, C8 = 9, C14X2 = 10, CMPR = 14
};

struct TextureKey {
    uint32_t addr;
    uint32_t width;
    uint32_t height;
    uint32_t format;
    uint32_t tlut_offset;
    uint32_t tlut_format;
    uint64_t data_hash;
    bool linear_i8;

    bool operator==(const TextureKey& other) const {
        return addr == other.addr && width == other.width &&
               height == other.height && format == other.format &&
               tlut_offset == other.tlut_offset &&
               tlut_format == other.tlut_format &&
               data_hash == other.data_hash && linear_i8 == other.linear_i8;
    }
};

struct TextureKeyHash {
    std::size_t operator()(const TextureKey& k) const {
        std::size_t h = k.addr;
        h = h * 31 + k.width;
        h = h * 31 + k.height;
        h = h * 31 + k.format;
        h = h * 31 + k.tlut_offset;
        h = h * 31 + k.tlut_format;
        h = h * 31 + k.data_hash;
        h = h * 31 + k.linear_i8;
        return h;
    }
};

class TextureCache {
public:
    static TextureCache& get();

    GLuint get_texture(CPUContext& ctx, const gx::TexStage& stage, bool linear_i8 = false);

    // EFB copy-to-texture: the renderer registers the GL texture holding an
    // EFB copy under the guest RAM address the game targeted; a texture stage
    // whose base_addr matches samples that copy directly (guest RAM was never
    // written, decoding it would show garbage).
    // Once the game writes new data there, the copy no longer applies.
    void register_efb_texture(uint32_t addr, GLuint tex, uint32_t bytes = 0);
    GLuint find_efb_texture(uint32_t addr) const;
    // The GL object kept for copies to this address, whether or not the last
    // copy still applies.
    GLuint efb_storage(uint32_t addr) const;

    // Begin a rendered frame and discard its per-frame texture lookups.
    void begin_frame();
    void invalidate_frame_cache();
    void clear();

private:
    TextureCache() = default;

    struct CacheEntry { GLuint texture; uint64_t last_frame; int picture = 0; };
    uint64_t frame_id = 0;
    std::unordered_map<TextureKey, CacheEntry, TextureKeyHash> cache;
    std::unordered_map<TextureKey, GLuint, TextureKeyHash> frame_cache;
    struct EfbCopy { GLuint texture; uint32_t bytes; uint64_t mark; bool valid; };
    mutable std::unordered_map<uint32_t, EfbCopy> efb_textures;

    Image decode_texture(CPUContext& ctx, const gx::TexStage& stage, bool linear_i8);

    void decode_i4(CPUContext& ctx, uint32_t addr, uint32_t width, uint32_t height, Color* out);
    void decode_i8(CPUContext& ctx, uint32_t addr, uint32_t width, uint32_t height, Color* out);
    void decode_ia4(CPUContext& ctx, uint32_t addr, uint32_t width, uint32_t height, Color* out);
    void decode_ia8(CPUContext& ctx, uint32_t addr, uint32_t width, uint32_t height, Color* out);
    void decode_rgb565(CPUContext& ctx, uint32_t addr, uint32_t width, uint32_t height, Color* out);
    void decode_rgb5a3(CPUContext& ctx, uint32_t addr, uint32_t width, uint32_t height, Color* out);
    void decode_rgba8(CPUContext& ctx, uint32_t addr, uint32_t width, uint32_t height, Color* out);
    void decode_cmpr(CPUContext& ctx, uint32_t addr, uint32_t width, uint32_t height, Color* out);
    void decode_paletted(CPUContext& ctx, const gx::TexStage& stage, Color* out);
};

// Upload the currently paced Y, Cb and Cr planes. Returns false on invalid RAM.
bool get_paced_movie_textures(CPUContext& ctx, const gx::TexStage& y,
                              const gx::TexStage& cb, const gx::TexStage& cr,
                              const MovieVideoTiming& timing, std::array<GLuint, 3>& textures);

// Optional timing of distinct movie textures at window swaps.
void finish_movie_video_swap();

uint32_t texture_data_size(uint32_t width, uint32_t height, uint32_t format);

} 
