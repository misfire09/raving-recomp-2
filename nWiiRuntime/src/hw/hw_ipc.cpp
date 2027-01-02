#include "runtime/hw/hw.h"
#include "runtime/config.h"
#include "runtime/cpu_context.h"
#include <iostream>
#include <cstdlib>
#include <cstring>
#include <algorithm>
#include <deque>

namespace nwii::runtime {
    extern CPUContext* g_ctx_ptr;
    extern MMU* g_mmu;
    extern int g_ipc_interrupt_delay;
}

namespace nwii::runtime::hw {

static uint32_t ipc_arm_msg = 0;
static uint32_t ipc_arm_ctrl = 0;
static uint32_t ipc_ppc_ctrl = 0;
uint32_t ipc_ppc_msg = 0;

extern "C" int32_t handle_ios_ipc(nwii::runtime::CPUContext& ctx, uint32_t request_addr);

// IPC has two independently acknowledged notifications. Y2 acknowledges
// receipt of a command. Y1 exposes a completed reply through ARMMSG.
static std::deque<uint32_t> pending_replies;

static void update_ppc_interrupt() {
    const bool pending = (ipc_ppc_ctrl & 0x14u) == 0x14u ||
                         (ipc_ppc_ctrl & 0x22u) == 0x22u;
    if (!pending) {
        g_ipc_interrupt_delay = 0;
        clear_pi_interrupt(0x00004000);
    } else if (!(pi_intsr & 0x00004000) && g_ipc_interrupt_delay == 0) {
        g_ipc_interrupt_delay = 50;
    }
}

static uint32_t ipc_virtual_address(uint32_t a) {
    if (a < 0x01800000u) return a | 0x80000000u;
    if (a >= 0x10000000u && a < 0x14000000u)
        return (a & 0x03ffffffu) | 0x90000000u;
    if ((a & 0xf0000000u) == 0xc0000000u) return (a & 0x0fffffffu) | 0x80000000u;
    if ((a & 0xf0000000u) == 0xd0000000u) return (a & 0x0fffffffu) | 0x90000000u;
    return a;
}

static void publish_reply_if_ready() {
    if (!pending_replies.empty() && !(ipc_ppc_ctrl & 0x06)) {
        ipc_arm_msg = pending_replies.front() & 0x1fffffffu;
        pending_replies.pop_front();
        ipc_ppc_ctrl |= 0x04; // Y1
    }
    update_ppc_interrupt();
}

int32_t dispatch_ipc(CPUContext& ctx, uint32_t addr) {
    uint32_t virt = ipc_virtual_address(addr);
    return handle_ios_ipc(ctx, virt);
}

int32_t ipc_dispatch_request(CPUContext &ctx, uint32_t req_addr) {
    return dispatch_ipc(ctx, req_addr);
}

void hle_set_ipc_arm_msg(uint32_t req_addr) {
    ipc_post_reply(req_addr);
}

void ipc_post_reply(uint32_t req_addr) {
    uint32_t virt = ipc_virtual_address(req_addr);
    if (!g_mmu) return;
    uint32_t command = g_mmu->read32(virt);
    // IOS replies carry IPC_REPLY in the command field and the original
    // command in the fd field. The result is written by the device.
    if (command != 8) {
        g_mmu->write32(virt + 8, command);
        g_mmu->write32(virt, 8);
    }
    pending_replies.push_back(virt);
    publish_reply_if_ready();
}

void register_ipc(MMIODispatcher& dispatcher) {{
    dispatcher.register_region(0xCD000000, 0xCD00FFFF, 
        [](uint32_t addr) -> uint32_t {
            switch (addr & 0x00FFFFFF) {
            case 0x000000: return ipc_ppc_msg;
            case 0x000004: return ipc_ppc_ctrl;
            case 0x000008: return ipc_arm_msg;
            case 0x00000C: return ipc_arm_ctrl;
            default: return 0;
            }
        },
        [](uint32_t addr, uint32_t val) {
            switch (addr & 0x00FFFFFF) {
            case 0x000000: {
                ipc_ppc_msg = val;
                break;
            }
            case 0x000004: {
                ipc_ppc_ctrl = (ipc_ppc_ctrl & ~0x30u) | (val & 0x30u);
                // PPC writes one to acknowledge the corresponding flag.
                if (val & 0x04) ipc_ppc_ctrl &= ~0x04u;
                if (val & 0x02) ipc_ppc_ctrl &= ~0x02u;
                if (val & 0x01) {
                    if (!g_ctx_ptr) { update_ppc_interrupt(); break; }
                    uint32_t virt = ipc_virtual_address(ipc_ppc_msg);
                    int32_t result = ipc_dispatch_request(*g_ctx_ptr, ipc_ppc_msg);
                    // A pending device request still receives Y2, and gets
                    // its Y1 reply only when the device completes it.
                    ipc_ppc_ctrl |= 0x02; // Y2
                    if (result != -0x70000001) ipc_post_reply(virt);
                }
                publish_reply_if_ready();
                break;
            }

            case 0x00000C: {
                ipc_arm_ctrl &= ~(val & 0x03);
                update_ppc_interrupt();
                break;
            }
            } 
        }
    );
    dispatcher.register_region(0x0D000000, 0x0D00FFFF, 
        [&dispatcher](uint32_t a) { return dispatcher.read32(a | 0xC0000000); },
        [&dispatcher](uint32_t a, uint32_t v) { dispatcher.write32(a | 0xC0000000, v); }
    );
}}

} 
