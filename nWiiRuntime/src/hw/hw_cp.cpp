#include "runtime/hw/hw.h"
#include "runtime/hw/fifo_ring.h"
#include "runtime/cpu_context.h"
#include <iostream>
#include <cstdlib>

namespace nwii::runtime {
extern CPUContext *g_ctx_ptr;
void GX_CP_Enqueue(const uint8_t* data, size_t size);
}

namespace nwii::runtime::hw {

static uint16_t g_cp_cr = 0;
static uint16_t g_cp_sr = 0;
static uint16_t g_cp_clear = 0;
static uint32_t g_cp_fifo_base = 0;
static uint32_t g_cp_fifo_end = 0;
static uint32_t g_cp_fifo_hi = 0;
static uint32_t g_cp_fifo_lo = 0;
static uint32_t g_cp_fifo_rw_dist = 0;
static uint32_t g_cp_fifo_wp = 0;
static uint32_t g_cp_fifo_rp = 0;

// lower address (Dolphin CommandProcessor: FIFO_BASE_LO=0x20, _HI=0x22).

static void write_reg32(uint32_t addr, uint32_t val, uint32_t& reg32) {
    if ((addr & 3) == 0) { 
        if (val > 0xFFFF) {
            reg32 = val;
        } else {
            reg32 = (reg32 & 0xFFFF0000) | (val & 0xFFFF);
        }
    } else if ((addr & 3) == 2) { 
        reg32 = (reg32 & 0xFFFF) | ((val & 0xFFFF) << 16);
    }
}

static void process_cp_fifo() {
    if (!g_ctx_ptr || !(g_cp_cr & 1)) return;
    const uint32_t base = fifo_burst_address(g_cp_fifo_base);
    const uint32_t end = fifo_burst_address(g_cp_fifo_end);
    const uint32_t wp = fifo_burst_address(g_cp_fifo_wp);
    uint32_t rp = fifo_burst_address(g_cp_fifo_rp);
    if (!base || end < base || rp < base || rp > end || wp < base || wp > end) return;

    const uint32_t start = rp;
    uint32_t drained = 0;
    // FIFO_END names the start of the final 32-byte burst.
    const uint32_t limit = end - base + 32;
    while (rp != wp && drained < limit) {
        uint32_t size = rp < wp ? wp - rp : end + 32 - rp;
        if (!size || size > limit - drained) break;
        const uint8_t* data = g_ctx_ptr->mmu.get_ptr(rp);
        if (!data || !g_ctx_ptr->mmu.get_ptr(rp + size - 1)) break;
        nwii::runtime::GX_CP_Enqueue(data, size);
        drained += size;
        rp += size;
        if (rp > end) rp = base;
    }
    g_cp_fifo_rp = rp;
    if (rp == wp) g_cp_fifo_rw_dist = 0;
    else if (g_cp_fifo_rw_dist >= drained) g_cp_fifo_rw_dist -= drained;
    static uint64_t calls = 0;
    static const bool trace = std::getenv("NWII_CPTRACE") != nullptr;
    if (drained && trace) {
        ++calls;
        if (calls <= 8 || calls % 32768 == 0)
            std::cout << "[CPFIFO] drained=" << std::dec << drained << " rp=0x"
                      << std::hex << start << "->0x" << rp << " wp=0x" << wp
                      << " base=0x" << base << " end=0x" << end << std::dec << "\n";
    }
}

void cp_gather_pipe_bursted() {
    static uint64_t bursts = 0;
    static const bool trace = std::getenv("NWII_CPTRACE") != nullptr;
    ++bursts;
    if (!(g_cp_cr & 0x10)) return;
    const uint32_t base = fifo_burst_address(g_cp_fifo_base);
    const uint32_t end = fifo_burst_address(g_cp_fifo_end);
    const uint32_t wp = fifo_burst_address(g_cp_fifo_wp);
    if (!base || end < base || wp < base || wp > end) return;
    g_cp_fifo_wp = fifo_next_burst(wp, base, end);
    static const bool pipe_check = std::getenv("NWII_GXPIPE_CHECK") != nullptr;
    if (pipe_check && (g_cp_cr & 1)) {
        uint32_t pi_base, pi_end, pi_wp;
        pi_fifo_get(pi_base, pi_end, pi_wp);
        static unsigned mismatches = 0;
        if ((fifo_burst_address(pi_wp) != g_cp_fifo_wp ||
             fifo_burst_address(pi_base) != base || fifo_burst_address(pi_end) != end)
            && mismatches++ < 16)
            std::cout << "[GX pointer mismatch] CP=" << std::hex << g_cp_fifo_wp
                      << " PI=" << pi_wp << " CP range=" << base << "-" << end
                      << " PI range=" << pi_base << "-" << pi_end << std::dec << std::endl;
    }
    if (trace && wp == end) {
        static unsigned wraps = 0;
        if (++wraps <= 4)
            std::cout << "[CP wrap] end=0x" << std::hex << end << " base=0x" << base
                      << " next=0x" << g_cp_fifo_wp << std::dec << "\n";
    }
    g_cp_fifo_rw_dist += 32;
    if (trace && (bursts <= 8 || bursts % 32768 == 0))
        std::cout << "[CP burst] n=" << std::dec << bursts << " wp=0x" << std::hex
                  << wp << "->0x" << g_cp_fifo_wp << " control=0x" << g_cp_cr
                  << std::dec << "\n";
    process_cp_fifo();
}

uint32_t cp_fifo_base_reg() { return g_cp_fifo_base; }

static int cp_debug_count = 0;
void register_cp(MMIODispatcher &dispatcher) {
    dispatcher.register_region(0xCC000000, 0xCC0000FF,
        [](uint32_t addr) -> uint32_t {
            switch (addr) {
                case 0xCC000000: return g_cp_sr;
                case 0xCC000002: return g_cp_cr;
                
                case 0xCC000020: return g_cp_fifo_base & 0xFFFF;
                case 0xCC000022: return g_cp_fifo_base >> 16;
                case 0xCC000024: return g_cp_fifo_end & 0xFFFF;
                case 0xCC000026: return g_cp_fifo_end >> 16;
                case 0xCC000028: return g_cp_fifo_hi & 0xFFFF;
                case 0xCC00002A: return g_cp_fifo_hi >> 16;
                case 0xCC00002C: return g_cp_fifo_lo & 0xFFFF;
                case 0xCC00002E: return g_cp_fifo_lo >> 16;
                case 0xCC000030: return g_cp_fifo_rw_dist & 0xFFFF;
                case 0xCC000032: return g_cp_fifo_rw_dist >> 16;
                case 0xCC000034: return g_cp_fifo_wp & 0xFFFF;
                case 0xCC000036: return g_cp_fifo_wp >> 16;
                case 0xCC000038: return g_cp_fifo_rp & 0xFFFF;
                case 0xCC00003A: return g_cp_fifo_rp >> 16;
            }
            return 0;
        },
        [](uint32_t addr, uint32_t val) {
            static const bool trace = std::getenv("NWII_CPTRACE") != nullptr;
            if (trace && cp_debug_count < 100 && ++cp_debug_count) std::cout << "[CP] write addr=" << std::hex << addr << " val=" << val << "\n";
            if (addr == 0xCC000000) { g_cp_sr = val; }
            else if (addr == 0xCC000002) { 
                g_cp_cr = val; 
                process_cp_fifo(); 
            }
            else if (addr == 0xCC000004) { g_cp_clear = val; }
            else if (addr >= 0xCC000020 && addr <= 0xCC000022) {
                write_reg32(addr, val, g_cp_fifo_base);
                g_cp_fifo_base = fifo_burst_address(g_cp_fifo_base);
            }
            else if (addr >= 0xCC000024 && addr <= 0xCC000026) {
                write_reg32(addr, val, g_cp_fifo_end);
                g_cp_fifo_end = fifo_burst_address(g_cp_fifo_end);
            }
            else if (addr >= 0xCC000028 && addr <= 0xCC00002A) { write_reg32(addr, val, g_cp_fifo_hi); }
            else if (addr >= 0xCC00002C && addr <= 0xCC00002E) { write_reg32(addr, val, g_cp_fifo_lo); }
            else if (addr >= 0xCC000030 && addr <= 0xCC000032) { write_reg32(addr, val, g_cp_fifo_rw_dist); }
            else if (addr >= 0xCC000034 && addr <= 0xCC000036) {
                write_reg32(addr, val, g_cp_fifo_wp);
                g_cp_fifo_wp = fifo_burst_address(g_cp_fifo_wp);

                if (addr == 0xCC000036 || val > 0xFFFF)
                    process_cp_fifo();
            }
            else if (addr >= 0xCC000038 && addr <= 0xCC00003A) {
                write_reg32(addr, val, g_cp_fifo_rp);
                g_cp_fifo_rp = fifo_burst_address(g_cp_fifo_rp);
            }
        }
    );
}

} 
