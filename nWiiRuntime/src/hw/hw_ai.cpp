#include "runtime/hw/hw.h"
#include <cstdint>

namespace nwii::runtime { uint64_t get_os_time(); }

namespace nwii::runtime::hw {
namespace {
constexpr uint32_t PSTAT = 0x01, INT_STATUS = 0x04, INT_MASK = 0x08;
constexpr uint32_t INT_VALID = 0x10, SC_RESET = 0x20, RATE_32K = 0x40;
uint32_t control = 0, volume = 0, sample_base = 0, interrupt_at = 0;
uint32_t last_count = 0;
uint64_t start_time = 0;

uint32_t sample_count() {
    if (!(control & PSTAT)) return sample_base;
    uint64_t elapsed = get_os_time() - start_time;
    return sample_base + (uint32_t)(elapsed * ((control & RATE_32K) ? 32 : 48) / 1000);
}

void update_interrupt() {
    uint32_t count = sample_count();
    uint32_t distance = interrupt_at - last_count;
    if ((control & PSTAT) && !(control & INT_VALID) && distance &&
        distance <= (uint32_t)(count - last_count)) control |= INT_STATUS;
    last_count = count;
    if ((control & INT_STATUS) && (control & INT_MASK)) trigger_pi_interrupt(0x20);
    else clear_pi_interrupt(0x20);
}

uint32_t read_ai(uint32_t addr) {
    update_interrupt();
    switch (addr & 0xff) {
    case 0: return control;
    case 4: return volume;
    case 8: return sample_count();
    case 12: return interrupt_at;
    default: return 0;
    }
}

void write_ai(uint32_t addr, uint32_t val) {
    update_interrupt();
    switch (addr & 0xff) {
    case 0: {
        uint32_t count = sample_count();
        uint32_t status = (val & INT_STATUS) ? 0 : (control & INT_STATUS);
        sample_base = (val & SC_RESET) ? 0 : count;
        last_count = sample_base;
        start_time = get_os_time();
        control = (val & ~(INT_STATUS | SC_RESET)) | status;
        break;
    }
    case 4: volume = val; break;
    case 8: break; // sample counter is read-only
    case 12: interrupt_at = val; last_count = sample_count(); break;
    default: break;
    }
    update_interrupt();
}
}

void register_ai(MMIODispatcher& dispatcher) {
    dispatcher.register_region(0xCC006C00, 0xCC006CFF, read_ai, write_ai);
    // Wii software accesses the same registers through the CD00 window.
    // Register before the broader IPC region.
    dispatcher.register_region(0xCD006C00, 0xCD006CFF, read_ai, write_ai);
}

void ai_update() { update_interrupt(); }
}
