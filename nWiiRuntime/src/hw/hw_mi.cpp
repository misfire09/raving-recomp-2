#include "runtime/hw/hw.h"
#include "runtime/cpu_context.h"
#include <array>
#include <cstdlib>
#include <iostream>

namespace nwii::runtime {
extern CPUContext* g_ctx_ptr;
}

namespace nwii::runtime::hw {
namespace {
// Wii MI registers are 16 bits wide. Keep their values across reads and writes.
std::array<uint16_t, 0x800> mi_registers{};

bool mapped(uint32_t offset) {
    return (offset <= 0x10 && (offset % 2) == 0) ||
           (offset >= 0x1C && offset <= 0x24 && (offset % 2) == 0) ||
           (offset >= 0x32 && offset <= 0x5A && (offset % 2) == 0);
}

uint16_t read_mi16(uint32_t address) {
    uint32_t offset = address & 0xFFF;
    static const bool trace = std::getenv("NWII_MI_TRACE") != nullptr;
    static unsigned count = 0;
    if (trace && (offset == 0x4E || offset == 0x50) && count++ < 32) {
        std::cout << "[MI] read16 addr=0x" << std::hex << address;
        if (g_ctx_ptr) std::cout << " pc=0x" << g_ctx_ptr->pc << " lr=0x" << g_ctx_ptr->lr;
        std::cout << std::dec << '\n';
    }
    return mapped(offset) ? mi_registers[offset / 2] : 0;
}

void write_mi16(uint32_t address, uint16_t value) {
    uint32_t offset = address & 0xFFF;
    if (mapped(offset)) mi_registers[offset / 2] = value;
}
}

void register_mi(MMIODispatcher& dispatcher) {
    dispatcher.register_region(0xCC004000, 0xCC004FFF,
        [](uint32_t address) -> uint32_t {
            return (uint32_t(read_mi16(address)) << 16) | read_mi16(address + 2);
        },
        [](uint32_t address, uint32_t value) {
            write_mi16(address, uint16_t(value >> 16));
            write_mi16(address + 2, uint16_t(value));
        }, read_mi16, write_mi16);
}
}
