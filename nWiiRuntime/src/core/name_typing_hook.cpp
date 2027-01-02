#include "runtime/name_typing.h"
#include "runtime/lockstep.h"
#include "runtime/cpu_context.h"

// Apart from name_typing.cpp because RabbidsJoin uses that file and has no game memory.
namespace nwii::runtime::name_typing {
namespace {
// First character of a text slot, as STR_i_GetChar reads it.
int char_at(CPUContext& ctx, uint32_t texts, uint32_t slot) {
    if (slot >= ctx.mmu.read8(texts + 12)) return 0;
    const uint32_t glyphs = ctx.mmu.read32(texts + 28), entry = ctx.mmu.read32(texts + 32) + slot * 48;
    if (!glyphs || !ctx.mmu.read16(entry + 6)) return 0;
    return ctx.mmu.read32(glyphs + ctx.mmu.read16(entry + 4) * 24) & 0xFF;
}

bool is_keyboard(CPUContext& ctx, uint32_t object, uint32_t first) {
    if (!object || !(ctx.mmu.read32(object) & 0x4000)) return false;
    const uint32_t texts = ctx.mmu.read32(ctx.mmu.read32(ctx.mmu.read32(object + 20)));
    if (!texts || ctx.mmu.read32(ctx.mmu.read32(texts)) != 10) return false;
    for (int i = 0; i < 10; ++i) if (char_at(ctx, texts, first + i) != '0' + i) return false;
    for (int i = 0; i < 26; ++i) if ((char_at(ctx, texts, first + 10 + i) | 0x20) != 'a' + i) return false;
    return true;
}
}

bool on_hover(CPUContext& ctx) {
    const int slot = (int)ctx.gpr[4];
    // The script asks about every key in order, once per frame.
    if (!lockstep::on() && is_keyboard(ctx, ctx.gpr[3], slot)) keyboard_seen(slot);
    const int on = answer(slot);
    if (on < 0) return false;
    ctx.gpr[3] = on;
    ctx.pc = ctx.lr;
    return true;
}
}
