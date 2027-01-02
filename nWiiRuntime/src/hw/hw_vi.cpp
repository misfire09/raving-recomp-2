#include "runtime/hw/hw.h"
#include <cstdlib>
#include "runtime/config.h"
#include "runtime/cpu_context.h"
#include <iostream>
#include <cstring>
#include <algorithm>

namespace nwii::runtime::hw {

static uint32_t vi_dcr = 0;

uint32_t g_vi_top_field_base = 0;
uint32_t g_vi_btm_field_base = 0;


// bit15 of HI), bit28 = enable. Layout per Dolphin VideoInterface.h:

static uint32_t vi_di[4] = {0, 0, 0, 0};

static void vi_update_interrupt() {
    for (int i = 0; i < 4; ++i) {
        if (vi_di[i] & 0x80000000) {
            trigger_pi_interrupt(0x00000100);
            return;
        }
    }
    clear_pi_interrupt(0x00000100);
}

void vi_trigger_interrupt() {
    if (std::getenv("NWII_VITRACE")) {
        static int n = 0;
        if (n++ < 40) std::cout << "[VItrig] #" << std::dec << n << "\n";
    }

    

    
    vi_di[0] |= 0x80000000;
    vi_di[1] |= 0x80000000;
    // VI = PI_INTSR bit 8 = 0x00000100 (Dolphin ProcessorInterface
    
    trigger_pi_interrupt(0x00000100);
}

// XFB information is written as two 16-bit registers. POFF selects
// 32-byte address units and is shared by the top and bottom fields.
static uint32_t vi_xfb_top = 0, vi_xfb_bottom = 0;

static void update_xfb_addresses() {
    const unsigned shift = (vi_xfb_top & 0x10000000u) ? 5 : 0;
    g_vi_top_field_base = (vi_xfb_top & 0x00ffffffu) << shift;
    g_vi_btm_field_base = (vi_xfb_bottom & 0x00ffffffu) << shift;
}

static uint16_t read_vi16(uint32_t addr) {
    if (addr == 0xCC00202C) return (uint16_t)((nwii::runtime::get_os_time() / 64) % 313 + 1);
    if (addr == 0xCC00202E) return 1;
    if (addr == 0xCC002002) return (uint16_t)(vi_dcr | 1);
    if (addr == 0xCC00201C) return (uint16_t)(vi_xfb_top >> 16);
    if (addr == 0xCC00201E) return (uint16_t)vi_xfb_top;
    if (addr == 0xCC002024) return (uint16_t)(vi_xfb_bottom >> 16);
    if (addr == 0xCC002026) return (uint16_t)vi_xfb_bottom;
    if (addr >= 0xCC002030 && addr <= 0xCC00203C && (addr - 0xCC002030) % 4 == 0)
        return (uint16_t)(vi_di[(addr - 0xCC002030) / 4] >> 16);
    if (addr >= 0xCC002032 && addr <= 0xCC00203E && (addr - 0xCC002032) % 4 == 0)
        return (uint16_t)vi_di[(addr - 0xCC002032) / 4];
    return 0;
}

static void write_vi16(uint32_t addr, uint16_t val) {
    if (addr == 0xCC002002) {
        vi_dcr = val;
    } else if (addr == 0xCC00201C || addr == 0xCC002024) {
        uint32_t& raw = addr == 0xCC00201C ? vi_xfb_top : vi_xfb_bottom;
        raw = (raw & 0xffffu) | ((uint32_t)(val & 0x7fffu) << 16);
        if (val & 0x8000u) raw &= ~0x10000000u;
        update_xfb_addresses();
    } else if (addr == 0xCC00201E || addr == 0xCC002026) {
        uint32_t& raw = addr == 0xCC00201E ? vi_xfb_top : vi_xfb_bottom;
        raw = (raw & 0xffff0000u) | val;
        update_xfb_addresses();
        static const bool trace = std::getenv("NWII_VI_FB_TRACE") != nullptr;
        static unsigned n = 0;
        if (trace && (n++ < 16 || n % 300 == 0))
            fprintf(stderr, "[VI framebuffer] reg=%08x raw=%08x top=%08x bottom=%08x\n",
                    addr, raw, g_vi_top_field_base, g_vi_btm_field_base);
    } else if (addr >= 0xCC002030 && addr <= 0xCC00203C && (addr - 0xCC002030) % 4 == 0) {
        int idx = (addr - 0xCC002030) / 4;
        if ((val & 0x8000) == 0) vi_di[idx] &= ~0x80000000u;
        vi_di[idx] = (vi_di[idx] & 0x8000ffffu) | ((uint32_t)(val & 0x7fff) << 16);
        vi_update_interrupt();
    } else if (addr >= 0xCC002032 && addr <= 0xCC00203E && (addr - 0xCC002032) % 4 == 0) {
        int idx = (addr - 0xCC002032) / 4;
        vi_di[idx] = (vi_di[idx] & 0xffff0000u) | val;
    }
}

void register_vi(MMIODispatcher& dispatcher) {
    dispatcher.register_region(0xCC002000, 0xCC0020FF,
        [](uint32_t addr) -> uint32_t {
            return ((uint32_t)read_vi16(addr) << 16) | read_vi16(addr + 2);
        },
        [](uint32_t addr, uint32_t val) {
            write_vi16(addr, (uint16_t)(val >> 16));
            write_vi16(addr + 2, (uint16_t)val);
        },
        [](uint32_t addr) -> uint16_t { return read_vi16(addr); },
        [](uint32_t addr, uint16_t val) { write_vi16(addr, val); });
}

} 
