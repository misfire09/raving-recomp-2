#include "runtime/hw/hw.h"
#include "runtime/config.h"
#include "runtime/cpu_context.h"
#include <iostream>
#include <cstring>
#include <algorithm>
#include <mutex>
#include <vector>
#include <array>
#include <deque>
#include <cstdlib>
#include <cstdio>
#include <atomic>

namespace nwii::runtime {
    extern MMU* g_mmu;
    extern CPUContext *g_ctx_ptr;
    extern uint64_t get_os_time(); 
}

#include "runtime/event_scheduler.h"

namespace nwii::runtime::hw {

static uint16_t dsp_mbox_cpu_hi = 0;
static uint16_t dsp_mbox_cpu_lo = 0;
static uint16_t dsp_mbox_dsp_hi = 0x8071;
static uint16_t dsp_mbox_dsp_lo = 0xFEED;
static uint32_t ar_mmaddr = 0;
static uint32_t ar_araddr = 0;
static uint32_t ar_cnt = 0;
// DSPCSR bit layout (Dolphin UDSPControl): RES=0x0001, PIINT=0x0002,



static constexpr uint16_t CSR_INT_BITS = 0x00A8; 
static uint16_t dsp_control = 0x0800; 
static uint16_t ar_size = 0;    
static uint16_t ar_mode = 0;    
static uint16_t ar_refresh = 0; 



static void dsp_update_pi();
static bool dsp_mail_trace() {
    static const bool enabled = std::getenv("NWII_DSPTRACE") != nullptr;
    return enabled;
}
// DSP starts in ROM and accepts a command word followed by a parameter.
static bool dsp_rom = true;
static uint32_t dsp_rom_command = 0;
static uint32_t dsp_ucode_address = 0, dsp_ucode_size = 0;
static bool dsp_is_ax = false;
static uint32_t dsp_ucode_hash(uint32_t addr, uint32_t size) {
    if (!g_mmu || size > 0x10000 || !g_mmu->get_ptr(addr)) return 0;
    uint32_t h = 0;
    for (uint32_t i = 0; i < size; ++i) {
        h ^= g_mmu->read8(addr + i);
        h = (h << 3) | (h >> 29);
    }
    return h;
}
static void dsp_boot_complete() {
    if (!g_ctx_ptr) return;
    EventScheduler::get().schedule_after(g_ctx_ptr->tb_freq / 1000,
        [](CPUContext&, uint64_t) {
            dsp_mbox_dsp_hi = 0xDCD1;
            dsp_mbox_dsp_lo = 0;
            dsp_control |= 0x0080;
            dsp_update_pi();
        });
}



static void ar_dma_execute() {
    bool dir = (ar_cnt & 0x80000000) != 0;
    uint32_t count = ar_cnt & 0x7FFFFFFF;
    uint32_t mm = ar_mmaddr & 0x01FFFFFF;
    uint32_t ar_a = ar_araddr & 0x00FFFFFF;
    if (g_mmu && count > 0) {
        uint8_t *mem1 = nwii::runtime::g_mmu->mem1.data();
        uint8_t *mem2 = nwii::runtime::g_mmu->mem2.data();
        uint32_t mem1_size = nwii::runtime::g_mmu->mem1.size();
        uint32_t mem2_size = nwii::runtime::g_mmu->mem2.size();
        if (mm < mem1_size && ar_a < mem2_size) {
            uint32_t copy_count = std::min({count, mem1_size - mm, mem2_size - ar_a});
            if (!dir) std::memcpy(mem2 + ar_a, mem1 + mm, copy_count);
            else std::memcpy(mem1 + mm, mem2 + ar_a, copy_count);
        }
    }

    

    
    
    EventScheduler::get().schedule_after(
        (uint64_t)count / 2 + 64, [](CPUContext&, uint64_t) {
            ar_cnt = 0;
            dsp_control |= 0x0020;
            dsp_update_pi();
        });
}





static bool audio_trace_enabled();
static void audio_trace(char, uint32_t, uint32_t, uint32_t = 0, uint32_t = 0);
static uint32_t adma_addr = 0;      
static uint16_t adma_control = 0;   
static uint64_t s_adma_event_id = 0;
static std::mutex adma_mutex;
static std::array<int16_t, 64000> adma_ring{};
static size_t adma_read = 0, adma_size = 0;
static uint32_t adma_current = 0, adma_remaining = 0, adma_length = 0;
static uint64_t adma_last_tick = 0, adma_fraction = 0, adma_generation = 0;
// The hardware fetches 32 bytes at a time into its audio FIFO.
static std::array<int16_t, 16> adma_fifo{};
static unsigned adma_fifo_frame = 8;
size_t dsp_audio_ready() {
    std::lock_guard<std::mutex> lock(adma_mutex);
    return adma_size / 2;
}
size_t dsp_audio_pull(int16_t* out, size_t frames) {
    std::lock_guard<std::mutex> lock(adma_mutex);
    size_t samples = std::min(adma_size, frames * 2);
    for (size_t i = 0; i < samples; ++i)
        out[i] = adma_ring[(adma_read + i) % adma_ring.size()];
    adma_read = (adma_read + samples) % adma_ring.size();
    adma_size -= samples;
    return samples / 2;
}
// The guest must hand over the next buffer (AIInitDMA) before a new block can
// start. Real hardware never waits for that, but here the handler can run
// several milliseconds late, and starting anyway plays the previous 3 ms
// again. Hold the block instead, remember the time owed, and catch up as soon
// as the guest answers. The host queue covers the gap.
static bool adma_fresh = false;     // address written since the last block began
static bool adma_waiting = false;   // previous block finished, next not started
static bool adma_repeat = false;    // guest services AID without a new address
static bool adma_silent = false;    // block carries no new data
static uint64_t adma_wait_start = 0;
static uint32_t adma_owed = 0;
static std::atomic<uint32_t> stat_blocks{0}, stat_late{0}, stat_max_late_us{0},
    stat_silent{0}, stat_lost{0};

AudioDmaStats dsp_audio_take_stats() {
    AudioDmaStats r;
    r.blocks = stat_blocks.exchange(0);
    r.late = stat_late.exchange(0);
    r.max_late_us = stat_max_late_us.exchange(0);
    r.silent = stat_silent.exchange(0);
    r.lost_frames = stat_lost.exchange(0);
    std::lock_guard<std::mutex> lock(adma_mutex);
    r.backlog_frames = (uint32_t)(adma_size / 2);
    return r;
}

static bool adma_begin_block(uint64_t now, uint64_t tb_freq) {
    const bool unserviced = (dsp_control & 0x0008) != 0;
    if (!adma_fresh && !(adma_repeat && !unserviced)) {
        if (!adma_wait_start) adma_wait_start = now ? now : 1;
        // A guest that keeps acknowledging the interrupt but never supplies
        // an address wants the hardware's automatic reload.
        if (unserviced || now - adma_wait_start < tb_freq / 20) return false;
        adma_repeat = true;
    }
    if (adma_wait_start) {
        const uint32_t us = (uint32_t)((now - adma_wait_start) * 1000000 / tb_freq);
        ++stat_late;
        if (us > stat_max_late_us) stat_max_late_us = us;
    }
    adma_silent = !adma_fresh && dsp_is_ax;
    if (adma_silent) ++stat_silent;
    ++stat_blocks;
    adma_fresh = adma_waiting = false;
    adma_wait_start = 0;
    adma_remaining = 0;
    adma_current = adma_addr;
    adma_length = std::max(32u, (uint32_t)(adma_control & 0x7fff) * 32u);
    audio_trace('I', adma_current, adma_length, unserviced);
    dsp_control |= 0x0008;
    return true;
}

// Deliver the frames owed to the audio device.
static void adma_pump(uint64_t now, uint64_t tb_freq) {
    std::lock_guard<std::mutex> lock(adma_mutex);
    for (; adma_owed; --adma_owed) {
        if (adma_fifo_frame == 8) {
            if (adma_waiting && !adma_begin_block(now, tb_freq)) break;
            uint32_t p = (adma_current & 0x3fffffffu) + adma_remaining;
            for (unsigned j = 0; j < 16; ++j)
                adma_fifo[j] = adma_silent ? 0 : (int16_t)g_mmu->read16(p + 2 * j);
            adma_fifo_frame = 0;
            if (adma_remaining == 0 && audio_trace_enabled()) {
                uint32_t hash = 2166136261u;
                for (auto sample : adma_fifo)
                    hash = (hash ^ (uint16_t)sample) * 16777619u;
                audio_trace('F', adma_current, adma_length, 0, hash);
            }
            adma_remaining += 32;
            if (adma_remaining >= adma_length) {
                // Latch the next buffer as the final 32-byte block enters
                // the FIFO. The interrupt gives the game time to refill the
                // buffer just handed to the device.
                adma_waiting = true;
                adma_begin_block(now, tb_freq);
            }
        }
        if (adma_size + 2 > adma_ring.size()) {
            adma_read = (adma_read + 2) % adma_ring.size();
            adma_size -= 2;
        }
        size_t tail = (adma_read + adma_size) % adma_ring.size();
        adma_ring[tail] = adma_fifo[2 * adma_fifo_frame];
        adma_ring[(tail + 1) % adma_ring.size()] = adma_fifo[2 * adma_fifo_frame + 1];
        ++adma_fifo_frame;
        adma_size += 2;
    }
    dsp_update_pi();
}

static void adma_event_cb(CPUContext& ctx, uint64_t late) {
    if (!(adma_control & 0x8000) || !g_mmu) return;
    if (!adma_length) return;
    // AI buffers are commonly 96 frames (3 ms). Service DMA every 1 ms
    // so its completion interrupt can refill the next buffer in time.
    // Carry fractional samples across callbacks. The scheduler can run late
    // and reschedule from the current time, so whole-period counting loses time.
    (void)late;
    uint64_t now = ctx.read_timebase();
    uint64_t elapsed = now >= adma_last_tick ? now - adma_last_tick : 0;
    adma_last_tick = now;
    elapsed = std::min(elapsed, ctx.tb_freq / 4);
    uint64_t numerator = elapsed * 32000 + adma_fraction;
    adma_owed += (uint32_t)(numerator / ctx.tb_freq);
    adma_fraction = numerator % ctx.tb_freq;
    // Beyond the host queue's length the sound has already stopped. Paying
    // back more than that would only add delay.
    constexpr uint32_t max_owed = 4096;
    if (adma_owed > max_owed) {
        stat_lost += adma_owed - max_owed;
        adma_owed = max_owed;
    }
    static const bool trace = std::getenv("NWII_AXTRACE") != nullptr;
    if (trace) {
        static unsigned traces = 0;
        if (traces++ < 8)
            std::cout << "[AI DMA] source=" << std::hex << adma_current
                      << " control=" << adma_control << std::dec << " bytes=" << adma_length << "\n";
    }
    adma_pump(now, ctx.tb_freq);
}

// three DSP subsystem sources — Dolphin's (csr >> 1) & csr trick.
static void dsp_update_pi() {
    if ((dsp_control >> 1) & dsp_control & CSR_INT_BITS)
        trigger_pi_interrupt(0x40);
    else
        clear_pi_interrupt(0x40);
}





int dsp_pending_os_interrupt() {
    uint16_t pending = (dsp_control >> 1) & dsp_control & CSR_INT_BITS;
    if (pending & 0x0080) return 7; 
    if (pending & 0x0020) return 6; 
    if (pending & 0x0008) return 5; 
    return 7;
}



// Optional bounded trace of AX production and audio DMA consumption.
// Written at shutdown to the file named by NWII_AUDIO_TIMELINE.
struct AudioTraceEvent {
    uint64_t tick;
    uint32_t address, count, detail, hash;
    char kind;
};
static std::array<AudioTraceEvent, 32768> audio_trace_events{};
static size_t audio_trace_count = 0;
static bool audio_trace_enabled() {
    static const bool enabled = std::getenv("NWII_AUDIO_TIMELINE") != nullptr;
    return enabled;
}
static uint32_t audio_trace_hash(uint32_t address) {
    uint32_t h = 2166136261u;
    for (unsigned i = 0; i < 16; ++i)
        h = (h ^ g_mmu->read16(address + i * 2)) * 16777619u;
    return h;
}
static void audio_trace_dump() {
    const char* path = std::getenv("NWII_AUDIO_TIMELINE");
    if (!path || !*path || !audio_trace_count) return;
    FILE* f = std::fopen(path, "wb");
    if (!f) return;
    std::fprintf(f, "tick,kind,address,count,detail,hash\n");
    size_t n = std::min(audio_trace_count, audio_trace_events.size());
    size_t first = audio_trace_count > n ? audio_trace_count - n : 0;
    for (size_t i = first; i < audio_trace_count; ++i) {
        const auto& e = audio_trace_events[i % audio_trace_events.size()];
        std::fprintf(f, "%llu,%c,%08x,%u,%u,%08x\n",
            (unsigned long long)e.tick, e.kind, e.address, e.count, e.detail, e.hash);
    }
    std::fclose(f);
}
static void audio_trace(char kind, uint32_t address, uint32_t count,
                        uint32_t detail, uint32_t hash) {
    if (!audio_trace_enabled() || !g_ctx_ptr) return;
    static const bool registered = (std::atexit(audio_trace_dump), true);
    (void)registered;
    audio_trace_events[audio_trace_count++ % audio_trace_events.size()] =
        {g_ctx_ptr->read_timebase(), address & 0x3fffffffu, count, detail, hash, kind};
}

#include "ax_wii_hle.inc"
static std::deque<uint16_t> ax_pending;
static void ax_publish() {
    if (ax_pending.empty() || (dsp_mbox_dsp_hi & 0x8000)) return;
    dsp_mbox_dsp_hi = 0xDCD1;
    dsp_mbox_dsp_lo = ax_pending.front();
    ax_pending.pop_front();
    dsp_control |= 0x0080;
    dsp_update_pi();
}
static void ax_later() {
    if (!g_ctx_ptr) return;
    EventScheduler::get().schedule_after(std::max<uint64_t>(1, g_ctx_ptr->tb_freq / 10000),
        [](CPUContext&, uint64_t) { ax_publish(); });
}

void register_dsp(MMIODispatcher& dispatcher) {{
    dispatcher.register_region(0xCC005000, 0xCC0050FF,
        [](uint32_t addr) -> uint32_t {
            if (addr == 0xCC005000 || addr == 0xCC005002) return dsp_mbox_cpu_hi;
            if (addr == 0xCC005004) return dsp_mbox_dsp_hi;
            if (addr == 0xCC005006) {
                uint16_t val = dsp_mbox_dsp_lo;
                dsp_mbox_dsp_hi &= ~0x8000;

                
                
                dsp_control &= ~0x0080;
                dsp_update_pi();
                if (!ax_pending.empty()) ax_later();
                if (dsp_mail_trace())
                    std::cout << "[DSPm] mail read lo=0x" << std::hex << val
                              << " (hi was 0x" << (dsp_mbox_dsp_hi | 0x8000)
                              << ") csr=0x" << dsp_control << std::dec << "\n";
                return val;
            }
            if (addr == 0xCC005008 || addr == 0xCC00500A) return dsp_control;
            if (addr == 0xCC005012) return ar_size;

            
            if (addr == 0xCC005016) return ar_mode | 0x0001;
            if (addr == 0xCC00501A) return ar_refresh;
            if (addr == 0xCC005020) return ar_mmaddr;
            if (addr == 0xCC005024) return ar_araddr;
            if (addr == 0xCC005028) return ar_cnt;
            if (addr == 0xCC005030) return adma_addr >> 16;
            if (addr == 0xCC005032) return adma_addr & 0xFFFF;
            if (addr == 0xCC005036) return adma_control;
            if (addr == 0xCC00503A) {
                if (!(adma_control & 0x8000) || adma_length <= adma_remaining) return 0;
                return (adma_length - adma_remaining) / 32 - 1;
            }
            return 0;
        },
        [](uint32_t addr, uint32_t val) {
            static const bool artrace = std::getenv("NWII_ARTRACE") != nullptr;
            if (artrace && (addr & 0xFFF0) >= 0x5010 && (addr & 0xFFF0) < 0x5030)
                std::cout << "[ARw] 0x" << std::hex << (addr & 0xFFFF)
                          << " = 0x" << val << std::dec << "\n";
            if (addr == 0xCC005000 || addr == 0xCC005002) {
                
                // and speak the AX ucode protocol (Dolphin AXUCode::HandleMail):

                

                

                
                
                static uint16_t s_cpu_mail_hi = 0;
                static int s_ax_state = 0;
                static unsigned dsp_ax_words = 0;
                if (addr == 0xCC005000) s_cpu_mail_hi = val & 0xFFFF;
                dsp_mbox_cpu_hi = val & 0x7FFF;
                if (addr == 0xCC005002) {
                    uint32_t mail = ((uint32_t)s_cpu_mail_hi << 16) | (val & 0xFFFF);
                    if (dsp_rom) {
                        if (dsp_rom_command) {
                            uint32_t payload = mail;
                            uint16_t op = dsp_rom_command & 0xffff;
                            if (op == 0xA001) dsp_ucode_address = payload;
                            if (op == 0xA002) dsp_ucode_size = payload & 0xffff;
                            if (op == 0xD001) {
                                dsp_rom = false;
                                uint32_t hash = dsp_ucode_hash(dsp_ucode_address, dsp_ucode_size);
                                dsp_is_ax = hash == 0x347112bau;
                                if (static const bool ax_trace = std::getenv("NWII_AXTRACE") != nullptr; ax_trace)
                                    std::cout << "[DSP] microcode hash=" << std::hex << hash << std::dec << "\n";
                                dsp_boot_complete();
                            }
                            dsp_rom_command = 0;
                        } else if ((mail & 0xFFFF0000u) == 0x80F40000u ||
                                   (mail & 0xFFFF0000u) == 0x80F30000u) {
                            dsp_rom_command = mail;
                        }
                    } else {
                        auto reply = [](uint16_t lo) {
                            EventScheduler::get().schedule_after(
                                g_ctx_ptr->tb_freq / 1000, [lo](CPUContext&, uint64_t) {
                                    dsp_mbox_dsp_hi = 0xDCD1;
                                    dsp_mbox_dsp_lo = lo;
                                    dsp_control |= 0x0080;
                                    dsp_update_pi();
                                });
                        };
                        if (s_ax_state == 1) {
                            if (dsp_is_ax) {
                                int syncs = ax_wii::execute(mail, dsp_ax_words);
                                for (int i = 0; i < syncs; ++i) ax_pending.push_back(4);
                                ax_pending.push_back(2);
                                ax_later();
                            } else reply(2);
                            s_ax_state = 2;
                        } else if ((mail & 0xFFFF0000u) == 0xBABE0000u) {
                            dsp_ax_words = mail & 0xffff;
                            s_ax_state = 1;
                        } else if (mail == 0xCDD10003u && dsp_is_ax) {
                            s_ax_state = 0;
                        } else if (mail == 0xCDD10001u || mail == 0xCDD10000u) {
                            s_ax_state = 0;
                            reply(1);
                        } else { s_ax_state = 0; }
                    }
                }
                if (dsp_mail_trace())
                    std::cout << "[DSPm] cpu mail write @" << std::hex
                              << (addr & 0xFFFF) << " val=0x" << val
                              << " csr=0x" << dsp_control << std::dec << "\n";
            } else if (addr == 0xCC005004 || addr == 0xCC005006) {
                if (val & 0x8000) dsp_mbox_dsp_hi &= ~0x8000;
            } else if (addr == 0xCC005008 || addr == 0xCC00500A) {
                uint16_t val16 = val & 0xFFFF;
                if (dsp_mail_trace())
                    std::cout << "[DSPm] csr write val=0x" << std::hex
                              << (val & 0xFFFF) << " csr=0x" << dsp_control
                              << std::dec << "\n";

                
                if (val16 & 0x0008) audio_trace('K', adma_current, adma_length);
                uint16_t kept_ints = dsp_control & CSR_INT_BITS & ~val16;
                bool was_halted = (dsp_control & 0x0800) != 0;
                bool is_halted = (val16 & 0x0800) != 0;
                dsp_control = kept_ints | (val16 & ~(CSR_INT_BITS | 0x0001));

                

                
                
                if ((val16 & 0x0001) || (was_halted && !is_halted)) {
                    dsp_rom = true;
                    dsp_rom_command = 0;
                    dsp_is_ax = false;
                    ax_pending.clear();
                    dsp_mbox_dsp_hi = 0x8071;
                    dsp_mbox_dsp_lo = 0xFEED;
                }
                dsp_update_pi();
            } else if (addr == 0xCC005012) {
                ar_size = val & 0xFFFF;
            } else if (addr == 0xCC005016) {
                ar_mode = val & 0xFFFF;
            } else if (addr == 0xCC00501A) {
                ar_refresh = val & 0xFFFF;
            } else if (addr == 0xCC005030) {
                adma_addr = (adma_addr & 0x0000FFFF) | ((val & 0xFFFF) << 16);
            } else if (addr == 0xCC005032) {
                adma_addr = (adma_addr & 0xFFFF0000) | (val & 0xFFFF);
                adma_fresh = true;
                adma_repeat = false;
                audio_trace('W', adma_addr, adma_length);
            } else if (addr == 0xCC005036) {
                bool was_on = (adma_control & 0x8000) != 0;
                adma_control = val & 0xFFFF;
                if (!was_on && (adma_control & 0x8000)) {
                    adma_current = adma_addr;
                    adma_remaining = 0;
                    adma_length = std::max(32u, (uint32_t)(adma_control & 0x7fff) * 32u);
                    adma_fifo_frame = 8;
                    adma_fresh = adma_waiting = adma_repeat = adma_silent = false;
                    adma_wait_start = 0;
                    adma_owed = 0;
                    uint64_t generation = ++adma_generation;
                    // Enabling DMA latches the first buffer and signals AID.
                    // Give the guest the same small startup delay as hardware.
                    EventScheduler::get().schedule_after(std::max<uint64_t>(1, g_ctx_ptr->tb_freq / 337500),
                        [generation](CPUContext&, uint64_t) {
                            if (generation == adma_generation && (adma_control & 0x8000)) {
                                dsp_control |= 0x0008;
                                dsp_update_pi();
                            }
                        });
                    adma_last_tick = g_ctx_ptr->read_timebase();
                    adma_fraction = 0;
                    if (s_adma_event_id != 0) {
                        EventScheduler::get().cancel(s_adma_event_id);
                    }
                    s_adma_event_id = EventScheduler::get().schedule_recurring(g_ctx_ptr->tb_freq / 1000, adma_event_cb);
                } else if (was_on && (adma_control & 0x8000)) {
                    // AIInitDMA writes the length last. Resume a held block now.
                    if (adma_waiting && adma_fresh && adma_owed && g_mmu)
                        adma_pump(g_ctx_ptr->read_timebase(), g_ctx_ptr->tb_freq);
                } else if (was_on && !(adma_control & 0x8000)) {
                    ++adma_generation;
                    adma_fifo_frame = 8;
                    if (s_adma_event_id != 0) {
                        EventScheduler::get().cancel(s_adma_event_id);
                        s_adma_event_id = 0;
                    }
                }
            } else if (addr == 0xCC005020) {
                ar_mmaddr = val;
            } else if (addr == 0xCC005024) {
                ar_araddr = val;
            } else if (addr == 0xCC005028) {
                ar_cnt = val;
                ar_dma_execute();
            }
        },
        
        // (Dolphin DSP.cpp: MMADDR_H/L, ARADDR_H/L, CNT_H/L) and the SDK's

        

        
        [](uint32_t addr) -> uint16_t {
            if (addr == 0xCC005020) return (uint16_t)(ar_mmaddr >> 16);
            if (addr == 0xCC005022) return (uint16_t)ar_mmaddr;
            if (addr == 0xCC005024) return (uint16_t)(ar_araddr >> 16);
            if (addr == 0xCC005026) return (uint16_t)ar_araddr;
            if (addr == 0xCC005028) return (uint16_t)(ar_cnt >> 16);
            if (addr == 0xCC00502A) return (uint16_t)ar_cnt;
            return (uint16_t)MMIODispatcher::get().read32(addr);
        },
        [](uint32_t addr, uint16_t val) {
            static const bool artrace = std::getenv("NWII_ARTRACE") != nullptr;
            if (artrace && (addr & 0xFFFF) >= 0x5020 && (addr & 0xFFFF) < 0x5030)
                std::cout << "[ARw16] 0x" << std::hex << (addr & 0xFFFF)
                          << " = 0x" << val << std::dec << "\n";
            if      (addr == 0xCC005020) ar_mmaddr = (ar_mmaddr & 0x0000FFFF) | ((uint32_t)val << 16);
            else if (addr == 0xCC005022) ar_mmaddr = (ar_mmaddr & 0xFFFF0000) | val;
            else if (addr == 0xCC005024) ar_araddr = (ar_araddr & 0x0000FFFF) | ((uint32_t)val << 16);
            else if (addr == 0xCC005026) ar_araddr = (ar_araddr & 0xFFFF0000) | val;
            else if (addr == 0xCC005028) ar_cnt = (ar_cnt & 0x0000FFFF) | ((uint32_t)val << 16);
            else if (addr == 0xCC00502A) {
                ar_cnt = (ar_cnt & 0xFFFF0000) | val;
                ar_dma_execute();
            }
            else MMIODispatcher::get().write32(addr, val);
        }
    );
}}

void dsp_trigger_interrupt() {
    if (dsp_control & 0x0100) {
        dsp_control |= 0x0080;
        trigger_pi_interrupt(0x40);
    }
}

} 
