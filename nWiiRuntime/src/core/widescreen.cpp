#include "runtime/widescreen.h"
#include "runtime/cpu_context.h"
#include <algorithm>
#include <bit>
#include <cmath>

namespace nwii::runtime::widescreen {
namespace {
float read(CPUContext& ctx, uint32_t at) { return std::bit_cast<float>(ctx.mmu.read32(at)); }
void write(CPUContext& ctx, uint32_t at, float v) { ctx.mmu.write32(at, std::bit_cast<uint32_t>(v)); }
bool called_from(const CPUContext& ctx, uint32_t function, uint32_t size) { return ctx.lr - function < size; }
}

bool on_projection(CPUContext& ctx, void (*original)(CPUContext&)) {
    static bool inside = false;
    const bool shared = g_shared >= 0;
    if (inside || (!g_on && !shared)) return false;
    if (shared) { // an unmarked one must not look marked by chance
        const uint32_t v = ctx.mmu.read32(ctx.gpr[3]);
        // ...except the camera's own, which GXI_AfterFX puts back after its effects.
        if ((v & 0xFF) == kMark && ctx.lr != 0x802553B4) ctx.mmu.write32(ctx.gpr[3], v ^ 1);
    }
    // Cameras, full-screen movies and the start-up picture. The game's screen effects set
    // their own projection and have to keep covering everything.
    if (!called_from(ctx, 0x8023C364, 1428) &&  // GXI_SetProjectionMatrix
        !called_from(ctx, 0x8025C280, 2028) &&  // Bink_WII_CommonOneLoop
        !called_from(ctx, 0x8025CA6C, 660) &&   // BINK_GC_bOneLoopTex
        !called_from(ctx, 0x8023AAB0, 808))     // GXI_SplashScreenRender
        return false;
    const uint32_t at = ctx.gpr[3];
    uint32_t row[4];
    for (uint32_t i = 0; i < 4; ++i) row[i] = ctx.mmu.read32(at + i * 4);
    if (shared) ctx.mmu.write32(at, (row[0] & ~0xFFu) | kMark);
    else for (uint32_t i = 0; i < 4; ++i) write(ctx, at + i * 4, read(ctx, at + i * 4) / kWider);
    // Cameras and movies build their matrix anew each time. The start-up picture's is the one
    // that every glow, blur and flash uses for the rest of the session, so it has to come back.
    if (!called_from(ctx, 0x8023AAB0, 808)) return false;
    inside = true;
    original(ctx);
    inside = false;
    for (uint32_t i = 0; i < 4; ++i) ctx.mmu.write32(at + i * 4, row[i]);
    return true;
}

bool on_cull_planes(CPUContext& ctx, void (*original)(CPUContext&)) {
    static bool inside = false;
    // Only for drawing. The scripts ask too (VIEWCulled) and have to get the same answer as ever.
    if (inside || !in_memory() || !called_from(ctx, 0x80081AA4, 2388)) return false; // WOR_Render
    const uint32_t angle_at = ctx.gpr[3] + 12, saved = ctx.mmu.read32(angle_at);
    const float angle = std::bit_cast<float>(saved);
    if (!(angle > 0.f && angle < 3.f)) return false;
    write(ctx, angle_at, 2.f * std::atan(std::tan(angle * 0.5f) * kWider));
    inside = true;
    original(ctx);
    inside = false;
    ctx.mmu.write32(angle_at, saved);
    return true;
}

void on_fade_corner(CPUContext& ctx) {
    if (!in_memory()) return;
    if (!called_from(ctx, 0x80220800, 1064) && // GFX_i_Fade_Render
        !called_from(ctx, 0x80220C70, 2128) && // GFX_i_BorderFade_Render
        !called_from(ctx, 0x8022151C, 1852))   // GFX_i_Diaphragm_Render
        return;
    const float middle = read(ctx, ctx.gpr[3] + 28);
    write(ctx, ctx.gpr[5], middle + (read(ctx, ctx.gpr[5]) - middle) * kWider);
}

void on_text_corner(CPUContext& ctx) {
    if (!in_memory()) return;
    // Four corners, 12 bytes apart, converted one by one; look at all of them before the first.
    const bool sprite = called_from(ctx, 0x80212FB0, 852), frame = called_from(ctx, 0x80213304, 3220);
    if ((!sprite && !frame) || ctx.gpr[sprite ? 27 : 16] != 0) return;
    const uint32_t corners = ctx.gpr[5];
    const float middle = read(ctx, ctx.gpr[3] + 28), offset = (float)(int32_t)ctx.mmu.read32(ctx.gpr[3] + 60);
    float left = 1e9f, right = -1e9f;
    for (uint32_t i = 0; i < 4; ++i) {
        const float x = read(ctx, corners + i * 12) + offset;
        left = std::min(left, x);
        right = std::max(right, x);
    }
    // Only a panel that covers the whole 4:3 width grows with the picture.
    if (!(middle > 0.f && left <= 1.f && right >= middle * 2.f - 1.f)) return;
    for (uint32_t i = 0; i < 4; ++i) {
        const uint32_t at = corners + i * 12;
        write(ctx, at, middle + (read(ctx, at) + offset - middle) * kWider - offset);
    }
}
}
