#include <iostream>
#include "runtime/lockstep.h"
#include <vector>
#include "runtime/gx/fifo_parser.h"
#include "runtime/gx/vertex_color.h"
#include "runtime/gx_state.h"
#include "runtime/cpu_context.h"
#include "runtime/hw/hw.h"
#include "runtime/config.h"
#include <cstdlib>
#include <cstring>
#include <cstdio>
#include <chrono>
#include <map>
#include <unordered_map>
#include <algorithm>
#include <cmath>
#include <atomic>
#include <condition_variable>
#include <mutex>
#include <thread>

namespace nwii::runtime {
    extern MMU* g_mmu;
    bool GX_DL_FetchWithMemory(uint32_t, uint32_t, std::vector<uint8_t>&,
                              std::shared_ptr<const std::vector<uint8_t>>&);
}

namespace nwii::runtime::gx {

extern GXState g_state;

// Only populated while parsing a sampled display list. Nested lists inherit
// the same submission-time memory, and the previous value is restored.
static thread_local std::shared_ptr<const std::vector<uint8_t>> s_submission_mem;
struct SubmissionMemoryScope {
    std::shared_ptr<const std::vector<uint8_t>> previous = s_submission_mem;
    explicit SubmissionMemoryScope(const std::shared_ptr<const std::vector<uint8_t>>& mem) {
        if (mem) s_submission_mem = mem;
    }
    ~SubmissionMemoryScope() { s_submission_mem = std::move(previous); }
};

// NWII_SKINDBG state (declared early so ParseCP/ParseBP in the anonymous
// namespace can reference it).
// Parse-time shadow of the XF matrix memory: matrix loads (direct 0x10 and
// indexed 0x20-0x38) are applied here as the stream is parsed, so each draw
// can snapshot the matrix that is current at its point in the stream — before
// the renderer applies later loads over the same slot.
static float g_parse_posmtx[256] = {0};
static float g_parse_nrmmtx[96] = {0};
static uint32_t g_parse_chan_ctrl[4] = {};

static void ParseApplyMatrixWrite(uint32_t xf_addr, const std::vector<float>& payload) {
    for (size_t i = 0; i < payload.size(); ++i) {
        uint32_t a = xf_addr + (uint32_t)i;
        if (a < 256) g_parse_posmtx[a] = payload[i];
        else if (a >= 0x400 && a < 0x400 + 96) g_parse_nrmmtx[a - 0x400] = payload[i];
        else if (a >= 0x100E && a <= 0x1011)
            std::memcpy(&g_parse_chan_ctrl[a - 0x100E], &payload[i], sizeof(uint32_t));
    }
}

// The state a draw using vertex format `format` sees right now. Consecutive draws
// mostly share it, so it is only stored again when something changed.
static std::shared_ptr<const DrawState> SnapshotState(unsigned format) {
    static std::shared_ptr<const DrawState> last[8];
    const VATSlot& vat = g_state.vat[format];
    bool need_normal = false;
    for (uint32_t ctrl : g_parse_chan_ctrl) need_normal |= (ctrl & 2) != 0;
    const uint32_t pb = (uint32_t)g_state.defPosMtxIdx * 4, nb = 3u * (g_state.defPosMtxIdx & 31);
    const float* const pm = &g_parse_posmtx[pb];
    const float* const nm = &g_parse_nrmmtx[nb];
    const bool one = !vat.posMatIdx && pb + 12 <= 256 && nb + 9 <= 96;
    if (const DrawState* p = last[format].get();
        p && !std::memcmp(&p->vat, &vat, sizeof(vat)) && p->need_normal == need_normal &&
        p->defPosMtxIdx == g_state.defPosMtxIdx && !std::memcmp(p->defTexMtxIdx, g_state.defTexMtxIdx, 8) &&
        !std::memcmp(p->arrayBase, g_state.arrayBase, sizeof(p->arrayBase)) &&
        !std::memcmp(p->arrayStride, g_state.arrayStride, sizeof(p->arrayStride)) &&
        (!one || (!std::memcmp(p->pos_mtx, pm, sizeof(p->pos_mtx)) && !std::memcmp(p->nrm_mtx, nm, sizeof(p->nrm_mtx)))) &&
        (!vat.posMatIdx || (!std::memcmp(p->pos_bank, g_parse_posmtx, sizeof(p->pos_bank)) &&
                            !std::memcmp(p->nrm_bank, g_parse_nrmmtx, sizeof(p->nrm_bank)))))
        return last[format];
    auto fresh = std::make_shared_for_overwrite<DrawState>();
    DrawState& n = *fresh;
    std::memcpy(&n.vat, &vat, sizeof(vat));
    n.need_normal = need_normal;
    n.defPosMtxIdx = g_state.defPosMtxIdx;
    std::memcpy(n.defTexMtxIdx, g_state.defTexMtxIdx, 8);
    std::memcpy(n.arrayBase, g_state.arrayBase, sizeof(n.arrayBase));
    std::memcpy(n.arrayStride, g_state.arrayStride, sizeof(n.arrayStride));
    auto nonzero = [](const float* m, int count) {
        for (int k = 0; k < count; ++k) if (m[k] != 0.0f) return true;
        return false;
    };
    n.have_mtx = one && nonzero(pm, 12);
    if (one) { std::memcpy(n.pos_mtx, pm, sizeof(n.pos_mtx)); std::memcpy(n.nrm_mtx, nm, sizeof(n.nrm_mtx)); }
    n.have_bank = vat.posMatIdx && nonzero(g_parse_posmtx, 256);
    if (vat.posMatIdx) {
        std::memcpy(n.pos_bank, g_parse_posmtx, sizeof(n.pos_bank));
        std::memcpy(n.nrm_bank, g_parse_nrmmtx, sizeof(n.nrm_bank));
    }
    return last[format] = std::move(fresh);
}
static bool g_skindbg = false;
static uint64_t g_skin_loaded_rows = 0;
static uint64_t g_skin_used_rows = 0;
static uint64_t g_skin_used_missing = 0;
static uint64_t g_skin_draws_total = 0, g_skin_draws_pmidx = 0, g_skin_defnz = 0, g_skin_snapped = 0;

namespace {
    inline bool gx_trace() {
        static bool t = std::getenv("NWII_GXTRACE") != nullptr;
        return t;
    }

    inline uint32_t Read24(const std::vector<uint8_t>& fifo, size_t offset) {
        return (fifo[offset] << 16) | (fifo[offset+1] << 8) | fifo[offset+2];
    }

    inline uint32_t Read32(const std::vector<uint8_t>& fifo, size_t offset) {
        return (fifo[offset] << 24) | (fifo[offset+1] << 16) | (fifo[offset+2] << 8) | fifo[offset+3];
    }

    void ApplyBPRegisterImpl(uint8_t reg, uint32_t val);

    // Parsing can run ahead of rendering. Keep its BP history separate
    // from the state used to generate and cache shaders.
    static uint32_t parse_bp[256] = {};
    uint32_t ParseBP(uint8_t reg, uint32_t val) {
        // BP_MASK applies to the following BP write, then resets.
        static uint32_t mask = 0xFFFFFF;
        if (reg == 0xFE) {
            mask = val & 0xFFFFFF;
        } else {
            val = (parse_bp[reg] & ~mask) | (val & mask);
            mask = 0xFFFFFF;
        }

        
        
        if (nwii::runtime::lockstep::on()) {
            if ((reg == 0x45 && (val & 0xF) == 2) || reg == 0x47 || reg == 0x48) nwii::runtime::lockstep::gx_signal_parsed();
        } else if (reg == 0x45 && (val & 0xF) == 2) {
            nwii::runtime::hw::pe_signal_finish();
        } else if (reg == 0x47) {
            nwii::runtime::hw::pe_signal_token(val & 0xFFFF, false);
        } else if (reg == 0x48) {
            nwii::runtime::hw::pe_signal_token(val & 0xFFFF, true);
        }

        
        // from the wrong state is cached for the rest of the run. Dolphin's

        // time. NWII_NOSEED=1 takes the Dolphin behaviour.
        parse_bp[reg] = val;
        return val;
    }

    void ApplyBPRegisterImpl(uint8_t reg, uint32_t val) {
        g_state.bp[reg] = val;
        if (reg >= 0x30 && reg <= 0x3F)
            g_state.texCoordScaleWritten |= uint16_t(1u << (reg - 0x30));
        if (reg >= 0xE0 && reg <= 0xE7) {
            // A BP address selects a hardware register. Shader order is
            // prev, reg0, reg1, reg2, matching BP register order.
            int index = ((reg - 0xE0) >> 1);
            bool konst = (val >> 23) & 1;
            int16_t *dst = konst ? g_state.tevKonstColors[index]
                                 : g_state.tevColors[index];
            auto signed11 = [](uint32_t bits) -> int16_t {
                int v = bits & 0x7FF;
                return (int16_t)((v & 0x400) ? v - 0x800 : v);
            };
            if ((reg & 1) == 0) {
                dst[0] = signed11(val);
                dst[3] = signed11(val >> 12);
            } else {
                dst[2] = signed11(val);
                dst[1] = signed11(val >> 12);
            }
        } else if (reg == 0x00) {
            g_state.numTexGens = (val & 0xF);
            g_state.numChans = ((val >> 4) & 0x7);
            g_state.numTevStages = ((val >> 10) & 0xF) + 1;
            g_state.cullMode = (val >> 14) & 3;
        } else if (reg >= 0x28 && reg <= 0x2F) {

            
            int stage = (reg - 0x28) * 2;
            for (int half = 0; half < 2; ++half) {
                uint32_t f = val >> (half * 12);
                auto& s = g_state.tevStages[stage + half];
                bool enabled = (f >> 6) & 1;
                s.texMap = enabled ? (uint8_t)(f & 0x7) : 0xFF;
                s.texCoord = (f >> 3) & 0x7;
                s.colorChan = (f >> 7) & 0x7;
            }
        } else if (reg >= 0xC0 && reg <= 0xDF) {
            
            // Layout per Dolphin BPMemory TevStageCombiner — the inputs are

            
            int stage = (reg - 0xC0) / 2;
            auto& s = g_state.tevStages[stage];
            if (((reg - 0xC0) & 1) == 0) { 
                s.colorInD    = val & 0xF;
                s.colorInC    = (val >> 4) & 0xF;
                s.colorInB    = (val >> 8) & 0xF;
                s.colorInA    = (val >> 12) & 0xF;
                s.colorBias   = (val >> 16) & 0x3;
                s.colorOp     = (val >> 18) & 0x1;
                s.colorClamp  = (val >> 19) & 0x1;
                s.colorScale  = (val >> 20) & 0x3;
                s.colorRegId  = (val >> 22) & 0x3;
            } else {                       
                s.alphaInD    = (val >> 4) & 0x7;
                s.alphaInC    = (val >> 7) & 0x7;
                s.alphaInB    = (val >> 10) & 0x7;
                s.alphaInA    = (val >> 13) & 0x7;
                s.alphaBias   = (val >> 16) & 0x3;
                s.alphaOp     = (val >> 18) & 0x1;
                s.alphaClamp  = (val >> 19) & 0x1;
                s.alphaScale  = (val >> 20) & 0x3;
                s.alphaRegId  = (val >> 22) & 0x3;
            }
        } else if ((reg >= 0x88 && reg <= 0x8B) || (reg >= 0xA8 && reg <= 0xAB)) {
            
            // 10-19, format bits 20-23 (Dolphin BPMemory TexImage0).
            int idx = (reg >= 0x88 && reg <= 0x8B) ? (reg - 0x88) : (reg - 0xA8 + 4);
            if (idx < (int)g_state.texStages.size()) {
                g_state.texStages[idx].width  = ((val >>  0) & 0x3FF) + 1;
                g_state.texStages[idx].height = ((val >> 10) & 0x3FF) + 1;
                g_state.texStages[idx].format = (val >> 20) & 0xF;
            }
        } else if ((reg >= 0x94 && reg <= 0x97) || (reg >= 0xB4 && reg <= 0xB7)) {
            
            int idx = (reg >= 0x94 && reg <= 0x97) ? (reg - 0x94) : (reg - 0xB4 + 4);
            if (idx < (int)g_state.texStages.size()) {
                g_state.texStages[idx].base_addr = (val & 0xFFFFFF) << 5;
            }
        } else if ((reg >= 0x98 && reg <= 0x9F) || (reg >= 0xB8 && reg <= 0xBF)) {

            int idx = (reg >= 0x98 && reg <= 0x9F) ? (reg - 0x98) : (reg - 0xB8 + 4);
            if (idx < (int)g_state.texStages.size()) {
                g_state.texStages[idx].tlut_offset = (val & 0x3FF) << 9;
                g_state.texStages[idx].tlut_format = (val >> 10) & 0x3;
            }
        } else if (reg == 0x64) {

            // (Dolphin names Wind Waker and Double Dash; MP7 does it too, which

            uint32_t addr = (val & 0xFFFFFF) << 5;
            if (nwii::runtime::Config::get().platform ==
                nwii::runtime::Platform::GameCube)
                addr &= 0x01FFFFFF;
            g_state.tlutSrcAddr = addr;
        } else if (reg == 0x65) {

            uint32_t dst = (val & 0x3FF) << 9;
            uint32_t bytes = ((val >> 10) & 0x7FF) * 32;
            if (nwii::runtime::g_mmu && dst + bytes <= sizeof(g_state.tlutMem)) {
                if (const uint8_t* p =
                        nwii::runtime::g_mmu->get_ptr(g_state.tlutSrcAddr)) {
                    std::memcpy(&g_state.tlutMem[dst], p, bytes);
                } else {
                    for (uint32_t i = 0; i < bytes; i++)
                        g_state.tlutMem[dst + i] =
                            nwii::runtime::g_mmu->read8(g_state.tlutSrcAddr + i);
                }
            }
        } else if (reg == 0x40) {
            g_state.zMode.enable  = (val >> 0) & 1;
            g_state.zMode.func    = (val >> 1) & 7;
            g_state.zMode.update  = (val >> 4) & 1;
        } else if (reg == 0xF3) {

            g_state.alphaTest.ref0  = val & 0xFF;
            g_state.alphaTest.ref1  = (val >> 8) & 0xFF;
            g_state.alphaTest.comp0 = (val >> 16) & 0x7;
            g_state.alphaTest.comp1 = (val >> 19) & 0x7;
            g_state.alphaTest.logic = (val >> 22) & 0x3;
        } else if (reg == 0x4F) {
            g_state.clearAR = val & 0xFFFF; 
        } else if (reg == 0x50) {
            g_state.clearGB = val & 0xFFFF; 
        } else if (reg == 0x49) { 
            g_state.efbSrcX = val & 0x3FF;
            g_state.efbSrcY = (val >> 10) & 0x3FF;
        } else if (reg == 0x4A) { 
            g_state.efbW = (val & 0x3FF) + 1;
            g_state.efbH = ((val >> 10) & 0x3FF) + 1;
        } else if (reg == 0x4B) { 
            g_state.efbCopyDest = (val & 0xFFFFFF) << 5;
        } else if (reg == 0x4D) { 
            g_state.efbCopyStride = (val & 0x3FF) << 5;
        } else if (reg == 0x52) { 

            if (gx_trace()) {
                printf("[GXTRACE] BP 0x52 PE_COPY_EXECUTE val=0x%08X (bit14=%d bit11=%d)\n",
                       val, (val & 0x4000) != 0, (val & 0x800) != 0);
            }

            
            if (val & 0x4000) {
                g_state.xfbAddr = g_state.efbCopyDest;
                g_state.xfbW = g_state.efbW;
                g_state.xfbH = g_state.efbH;
                g_state.xfbStride = g_state.efbCopyStride
                                        ? g_state.efbCopyStride
                                        : (uint32_t)g_state.efbW * 2;
                g_state.frame_ready = true;
            }
            if (val & 0x800) {
                g_state.pe_clear_pending = true;
            }
            // An EFB copy is asynchronous with respect to GXFinish.
            // Only the explicit BP draw-done command signals PE finish.
        }
    }

    

    
    void ParseCP(uint8_t reg, uint32_t val) {
        g_state.cp[reg] = val;
        if (g_skindbg && (reg == 0x50 || reg == 0x30 || reg == 0x60)) {
            static uint32_t last50=0xFFFFFFFF, last30=0xFFFFFFFF, last60=0xFFFFFFFF;
            uint32_t* lp = reg==0x50?&last50:(reg==0x30?&last30:&last60);
            if (val != *lp) {
                *lp = val;
                printf("[CPTR] reg=0x%02X val=0x%08X (0x50.bit0/posMatIdx=%d)\n",
                       reg, val, reg==0x50 ? (val & 1) : -1);
            }
        }
        if (reg >= 0xA0 && reg <= 0xAF) {
            g_state.arrayBase[reg - 0xA0] = val & 0x3FFFFFFF;
        } else if (reg >= 0xB0 && reg <= 0xBF) {
            g_state.arrayStride[reg - 0xB0] = val & 0xFF;
        } else if (reg == 0x30) {
            // Matrix index A: pos/normal (bits 0-5), tex0-3 (6-29).
            g_state.defPosMtxIdx = val & 0x3F;
            for (int t = 0; t < 4; t++)
                g_state.defTexMtxIdx[t] = (val >> (6 + t * 6)) & 0x3F;
            static const bool tmdbg = std::getenv("NWII_TEXMTXDBG") != nullptr;
            if (tmdbg) {
                static uint32_t seen = 0;
                for (int t = 0; t < 4; t++) seen |= (1u << g_state.defTexMtxIdx[t]);
                static auto t0 = std::chrono::steady_clock::now();
                auto now = std::chrono::steady_clock::now();
                if (std::chrono::duration_cast<std::chrono::seconds>(now - t0).count() >= 2) {
                    t0 = now;
                    printf("[TEXMTX30] tex0-3 indices:");
                    for (int i = 0; i < 32; i++) if (seen & (1u << i)) printf(" %d", i);
                    printf(" numTexGens=%d\n", g_state.numTexGens);
                    seen = 0;
                }
            }
        } else if (reg == 0x40) {
            // Matrix index B: tex4-7.
            for (int t = 0; t < 4; t++)
                g_state.defTexMtxIdx[4 + t] = (val >> (t * 6)) & 0x3F;
            static const bool tmdbg = std::getenv("NWII_TEXMTXDBG") != nullptr;
            if (tmdbg) {
                static uint32_t seen = 0;
                for (int t = 0; t < 8; t++) seen |= (1u << g_state.defTexMtxIdx[t]);
                static auto t0 = std::chrono::steady_clock::now();
                auto now = std::chrono::steady_clock::now();
                if (std::chrono::duration_cast<std::chrono::seconds>(now - t0).count() >= 2) {
                    t0 = now;
                    printf("[TEXMTX] indices seen:");
                    for (int i = 0; i < 32; i++) if (seen & (1u << i)) printf(" %d", i);
                    printf("\n");
                    seen = 0;
                }
            }
        } else if (reg == 0x50) {

            
            
            for (int i = 0; i < 8; i++) {
                g_state.vat[i].posMatIdx  = (val >> 0) & 1;
                for (int t = 0; t < 8; t++)
                    g_state.vat[i].texMatIdx[t] = (val >> (1 + t)) & 1;
                g_state.vat[i].posMask    = (VtxAttrMask)((val >> 9)  & 3);
                g_state.vat[i].nrmMask    = (VtxAttrMask)((val >> 11) & 3);
                g_state.vat[i].clrMask[0] = (VtxAttrMask)((val >> 13) & 3);
                g_state.vat[i].clrMask[1] = (VtxAttrMask)((val >> 15) & 3);
            }
        } else if (reg == 0x60) {
            
            for (int i = 0; i < 8; i++)
                for (int t = 0; t < 8; t++)
                    g_state.vat[i].texMask[t] = (VtxAttrMask)((val >> (t * 2)) & 3);
        } else if (reg >= 0x70 && reg <= 0x77) {
            
            int i = reg - 0x70;
            g_state.vat[i].posElements  = (val >> 0)  & 1;
            g_state.vat[i].posType      = (VtxAttrType)((val >> 1) & 7);
            g_state.vat[i].posShift     = (val >> 4)  & 0x1F;
            g_state.vat[i].nrmIndex3 = ((val >> 31) & 1) != 0;
            g_state.vat[i].nrmElements  = (val >> 9)  & 1;
            g_state.vat[i].nrmType      = (VtxAttrType)((val >> 10) & 7);
            g_state.vat[i].clrElements[0] = (val >> 13) & 1;
            g_state.vat[i].clrType[0]   = (VtxAttrType)((val >> 14) & 7);
            g_state.vat[i].clrElements[1] = (val >> 17) & 1;
            g_state.vat[i].clrType[1]   = (VtxAttrType)((val >> 18) & 7);
            g_state.vat[i].texElements[0] = (val >> 21) & 1;
            g_state.vat[i].texType[0]   = (VtxAttrType)((val >> 22) & 7);
            g_state.vat[i].texShift[0]  = (val >> 25) & 0x1F;
        } else if (reg >= 0x80 && reg <= 0x87) {
            
            int i = reg - 0x80;
            g_state.vat[i].texElements[1] = (val >> 0)  & 1;
            g_state.vat[i].texType[1]   = (VtxAttrType)((val >> 1) & 7);
            g_state.vat[i].texShift[1]  = (val >> 4)  & 0x1F;
            g_state.vat[i].texElements[2] = (val >> 9)  & 1;
            g_state.vat[i].texType[2]   = (VtxAttrType)((val >> 10) & 7);
            g_state.vat[i].texShift[2]  = (val >> 13) & 0x1F;
            g_state.vat[i].texElements[3] = (val >> 18) & 1;
            g_state.vat[i].texType[3]   = (VtxAttrType)((val >> 19) & 7);
            g_state.vat[i].texShift[3]  = (val >> 22) & 0x1F;
            g_state.vat[i].texElements[4] = (val >> 27) & 1;
            g_state.vat[i].texType[4]   = (VtxAttrType)((val >> 28) & 7);
        } else if (reg >= 0x90 && reg <= 0x97) {
            
            int i = reg - 0x90;
            g_state.vat[i].texShift[4]  = (val >> 0)  & 0x1F;
            g_state.vat[i].texElements[5] = (val >> 5)  & 1;
            g_state.vat[i].texType[5]   = (VtxAttrType)((val >> 6) & 7);
            g_state.vat[i].texShift[5]  = (val >> 9)  & 0x1F;
            g_state.vat[i].texElements[6] = (val >> 14) & 1;
            g_state.vat[i].texType[6]   = (VtxAttrType)((val >> 15) & 7);
            g_state.vat[i].texShift[6]  = (val >> 18) & 0x1F;
            g_state.vat[i].texElements[7] = (val >> 23) & 1;
            g_state.vat[i].texType[7]   = (VtxAttrType)((val >> 24) & 7);
            g_state.vat[i].texShift[7]  = (val >> 27) & 0x1F;
        }
    }

    inline int TypeSize(VtxAttrType type) {
        switch (type) {
            case VtxAttrType::U8: case VtxAttrType::S8: return 1;
            case VtxAttrType::U16: case VtxAttrType::S16: return 2;
            default: return 4; 
        }
    }

    inline float DecodeScalar(const uint8_t* p, VtxAttrType type, uint8_t shift) {
        switch (type) {
            case VtxAttrType::U8:  return (float)p[0] / (float)(1 << shift);
            case VtxAttrType::S8:  return (float)(int8_t)p[0] / (float)(1 << shift);
            case VtxAttrType::U16: return (float)(uint16_t)((p[0] << 8) | p[1]) / (float)(1 << shift);
            case VtxAttrType::S16: return (float)(int16_t)((p[0] << 8) | p[1]) / (float)(1 << shift);
            default: {
                uint32_t v = ((uint32_t)p[0] << 24) | (p[1] << 16) | (p[2] << 8) | p[3];
                float f; std::memcpy(&f, &v, 4); return f;
            }
        }
    }

    

    
    // Reads one attribute at `at` and moves past it. False when the data ends early.
    inline bool ReadVectorAttr(const uint8_t*& at, const uint8_t* end, VtxAttrMask mask, VtxAttrType type,
                               uint8_t shift, uint32_t array_base, uint32_t array_stride, int ncomp,
                               float* out, bool* skip_position = nullptr) {
        const uint8_t* p;
        if (mask == VtxAttrMask::Direct) {
            const ptrdiff_t bytes = (ptrdiff_t)TypeSize(type) * ncomp;
            if (end - at < bytes) return false;
            p = at; at += bytes;
        } else {
            uint32_t index;
            if (mask == VtxAttrMask::Index8) {
                if (end - at < 1) return false;
                index = *at++;
            } else {
                if (end - at < 2) return false;
                index = (at[0] << 8) | at[1]; at += 2;
            }
            // A maximum position index suppresses this vertex on GX.
            if (skip_position && index == (mask == VtxAttrMask::Index8 ? 0xFFu : 0xFFFFu)) {
                *skip_position = true;
                return true;
            }
            p = nwii::runtime::g_mmu ? nwii::runtime::g_mmu->get_ptr(array_base + index * array_stride) : nullptr;
            if (!p) return true;
        }
        const float inv = 1.0f / (float)(1 << shift);
        switch (type) {
            case VtxAttrType::U8:  for (int i = 0; i < ncomp; ++i) out[i] = (float)p[i] * inv; break;
            case VtxAttrType::S8:  for (int i = 0; i < ncomp; ++i) out[i] = (float)(int8_t)p[i] * inv; break;
            case VtxAttrType::U16: for (int i = 0; i < ncomp; ++i) out[i] = (float)(uint16_t)((p[2*i] << 8) | p[2*i+1]) * inv; break;
            case VtxAttrType::S16: for (int i = 0; i < ncomp; ++i) out[i] = (float)(int16_t)((p[2*i] << 8) | p[2*i+1]) * inv; break;
            default:
                for (int i = 0; i < ncomp; ++i, p += 4) {
                    const uint32_t v = ((uint32_t)p[0] << 24) | (p[1] << 16) | (p[2] << 8) | p[3];
                    std::memcpy(&out[i], &v, 4);
                }
        }
        return true;
    }

    int ColorBytes(VtxAttrType type) { return VertexColorSize((uint8_t)type); }

    inline bool ReadColorAttr(const uint8_t*& at, const uint8_t* end, VtxAttrMask mask, VtxAttrType type,
                              uint32_t array_base, uint32_t array_stride, float out[4]) {
        out[0] = out[1] = out[2] = out[3] = 1.0f;
        const uint8_t* p;
        if (mask == VtxAttrMask::Direct) {
            const ptrdiff_t bytes = ColorBytes(type);
            if (end - at < bytes) return false;
            p = at; at += bytes;
        } else {
            uint32_t index;
            if (mask == VtxAttrMask::Index8) {
                if (end - at < 1) return false;
                index = *at++;
            } else {
                if (end - at < 2) return false;
                index = (at[0] << 8) | at[1]; at += 2;
            }
            p = nwii::runtime::g_mmu ? nwii::runtime::g_mmu->get_ptr(array_base + index * array_stride) : nullptr;
            if (!p) return true;
        }
        DecodeVertexColor(p, (uint8_t)type, out);
        return true;
    }
}


void ApplyBPRegister(uint8_t reg, uint32_t val) { ApplyBPRegisterImpl(reg, val); }

using Bytes = std::shared_ptr<const std::vector<uint8_t>>;
// `memory` holds the same bytes as `fifo` and outlives it. When it is null, a copy
// is made at the first draw.
static void ParseStream(const std::vector<uint8_t>& fifo, size_t& offset, std::vector<GXCommand>& commands,
                        int depth, Bytes memory);



// Display lists are static geometry the game CALLs every frame; re-parsing
// them dominated the 3D-scene drain (measured 1.3s per 2s). Cache the parsed
// commands keyed by address+content, guarded by a hash of the parser state
// that gets baked into draw snapshots (VAT, arrays, matrix indices, channel
// control) so a state change forces a re-parse. LOAD_INDX payloads are the
// one thing read from RAM at parse time — on a cache hit they are re-read so
// skinning animation stays live. NWII_NODLCACHE=1 disables.
struct DLCacheEntry {
    uint64_t state_hash;
    Bytes content;
    std::vector<GXCommand> cmds;
    unsigned misses = 0; // times in a row the content had changed
};
static std::unordered_map<uint64_t, DLCacheEntry> s_dl_cache;
uint64_t g_prof_dl_hits = 0;
// NWII_SKINDBG report (state declared earlier for ParseCP visibility).
static void skin_report() {
    static auto t0 = std::chrono::steady_clock::now();
    auto now = std::chrono::steady_clock::now();
    if (std::chrono::duration_cast<std::chrono::seconds>(now - t0).count() < 2) return;
    t0 = now;
    printf("[SKIN] loaded rows:");
    for (int i = 0; i < 64; i++) if (g_skin_loaded_rows & (1ull<<i)) printf(" %d", i);
    printf(" | used posMtxIdx:");
    for (int i = 0; i < 64; i++) if (g_skin_used_rows & (1ull<<i)) printf(" %d", i);
    printf(" | used-but-unloaded:");
    for (int i = 0; i < 64; i++) if (g_skin_used_missing & (1ull<<i)) printf(" %d", i);
    printf(" | draws=%llu perVtxIdx=%llu defNonZero=%llu snapped=%llu\n",
           (unsigned long long)g_skin_draws_total,
           (unsigned long long)g_skin_draws_pmidx,
           (unsigned long long)g_skin_defnz,
           (unsigned long long)g_skin_snapped);
    g_skin_loaded_rows = g_skin_used_rows = g_skin_used_missing = 0;
    g_skin_draws_total = g_skin_draws_pmidx = g_skin_defnz = g_skin_snapped = 0;
}

static uint64_t DLStateHash() {
    uint64_t h = 14695981039346656037ull;
    for (int r = 0x30; r <= 0xBF; ++r) { h ^= g_state.cp[r]; h *= 1099511628211ull; }
    for (uint32_t ctrl : g_parse_chan_ctrl) { h ^= ctrl; h *= 1099511628211ull; }
    return h;
}

static void ExpandDisplayList(uint32_t addr, uint32_t size,
                              std::vector<GXCommand>& commands, int depth) {
    uint32_t phys = addr & 0x1FFFFFFF;
    if (!nwii::runtime::g_mmu || size == 0 || size > 0x400000 ||
        phys + size > 0x01800000 || depth >= 4)
        return;
    g_prof_dl_calls++;
    g_prof_dl_bytes += size;
    auto dl0 = std::chrono::steady_clock::now();

    static const bool nocache = std::getenv("NWII_NODLCACHE") != nullptr;
    const uint8_t* src = nwii::runtime::g_mmu->get_ptr(0x80000000u | phys);
    // Prefer the copy taken when the game actually made the call -- guest RAM
    // may already hold the next frame's list by the time we get here.
    std::vector<uint8_t> snap;
    std::shared_ptr<const std::vector<uint8_t>> submission_mem;
    if (nwii::runtime::GX_DL_FetchWithMemory(addr, size, snap, submission_mem)) src = snap.data();
    SubmissionMemoryScope submission_scope(submission_mem);

    // Reparse sampled lists so each draw can be compared with its submission.
    if (src && !nocache && depth == 0 && !s_submission_mem) {
        // Display lists can change between sampled offsets. Compare every
        // byte before reusing a parsed list.
        uint64_t key = ((uint64_t)phys << 23) ^ size;
        uint64_t sh = DLStateHash();
        auto it = s_dl_cache.find(key);
        if (it != s_dl_cache.end() && it->second.state_hash == sh &&
            it->second.content->size() == size &&
            std::memcmp(it->second.content->data(), src, size) == 0) {
            g_prof_dl_hits++;
            it->second.misses = 0;
            for (const GXCommand& c0 : it->second.cmds) {
                commands.push_back(c0);
                GXCommand& c = commands.back();
                // Replay parser-state side effects so main-stream commands
                // after the CALL still see the DL's CP/BP writes.
                if (c.type == GXCommandType::CPRegister)
                    ParseCP((uint8_t)c.reg, c.val);
                else if (c.type == GXCommandType::BPRegister)
                    ParseBP((uint8_t)c.reg, c.val);
                else if (c.type == GXCommandType::XFRegister &&
                         (c.val & 0x80000000u)) {
                    // LOAD_INDX marker: re-read the (possibly animated)
                    // matrix data from guest RAM at today's array base.
                    int array = 12 + ((c.val >> 24) & 0x3);
                    int num = (c.val >> 16) & 0xFF;
                    uint32_t index = c.val & 0xFFFF;
                    uint32_t base = g_state.arrayBase[array] +
                                    index * g_state.arrayStride[array];
                    for (int i = 0; i < num && i < (int)c.payload.size(); i++)
                        c.payload[i] =
                            nwii::runtime::g_mmu->read_f32(base + i * 4);
                    ParseApplyMatrixWrite(c.reg, c.payload);
                } else if (c.type == GXCommandType::XFRegister) {
                    // Direct matrix write cached in the DL: feed the parse
                    // shadow so re-snapshots below stay live.
                    ParseApplyMatrixWrite(c.reg, c.payload);
                } else if (c.type == GXCommandType::DrawPrimitive) {
                    // The matrices at this call's stream position, so a cached
                    // skinned draw animates.
                    c.raw.state = SnapshotState(c.raw.format);
                }
            }
            auto dl1 = std::chrono::steady_clock::now();
            g_prof_dl_us += std::chrono::duration_cast<std::chrono::microseconds>(dl1 - dl0).count();
            return;
        }
        auto dl = std::make_shared<const std::vector<uint8_t>>(src, src + size);
        size_t off = 0;
        // The game rewrites the lists of lit objects every frame. Storing those
        // is wasted work, so look again only now and then.
        if (it != s_dl_cache.end() && ++it->second.misses > 3 && it->second.misses % 64) {
            ParseStream(*dl, off, commands, depth + 1, dl);
        } else {
            const unsigned misses = it != s_dl_cache.end() ? it->second.misses : 0;
            std::vector<GXCommand> local;
            ParseStream(*dl, off, local, depth + 1, dl);
            if (s_dl_cache.size() > 4096) s_dl_cache.clear();
            commands.insert(commands.end(), local.begin(), local.end());
            s_dl_cache[key] = {sh, std::move(dl), std::move(local), misses};
        }
        auto dl1 = std::chrono::steady_clock::now();
        g_prof_dl_us += std::chrono::duration_cast<std::chrono::microseconds>(dl1 - dl0).count();
        return;
    }

    auto dl = std::make_shared<std::vector<uint8_t>>(size);
    if (src) {
        std::memcpy(dl->data(), src, size);
    } else {
        for (uint32_t i = 0; i < size; i++)
            (*dl)[i] = nwii::runtime::g_mmu->read8(addr + i);
    }
    size_t off = 0;
    ParseStream(*dl, off, commands, depth + 1, dl);
    auto dl1 = std::chrono::steady_clock::now();
    g_prof_dl_us += std::chrono::duration_cast<std::chrono::microseconds>(dl1 - dl0).count();
}

// Drain-path profiling counters, reported by ProcessGXFifo's [GXPROF] line.
// The 3D-scene drain still burns seconds somewhere after deferred decode;
// these split the cost by cause instead of guessing.
uint64_t g_prof_draws = 0;        // draws snapshotted
uint64_t g_prof_draw_bytes = 0;   // raw vertex bytes copied
uint64_t g_prof_dl_calls = 0;     // display-list expansions
uint64_t g_prof_dl_bytes = 0;     // display-list bytes copied+parsed
uint64_t g_prof_cmds = 0;         // commands emitted
uint64_t g_prof_unknown = 0;
uint64_t g_prof_dl_us = 0;      // time inside display-list expansion
uint64_t g_prof_snap_us = 0;    // time snapshotting draws
uint64_t g_prof_dl_loadindx = 0; // LOAD_INDX commands seen inside display lists      // unknown-opcode single-byte skips

namespace {
    // Byte width of one attribute in the vertex stream.
    inline size_t AttrBytes(VtxAttrMask mask, VtxAttrType type, int ncomp,
                            bool is_color) {
        switch (mask) {
        case VtxAttrMask::None:    return 0;
        case VtxAttrMask::Index8:  return 1;
        case VtxAttrMask::Index16: return 2;
        default:
            return is_color ? (size_t)ColorBytes(type)
                            : (size_t)TypeSize(type) * ncomp;
        }
    }

    size_t VertexSize(const VATSlot& vat) {
        size_t sz = vat.posMatIdx ? 1 : 0;
        for (int t = 0; t < 8; t++)
            if (vat.texMatIdx[t]) sz++;
        sz += AttrBytes(vat.posMask, vat.posType, vat.posElements ? 3 : 2, false);
        {
            size_t nrm = AttrBytes(vat.nrmMask, vat.nrmType,
                                   vat.nrmElements ? 9 : 3, false);
            // Three indices, not one, when NBT normals come in by index.
            if (vat.nrmIndex3 && vat.nrmElements &&
                (vat.nrmMask == VtxAttrMask::Index8 ||
                 vat.nrmMask == VtxAttrMask::Index16))
                nrm *= 3;
            sz += nrm;
        }
        for (int ci = 0; ci < 2; ci++)
            sz += AttrBytes(vat.clrMask[ci], vat.clrType[ci], 1, true);
        for (int t = 0; t < 8; t++)
            sz += AttrBytes(vat.texMask[t], vat.texType[t],
                            vat.texElements[t] ? 2 : 1, false);
        return sz;
    }
} // namespace

// Vertices live in blocks that are used again, so building a frame does not
// allocate and free tens of thousands of small arrays.
static constexpr uint32_t kBlockVertices = 1024;
static std::shared_ptr<VertexData[]> TakeBlock(uint32_t vertices) {
    struct Pool {
        std::mutex m;
        std::vector<VertexData*> free;
    };
    static Pool* const pool = new Pool; // frames can outlive static objects at exit
    if (vertices > kBlockVertices) return std::make_shared_for_overwrite<VertexData[]>(vertices);
    VertexData* block = nullptr;
    {
        std::lock_guard<std::mutex> lock(pool->m);
        if (!pool->free.empty()) { block = pool->free.back(); pool->free.pop_back(); }
    }
    if (!block) block = new VertexData[kBlockVertices];
    return std::shared_ptr<VertexData[]>(block, [](VertexData* b) {
        std::lock_guard<std::mutex> lock(pool->m);
        pool->free.push_back(b);
    });
}

// Decodes one draw and returns how many vertices it has.
static uint32_t DecodeDraw(const DrawRaw& raw, VertexData* out) {
    const DrawState& r = *raw.state;
    const VATSlot& vat = r.vat;
    const uint8_t* at = raw.bytes;
    const uint8_t* const end = at + raw.size;
    // Three indices when NBT normals arrive by index: consume the extra two
    // so the stream position stays right even though only the normal is
    // used. Getting this wrong is invisible on this vertex and fatal on
    // every one after it.
    const bool nrm_idx3 = vat.nrmIndex3 && vat.nrmElements &&
        (vat.nrmMask == VtxAttrMask::Index8 || vat.nrmMask == VtxAttrMask::Index16);
    const size_t nrm_extra = nrm_idx3 ? (vat.nrmMask == VtxAttrMask::Index16 ? 4 : 2) : 0;
    const size_t nrm_bytes = AttrBytes(vat.nrmMask, vat.nrmType, vat.nrmElements ? 9 : 3, false) + nrm_extra;
    // Integer normals use fixed fractions independent of the VAT
    // position/texture fractions.
    static constexpr uint8_t normal_shift[] = {7, 6, 15, 14, 0, 0, 0, 0};
    uint32_t made = 0;
    for (uint32_t i = 0; i < raw.count; i++) {
        VertexData& vtx = out[made];
        vtx = VertexData{};
        vtx.posMtxIdx = r.defPosMtxIdx;
        std::memcpy(vtx.texMtxIdx, r.defTexMtxIdx, 8);
        if (vat.posMatIdx) {
            if (at >= end) return made;
            vtx.posMtxIdx = *at++ & 0x3F;
        }
        if (g_skindbg && vtx.posMtxIdx < 64) {
            g_skin_used_rows |= (1ull << vtx.posMtxIdx);
            if (!(g_skin_loaded_rows & (1ull << vtx.posMtxIdx)))
                g_skin_used_missing |= (1ull << vtx.posMtxIdx);
        }
        for (int t = 0; t < 8; t++) {
            if (vat.texMatIdx[t]) {
                if (at >= end) return made;
                vtx.texMtxIdx[t] = *at++ & 0x3F;
            }
        }
        bool skip_position = false;
        vtx.has_pos = vat.posMask != VtxAttrMask::None;
        if (vtx.has_pos && !ReadVectorAttr(at, end, vat.posMask, vat.posType, vat.posShift, r.arrayBase[0],
                                           r.arrayStride[0], vat.posElements ? 3 : 2, vtx.pos, &skip_position))
            return made;
        if (vat.nrmMask != VtxAttrMask::None && r.need_normal) {
            vtx.has_norm = true;
            float nbt[9] = {};
            if (!ReadVectorAttr(at, end, vat.nrmMask, vat.nrmType, normal_shift[(uint8_t)vat.nrmType & 7],
                                r.arrayBase[1], r.arrayStride[1], vat.nrmElements && !nrm_idx3 ? 9 : 3, nbt))
                return made;
            if ((size_t)(end - at) < nrm_extra) return made;
            at += nrm_extra;
            std::memcpy(vtx.norm, nbt, sizeof(vtx.norm));
        } else {
            if ((size_t)(end - at) < nrm_bytes) return made;
            at += nrm_bytes;
        }
        if (vat.clrMask[0] != VtxAttrMask::None) {
            if (!ReadColorAttr(at, end, vat.clrMask[0], vat.clrType[0], r.arrayBase[2], r.arrayStride[2], vtx.color))
                return made;
            vtx.has_color = true;
        }
        if (vat.clrMask[1] != VtxAttrMask::None) {
            if (!ReadColorAttr(at, end, vat.clrMask[1], vat.clrType[1], r.arrayBase[3], r.arrayStride[3], vtx.color1))
                return made;
            vtx.has_color1 = true;
        }
        for (int t = 0; t < 8; ++t) {
            if (vat.texMask[t] == VtxAttrMask::None) continue;
            vtx.has_tex[t] = true;
            if (!ReadVectorAttr(at, end, vat.texMask[t], vat.texType[t], vat.texShift[t], r.arrayBase[4 + t],
                                r.arrayStride[4 + t], vat.texElements[t] ? 2 : 1, vtx.tex[t]))
                return made;
        }
        if (skip_position) continue;

        std::memcpy(vtx.raw_pos, vtx.pos, sizeof(vtx.raw_pos));
        std::memcpy(vtx.raw_norm, vtx.norm, sizeof(vtx.raw_norm));

        // Transform by the matrix captured at this draw's stream position (GX
        // 3x4). A lookup at render time would use whatever was written last.
        const float *m = nullptr, *n = nullptr;
        if (r.have_bank) {
            const uint32_t pb = (uint32_t)vtx.posMtxIdx * 4, nb = 3u * (vtx.posMtxIdx & 31);
            if (pb + 12 <= 256 && nb + 9 <= 96) { m = &r.pos_bank[pb]; n = &r.nrm_bank[nb]; }
        } else if (r.have_mtx) { m = r.pos_mtx; n = r.nrm_mtx; }
        if (m && vtx.has_pos) {
            const float x = vtx.pos[0], y = vtx.pos[1], z = vtx.pos[2];
            vtx.pos[0] = m[0]*x + m[1]*y + m[2]*z + m[3];
            vtx.pos[1] = m[4]*x + m[5]*y + m[6]*z + m[7];
            vtx.pos[2] = m[8]*x + m[9]*y + m[10]*z + m[11];
            if (vtx.has_norm) {
                const float a = vtx.norm[0], b = vtx.norm[1], c = vtx.norm[2];
                vtx.norm[0] = n[0]*a + n[1]*b + n[2]*c;
                vtx.norm[1] = n[3]*a + n[4]*b + n[5]*c;
                vtx.norm[2] = n[6]*a + n[7]*b + n[8]*c;
            }
            vtx.pre_xf = true;
        }
        ++made;
    }
    return made;
}

// A few threads that help the graphics thread with one list of jobs at a time.
class Helpers {
public:
    explicit Helpers(unsigned count) {
        for (unsigned i = 0; i < count; ++i) std::thread([this] { serve(); }).detach();
    }
    template <class F> void run(size_t jobs, F&& work) {
        struct Call { static void go(void* f, size_t i) { (*(std::remove_reference_t<F>*)f)(i); } };
        {
            std::lock_guard<std::mutex> lock(m_);
            work_ = &work; call_ = &Call::go; jobs_ = jobs; next_ = 0; ++round_;
        }
        wake_.notify_all();
        for (size_t i; (i = next_.fetch_add(1)) < jobs;) work(i);
        // Nobody may touch this list once we return.
        std::unique_lock<std::mutex> lock(m_);
        jobs_ = 0;
        idle_.wait(lock, [this] { return busy_ == 0; });
    }
private:
    void serve() {
        uint64_t seen = 0;
        std::unique_lock<std::mutex> lock(m_);
        for (;;) {
            wake_.wait(lock, [&] { return round_ != seen; });
            seen = round_;
            if (!jobs_) continue;
            ++busy_;
            const size_t jobs = jobs_;
            void* const work = work_;
            const auto call = call_;
            lock.unlock();
            for (size_t i; (i = next_.fetch_add(1)) < jobs;) call(work, i);
            lock.lock();
            if (--busy_ == 0) idle_.notify_one();
        }
    }
    std::mutex m_;
    std::condition_variable wake_, idle_;
    std::atomic<size_t> next_{0};
    size_t jobs_ = 0;
    unsigned busy_ = 0;
    uint64_t round_ = 0;
    void* work_ = nullptr;
    void (*call_)(void*, size_t) = nullptr;
};

void FifoParser::DecodeDraws(std::vector<GXCommand>& commands) {
    // Draws are independent once parsed. Each job fills one block.
    struct Job { size_t first, last; uint32_t vertices; };
    static thread_local std::vector<Job> jobs;
    jobs.clear();
    for (size_t i = 0; i < commands.size(); ++i) {
        const GXCommand& c = commands[i];
        if (c.type != GXCommandType::DrawPrimitive || !c.raw) continue;
        if (jobs.empty() || jobs.back().vertices + c.raw.count > kBlockVertices) jobs.push_back({i, i, 0});
        jobs.back().last = i;
        jobs.back().vertices += c.raw.count;
    }
    auto work = [&commands, list = jobs.data()](size_t j) {
        const Job& job = list[j];
        const std::shared_ptr<VertexData[]> block = TakeBlock(job.vertices);
        uint32_t used = 0;
        for (size_t i = job.first; i <= job.last; ++i) {
            GXCommand& c = commands[i];
            if (c.type != GXCommandType::DrawPrimitive || !c.raw) continue;
            c.vertices = {block.get() + used, DecodeDraw(c.raw, block.get() + used)};
            used += c.vertices.count;
            c.vertex_memory = block;
            c.raw = {};
        }
    };
    // The game, the renderer and this thread need a core each.
    static const unsigned spare = std::clamp((int)std::thread::hardware_concurrency() / 2 - 3, 0, 3);
    static Helpers* const helpers = spare ? new Helpers(spare) : nullptr;
    if (helpers && jobs.size() > 2 && !g_skindbg) helpers->run(jobs.size(), work);
    else for (size_t j = 0; j < jobs.size(); ++j) work(j);
}

void FifoParser::Parse(std::vector<uint8_t>& fifo, std::vector<GXCommand>& commands) {
    static bool skin_init = (g_skindbg = std::getenv("NWII_SKINDBG") != nullptr, true);
    (void)skin_init;
    if (g_skindbg) skin_report();
    size_t offset = 0;
    ParseStream(fifo, offset, commands, 0, nullptr);

    
    if (offset > 0 && offset <= fifo.size())
        fifo.erase(fifo.begin(), fifo.begin() + offset);
}

static void ParseStream(const std::vector<uint8_t>& fifo, size_t& offset, std::vector<GXCommand>& commands,
                        int depth, Bytes memory) {
    static const bool history = std::getenv("NWII_GXHISTORY") != nullptr;
    struct Entry { uint8_t op, head[8]; size_t span; };
    static Entry recent[24]{};
    static size_t written = 0;
    const size_t fifo_size = fifo.size();
    while (offset < fifo_size) {
        const size_t command_start = offset;
        uint8_t cmd = fifo[offset];

        if (cmd == 0x00) {
            
            offset++;
        } else if (cmd == 0x40) {
            
            if (offset + 9 > fifo_size) break;
            uint32_t dl_addr = Read32(fifo, offset + 1);
            uint32_t dl_size = Read32(fifo, offset + 5);
            // NWII_DLDBG: are we expanding the same lists over and over?
            static const bool dldbg = std::getenv("NWII_DLDBG") != nullptr;
            if (dldbg) {
                static std::map<uint64_t, uint32_t> hits;
                static auto t0 = std::chrono::steady_clock::now();
                hits[((uint64_t)dl_addr << 32) | dl_size]++;
                auto now = std::chrono::steady_clock::now();
                if (std::chrono::duration_cast<std::chrono::seconds>(now - t0).count() >= 2) {
                    t0 = now;
                    std::vector<std::pair<uint32_t, uint64_t>> top;
                    for (auto &kv : hits) top.push_back({kv.second, kv.first});
                    std::sort(top.rbegin(), top.rend());
                    printf("[DLDBG] distinct=%zu top:", hits.size());
                    for (size_t i = 0; i < top.size() && i < 5; i++)
                        printf(" %08X/%uB x%u", (uint32_t)(top[i].second >> 32),
                               (uint32_t)top[i].second, top[i].first);
                    printf("\n");
                    hits.clear();
                }
            }
            ExpandDisplayList(dl_addr, dl_size, commands, depth);
            offset += 9;
        } else if (cmd == 0x78) {
            // Seam RMW marker (not a real GP opcode). Native GX handlers own
            // only some bits of GEN_MODE / CMODE0 / CP 0x30; merging at call
            // time raced this parser and used a base value up to a frame
            // stale, clobbering the other fields (texgen counts, dither bits,
            // texture matrix indices). The merge happens here instead, at the
            // marker's position in the stream, so the base is always current.
            if (offset + 11 > fifo_size) break;
            uint8_t kind = fifo[offset + 1];
            uint8_t reg  = fifo[offset + 2];
            uint32_t mask = Read32(fifo, offset + 3);
            uint32_t val  = Read32(fifo, offset + 7);
            GXCommand c;
            c.reg = reg;
            if (kind == 0) {
                uint32_t merged = (parse_bp[reg] & ~mask) | (val & mask);
                merged = ParseBP(reg, merged);
                c.type = GXCommandType::BPRegister;
                c.val = merged;
            } else {
                uint32_t merged = (g_state.cp[reg] & ~mask) | (val & mask);
                g_state.cp[reg] = merged;
                ParseCP(reg, merged);
                c.type = GXCommandType::CPRegister;
                c.val = merged;
            }
            commands.push_back(std::move(c));
            offset += 11;
        } else if (cmd == 0x48) {
            
            offset++;
        } else if (cmd == 0x20 || cmd == 0x28 || cmd == 0x30 || cmd == 0x38) {
            if (depth > 0) g_prof_dl_loadindx++;
            if (offset + 5 > fifo_size) break;
            uint32_t val = Read32(fifo, offset + 1);
            int array = 12 + (cmd - 0x20) / 8;
            uint32_t index = val >> 16;
            uint32_t xf_addr = val & 0xFFF;
            int num = ((val >> 12) & 0xF) + 1;
            if (nwii::runtime::g_mmu) {
                GXCommand c;
                c.type = GXCommandType::XFRegister;
                c.reg = xf_addr;
                c.length = num - 1;
                // LOAD_INDX marker for the DL cache: array/num/index packed so
                // a cache hit can re-read live matrix data.
                c.val = 0x80000000u | ((uint32_t)(array - 12) << 24) |
                        ((uint32_t)num << 16) | (index & 0xFFFF);
                c.payload.resize(num);
                uint32_t base = g_state.arrayBase[array] +
                                index * g_state.arrayStride[array];
                for (int i = 0; i < num; i++)
                    c.payload[i] = nwii::runtime::g_mmu->read_f32(base + i * 4);
                if (gx_trace()) {
                    static int ln = 0;
                    if (ln++ < 24) {
                        printf("[GXTRACE] LOAD_INDX arr=%d idx=%u xf=0x%03X n=%d base=0x%X stride=%u [",
                               array, index, xf_addr, num, base,
                               g_state.arrayStride[array]);
                        for (int i = 0; i < num && i < 8; i++)
                            printf("%.3f ", c.payload[i]);
                        printf("]\n");
                    }
                }
                if (g_skindbg && xf_addr < 0x100 && (xf_addr % 4) == 0)
                    g_skin_loaded_rows |= (1ull << (xf_addr / 4));
                ParseApplyMatrixWrite(xf_addr, c.payload);
                commands.push_back(std::move(c));
            }
            offset += 5;
        } else if (cmd == 0x61) {
            
            if (offset + 5 > fifo_size) break;
            uint8_t reg = fifo[offset + 1];
            uint32_t val = Read24(fifo, offset + 2);
            val = ParseBP(reg, val);

            GXCommand c;
            c.type = GXCommandType::BPRegister;
            c.reg = reg;
            c.val = val;
            commands.push_back(std::move(c));

            offset += 5;
        } else if (cmd == 0x08) {
            
            if (offset + 6 > fifo_size) break;
            uint8_t reg = fifo[offset + 1];
            uint32_t val = Read32(fifo, offset + 2);
            ParseCP(reg, val);

            GXCommand c;
            c.type = GXCommandType::CPRegister;
            c.reg = reg;
            c.val = val;
            commands.push_back(std::move(c));

            offset += 6;
        } else if (cmd == 0x10) {
            
            if (offset + 5 > fifo_size) break;
            uint16_t length = (fifo[offset + 1] << 8) | fifo[offset + 2];
            uint32_t total_size = 5 + ((length + 1) * 4);
            if (offset + total_size > fifo_size) break;

            GXCommand c;
            c.type = GXCommandType::XFRegister;
            c.length = length;
            c.reg = (fifo[offset + 3] << 8) | fifo[offset + 4];

            if (gx_trace() && c.reg >= 0x1020 && c.reg <= 0x1027) {
                static int xf_print_proj = 0;
                if (xf_print_proj++ < 5)
                    printf("[GXTRACE] XF proj load: len=%d reg=0x%04X\n", length, c.reg);
            }
            if (gx_trace() && c.reg < 0x100) {
                static int xf_print_mtx = 0;
                if (xf_print_mtx++ < 24)
                    printf("[GXTRACE] XF direct mtx: reg=0x%03X len=%d\n", c.reg, length + 1);
            }

            // NWII_XFDBG: is the game actually animating the colour-channel
            // material/ambient registers? (0x100a-0x1011). Runs in the parser
            // so it works headless, where the renderer never runs.
            static const bool xfdbg = std::getenv("NWII_XFDBG") != nullptr;
            if (xfdbg && c.reg >= 0x1009 && c.reg <= 0x1011) {
                static uint32_t last[9] = {0};
                static uint32_t changes[9] = {0};
                static uint64_t writes[9] = {0};
                static auto t0 = std::chrono::steady_clock::now();
                for (int i = 0; i <= length; i++) {
                    int r = c.reg + i - 0x1009;
                    if (r < 0 || r > 8) continue;
                    uint32_t v = Read32(fifo, offset + 5 + i * 4);
                    writes[r]++;
                    if (v != last[r]) { changes[r]++; last[r] = v; }
                }
                auto now = std::chrono::steady_clock::now();
                if (std::chrono::duration_cast<std::chrono::seconds>(now - t0).count() >= 1) {
                    t0 = now;
                    printf("[XFDBG] chan/mat regs (reg: writes/changes last):");
                    static const char* nm[9] = {"numchan","amb0","amb1","mat0","mat1",
                                                "cc0","cc1","ac0","ac1"};
                    for (int r = 0; r < 9; r++)
                        printf(" %s:%llu/%u=%08X", nm[r],
                               (unsigned long long)writes[r], changes[r], last[r]);
                    printf("\n");
                }
            }

            int num_floats = length + 1;
            c.payload.resize(num_floats);
            for (int i = 0; i < num_floats; ++i) {
                uint32_t val = Read32(fifo, offset + 5 + (i * 4));
                std::memcpy(&c.payload[i], &val, 4);
            }

            ParseApplyMatrixWrite(c.reg, c.payload);

            commands.push_back(std::move(c));

            offset += total_size;
        } else if (cmd >= 0x80 && cmd <= 0xBF) {
            
            if (offset + 3 > fifo_size) break;

            uint16_t vtx_count = (fifo[offset + 1] << 8) | fifo[offset + 2];
            uint8_t vat_idx = cmd & 0x07;

            VATSlot& vat = g_state.vat[vat_idx];

            // Vertex size is constant for a draw (every attribute is either
            // direct with a fixed byte width or a fixed 1/2-byte index), so
            // the payload length is known without touching the vertices.
            // Decode is deferred: frame-skip drops most draws, and decoding
            // only survivors is what keeps parse cost off the drain path.
            size_t vsize = VertexSize(vat);
            size_t need = 3 + (size_t)vtx_count * vsize;
            if (offset + need > fifo_size) {
                static const bool trace = std::getenv("NWII_GXSTALL") != nullptr;
                if (history && depth == 0 && need > 65536 && fifo_size - offset > 65536) {
                    static unsigned reports = 0;
                    static size_t previous_need = 0;
                    if (need != previous_need && reports++ < 6) {
                        previous_need = need;
                        printf("[GX history] stalled op=%02X count=%u stride=%zu need=%zu\n", cmd, vtx_count, vsize, need);
                        size_t n = written < 24 ? written : 24;
                        for (size_t j = n; j > 0; --j) {
                            const Entry& e = recent[(written - j) % 24];
                            printf("  op=%02X span=%zu head=", e.op, e.span);
                            for (size_t k = 0; k < 8 && k < e.span; ++k) printf(" %02X", e.head[k]);
                            printf("\n");
                        }
                    }
                }
                if (trace && fifo_size - offset > 65536) {
                    static unsigned reports = 0;
                    if (reports++ < 16)
                        printf("[GX stalled draw] op=%02X vat=%u count=%u stride=%zu need=%zu have=%zu "
                               "vcd=%08X/%08X vatA=%08X nbt=%u index3=%u\n",
                               cmd, vat_idx, vtx_count, vsize, need, fifo_size - offset,
                               g_state.cp[0x50], g_state.cp[0x60], g_state.cp[0x70 + vat_idx],
                               (unsigned)vat.nrmElements, (unsigned)vat.nrmIndex3);
                }
                break; // incomplete: wait for more
            }

            GXCommand c;
            c.type = GXCommandType::DrawPrimitive;
            c.prim_type = cmd & 0xF8;
            if (!memory) memory = std::make_shared<const std::vector<uint8_t>>(fifo);
            c.raw.state = SnapshotState(vat_idx);
            c.raw.memory = memory;
            c.raw.bytes = memory->data() + offset + 3;
            c.raw.size = (uint32_t)(need - 3);
            c.raw.count = vtx_count;
            c.raw.format = vat_idx;
            if (g_skindbg) {
                g_skin_draws_total++;
                if (vat.posMatIdx) g_skin_draws_pmidx++;
                if (g_state.defPosMtxIdx != 0) g_skin_defnz++;
                if (c.raw.state->have_mtx) g_skin_snapped++;
            }
            static const bool vatdbg = std::getenv("NWII_VATDBG") != nullptr;
            if (vatdbg) {
                // Compact VAT signature: does the computed vsize land the next
                // byte on a plausible opcode? If not, vsize is wrong.
                uint8_t nb = (offset + need < fifo_size) ? fifo[offset + need] : 0;
                bool good = (nb==0||nb==0x08||nb==0x10||nb==0x61||nb==0x40||nb==0x48||
                             (nb>=0x20&&nb<=0x38)||(nb>=0x80&&nb<=0xBF));
                uint32_t sig = (vat.posMatIdx?1:0) | ((uint32_t)vat.posType<<1) |
                    ((uint32_t)vat.posElements<<4) | ((uint32_t)vat.nrmMask<<5) |
                    ((uint32_t)vat.nrmType<<7) | ((uint32_t)vat.nrmElements<<10) |
                    ((uint32_t)vat.clrMask[0]<<11) | ((uint32_t)vat.clrType[0]<<13) |
                    ((uint32_t)vat.texMask[0]<<16) | ((uint32_t)vat.texType[0]<<18);
                static std::map<uint32_t,std::pair<uint64_t,uint64_t>> sigs; // sig->(count,badnext)
                auto& e = sigs[sig]; e.first++;
                if(!good){ e.second++;
                    // scan forward for the next plausible opcode to learn the
                    // TRUE payload size, vs our computed 'need'.
                    size_t scan=offset+3;
                    while(scan<fifo_size && scan<offset+3+(size_t)vtx_count*64){
                        uint8_t b=fifo[scan];
                        if(b==0||b==0x08||b==0x10||b==0x61||b==0x40||b==0x48||
                           (b>=0x20&&b<=0x38)||(b>=0x80&&b<=0xBF)) break;
                        scan++;
                    }
                    size_t actual_payload=scan-(offset+3);
                    static int shown=0;
                    if(shown++<30 && vtx_count>0)
                        printf("[SZERR] vtx_count=%u our_vsize=%zu our_need=%zu actual_payload=%zu actual_per_vtx=%.2f nextbyte=0x%02X\n",
                            vtx_count, VertexSize(vat), need-3, actual_payload,
                            (double)actual_payload/vtx_count, scan<fifo_size?fifo[scan]:0);
                }
                static auto t0=std::chrono::steady_clock::now();
                auto now=std::chrono::steady_clock::now();
                if (std::chrono::duration_cast<std::chrono::seconds>(now-t0).count()>=2){
                    t0=now;
                    printf("[VAT] sig(posMI,posT,posE,nrmM,nrmT,nrmE,clrM,clrT,texM,texT)=count/badnext vsize:\n");
                    for(auto&kv:sigs){uint32_t g=kv.first;
                        printf("  (%d,%d,%d,%d,%d,%d,%d,%d,%d,%d)=%llu/%llu sz=%zu\n",
                        g&1,(g>>1)&7,(g>>4)&1,(g>>5)&3,(g>>7)&7,(g>>10)&1,(g>>11)&3,(g>>13)&7,(g>>16)&3,(g>>18)&7,
                        (unsigned long long)kv.second.first,(unsigned long long)kv.second.second,VertexSize(vat));}
                    sigs.clear();
                }
            }
            g_prof_draws++;
            g_prof_draw_bytes += need;

            commands.push_back(std::move(c));
            offset += need;
        } else {
            g_prof_unknown++;
            // NWII_DESYNC: histogram the byte the parser can't recognise, plus
            // the 3 bytes before it (where the previous command over/under-ran).
            static const bool desync = std::getenv("NWII_DESYNC") != nullptr;
            if (desync) {
                static uint64_t hist[256] = {0};
                static auto t0 = std::chrono::steady_clock::now();
                hist[fifo[offset]]++;
                auto now = std::chrono::steady_clock::now();
                if (std::chrono::duration_cast<std::chrono::seconds>(now - t0).count() >= 2) {
                    t0 = now;
                    printf("[DESYNC] top unknown opcodes:");
                    for (int pass = 0; pass < 6; pass++) {
                        int bi = 0; uint64_t bv = 0;
                        for (int i = 0; i < 256; i++) if (hist[i] > bv) { bv = hist[i]; bi = i; }
                        if (!bv) break;
                        printf(" 0x%02X:%llu", bi, (unsigned long long)bv);
                        hist[bi] = 0;
                    }
                    printf("\n");
                    for (int i = 0; i < 256; i++) hist[i] = 0;
                }
            }
            offset++;
        }
        if (history && depth == 0 && cmd != 0 && offset > command_start) {
            Entry& e = recent[written++ % 24];
            e.op = cmd;
            e.span = offset - command_start;
            for (size_t k = 0; k < 8 && k < e.span; ++k) e.head[k] = fifo[command_start + k];
        }
    }
}

} 
