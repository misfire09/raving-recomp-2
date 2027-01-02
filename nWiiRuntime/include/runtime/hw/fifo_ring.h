#pragma once
#include <cstdint>

namespace nwii::runtime::hw {
// FIFO_END may be supplied as the last word of the ring. Hardware stores
// the address of the final 32-byte gather burst.
constexpr uint32_t fifo_burst_address(uint32_t address) {
    return address & 0x1FFFFFE0u; // as the game masks it: a display list can be recorded in either memory
}
static_assert(fifo_burst_address(0x9141B747u) == 0x1141B740u);

constexpr uint32_t fifo_next_burst(uint32_t current, uint32_t base, uint32_t end) {
    current = fifo_burst_address(current);
    base = fifo_burst_address(base);
    end = fifo_burst_address(end);
    return current == end ? base : current + 32u;
}
}
