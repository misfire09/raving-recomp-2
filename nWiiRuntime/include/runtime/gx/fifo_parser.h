#pragma once
#include <vector>
#include <cstdint>
#include "runtime/gx_command.h"
#include "runtime/gx_state.h"

namespace nwii::runtime::gx {

void ApplyBPRegister(uint8_t reg, uint32_t val);

// Drain profiling counters (defined in fifo_parser.cpp, reported by gx.cpp).
extern uint64_t g_prof_draws, g_prof_draw_bytes, g_prof_dl_calls,
    g_prof_dl_bytes, g_prof_cmds, g_prof_unknown, g_prof_dl_us, g_prof_snap_us, g_prof_dl_loadindx, g_prof_dl_hits;


struct DrawState {
    VATSlot vat;
    uint32_t arrayBase[16];
    uint32_t arrayStride[16];
    uint8_t defPosMtxIdx;
    uint8_t defTexMtxIdx[8];
    bool need_normal;   // lighting enabled at snapshot time
    // Position/normal matrix captured at parse time for this draw. GX skins by
    // swapping the matrix in a slot between draws; the renderer applies loads
    // late, so a live lookup gives the wrong (last-written) matrix. Snapshot
    // makes the transform use the matrix that was current for THIS draw.
    bool have_mtx;
    float pos_mtx[12];
    float nrm_mtx[9];
    // Skinned draws pick a matrix per vertex, so one matrix is not enough --
    // the whole bank has to be frozen at this draw's stream position.
    bool have_bank;
    float pos_bank[256];   // 64 slots of 3x4
    float nrm_bank[96];    // 32 slots of 3x3
};
class FifoParser {
public:


    static void Parse(std::vector<uint8_t>& fifo, std::vector<GXCommand>& commands);

    // Decode every submitted draw into vertices, on several threads when there
    // are many, using the state snapshotted at parse time.
    static void DecodeDraws(std::vector<GXCommand>& commands);
};

} 
