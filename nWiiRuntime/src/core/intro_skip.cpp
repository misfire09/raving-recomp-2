#include "runtime/intro_skip.h"
#include "runtime/cpu_context.h"
#include "runtime/movie_audio.h"
#include "input/input_manager.h"
#include "../input/sources/mouse_keyboard_source.h"
#include <atomic>
#include <chrono>
#include <cctype>
#include <cstdlib>
#include <iostream>

namespace nwii::runtime {
namespace {
std::atomic<bool> skipping{false};
std::array<std::atomic<uint64_t>, 2> traced{};
std::atomic<bool> watch_sync{false};
std::array<std::atomic<unsigned>, 17> sync_events{};
}

namespace {
struct SchedulerAcquisition {
    uint32_t thread = 0;
    uint32_t interrupt_context = 0;
    uint32_t msr = 0;
    std::array<uint32_t, 6> callers{};
};
std::array<SchedulerAcquisition, 64> scheduler_acquisitions{};
unsigned scheduler_high_water = 0;
unsigned scheduler_after_skip = 0;

bool scheduler_stack_address(uint32_t address) {
    return (address >= 0x80000000 && address < 0x81800000 - 24) ||
           (address >= 0x90000000 && address < 0x94000000 - 24);
}

void print_scheduler_acquisition(unsigned depth, const SchedulerAcquisition& item) {
    std::cout << "[Scheduler lock] held depth=" << std::dec << depth
              << " thread=0x" << std::hex << item.thread
              << " interruptContext=0x" << item.interrupt_context
              << " msr=0x" << item.msr << " callers=";
    for (uint32_t caller : item.callers) {
        if (caller) std::cout << " 0x" << caller;
    }
    std::cout << std::dec << std::endl;
}
}

void scheduler_lock_trace(CPUContext& ctx, bool acquiring) {
    // Stack walking is diagnostic work and must not run on the normal audio path.
    static const bool enabled = std::getenv("NWII_SCHED_LOCK_TRACE") != nullptr;
    if (!enabled) return;
    uint32_t old_depth = ctx.gpr[31];
    if (acquiring) {
        if (old_depth >= scheduler_acquisitions.size()) return;
        auto& item = scheduler_acquisitions[old_depth];
        item = {};
        item.thread = ctx.mmu.read32(0x800000e4);
        item.interrupt_context = ctx.dispatch_saved_ctx;
        item.msr = ctx.msr;
        uint32_t sp = ctx.gpr[1];
        if (scheduler_stack_address(sp)) {
            item.callers[0] = ctx.mmu.read32(sp + 20);
            sp = ctx.mmu.read32(sp);
            for (unsigned i = 1; i < item.callers.size() && scheduler_stack_address(sp); ++i) {
                item.callers[i] = ctx.mmu.read32(sp + 4);
                uint32_t parent = ctx.mmu.read32(sp);
                if (parent <= sp || parent - sp > 0x100000) break;
                sp = parent;
            }
        }
        unsigned depth = old_depth + 1;
        if (depth > scheduler_high_water && depth <= 32) {
            scheduler_high_water = depth;
            if (depth > 1) print_scheduler_acquisition(depth, item);
        }
    } else if (old_depth > 0 && old_depth <= scheduler_acquisitions.size()) {
        scheduler_acquisitions[old_depth - 1] = {};
    }
    if (skipping.load(std::memory_order_relaxed) && scheduler_after_skip < 48) {
        ++scheduler_after_skip;
        std::cout << "[Scheduler lock] " << (acquiring ? "disable" : "enable")
                  << " " << std::dec << old_depth << " -> " << ctx.gpr[0]
                  << " thread=0x" << std::hex << ctx.mmu.read32(0x800000e4)
                  << " msr=0x" << ctx.msr << std::dec << std::endl;
    }
}

void scheduler_lock_snapshot(CPUContext& ctx) {
    static const bool enabled = std::getenv("NWII_SCHED_LOCK_TRACE") != nullptr;
    if (!enabled) return;
    uint32_t base = ctx.gpr[13];
    if (base < 0x80006790 || !ctx.mmu.get_ptr(base - 26520)) return;
    uint32_t depth = ctx.mmu.read32(base - 26520);
    std::cout << "[Scheduler lock] intro skip depth=" << std::dec << depth << std::endl;
    for (unsigned i = 0; i < depth && i < scheduler_acquisitions.size(); ++i)
        print_scheduler_acquisition(i + 1, scheduler_acquisitions[i]);
}

bool scene_transition_trace_active() {
    static const bool enabled = std::getenv("NWII_TRANSITION_TRACE") != nullptr;
    return enabled && skipping.load(std::memory_order_relaxed);
}

void scene_transition_trace(CPUContext& ctx, unsigned phase, const char* description) {
    if (!scene_transition_trace_active() || phase >= 15) return;
    static uint64_t calls[15]{};
    static uint32_t last_movie[15]{};
    static unsigned movie_changes[15]{};
    uint64_t n = ++calls[phase];
    uint32_t movie = phase == 14 ? ctx.gpr[31] : ctx.gpr[3];
    bool changed_movie = phase >= 12 && movie != last_movie[phase] && movie_changes[phase] < 24;
    if (changed_movie) { last_movie[phase] = movie; ++movie_changes[phase]; }
    if (n > 8 && n != 60 && n != 300 && n != 1200 && n != 3600 && !changed_movie) return;
    uint32_t sp = ctx.gpr[1], base = ctx.gpr[13];
    uint32_t saved = ctx.mmu.get_ptr(sp + 36) ? ctx.mmu.read32(sp + 36) : 0;
    uint32_t retrace = base >= 0x80006700 && ctx.mmu.get_ptr(base - 26196)
        ? ctx.mmu.read32(base - 26196) : 0;
    bool valid_movie = phase >= 12 &&
        ((movie >= 0x80000000 && movie <= 0x817ffcc0) ||
         (movie >= 0x90000000 && movie <= 0x93fffcc0)) &&
        ctx.mmu.get_ptr(movie + 0x32c);
    std::cout << "[Transition] " << description << " #" << std::dec << n
              << " lr=0x" << std::hex << ctx.lr << " stackLR=0x" << saved
              << " thread=0x" << ctx.mmu.read32(0x800000e4)
              << " retrace=0x" << retrace << " r3=0x" << ctx.gpr[3]
              << " r29=0x" << ctx.gpr[29] << " r30=0x" << ctx.gpr[30];
    if (valid_movie)
        std::cout << " movie=0x" << movie << " frame=0x" << ctx.mmu.read32(movie + 12)
                  << " frames=0x" << ctx.mmu.read32(movie + 8)
                  << " waitFlags=0x" << ctx.mmu.read32(movie + 760)
                  << " time=0x" << ctx.mmu.read32(movie + 616);
    std::cout << std::dec << std::endl;
}

void frame_sync_trace(CPUContext& ctx, unsigned phase, const char* description) {
    if (phase >= sync_events.size() || !watch_sync.load(std::memory_order_relaxed)) return;
    if (sync_events[phase].load(std::memory_order_relaxed) >= 8) {
        if (phase == 7) watch_sync.store(false, std::memory_order_relaxed);
        return;
    }
    unsigned n = sync_events[phase].fetch_add(1, std::memory_order_relaxed);
    if (n < 8) {
        uint32_t base = ctx.gpr[13];
        bool valid = base >= 0x80006678 && ctx.mmu.get_ptr(base - 26232) &&
                     ctx.mmu.get_ptr(base - 26196);
        uint32_t queue = valid ? ctx.mmu.read32(base - 26232) : 0;
        uint32_t tail = valid ? ctx.mmu.read32(base - 26228) : 0;
        uint32_t count = valid ? ctx.mmu.read32(base - 26196) : 0;
        bool sched_valid = base >= 0x80006790 && ctx.mmu.get_ptr(base - 26520) &&
                           ctx.mmu.get_ptr(base - 26512);
        uint32_t thread = ctx.mmu.read32(0x800000e4);
        bool thread_valid = thread && ctx.mmu.get_ptr(thread + 0x2e4);
        std::cout << "[Frame sync] " << description << " #" << std::dec << n + 1
                  << " skip=" << skipping.load(std::memory_order_relaxed)
                  << " pc=0x" << std::hex << ctx.pc << " lr=0x" << ctx.lr
                  << " msr=0x" << ctx.msr << " r13=0x" << base
                  << " count=0x" << count << " saved=0x" << ctx.gpr[30]
                  << " queue=0x" << queue << " tail=0x" << tail
                  << " thread=0x" << thread
                  << " context=0x" << ctx.mmu.read32(0x800000d4)
                  << " schedLock=0x" << (sched_valid ? ctx.mmu.read32(base - 26520) : 0)
                  << " ready=0x" << (sched_valid ? ctx.mmu.read32(base - 26512) : 0)
                  << " resched=0x" << (sched_valid ? ctx.mmu.read32(base - 26516) : 0)
                  << " state=0x" << (thread_valid ? ctx.mmu.read16(thread + 0x2c8) : 0)
                  << " waitq=0x" << (thread_valid ? ctx.mmu.read32(thread + 0x2dc) : 0)
                  << " next=0x" << (thread_valid ? ctx.mmu.read32(thread + 0x2e0) : 0)
                  << " r3=0x" << ctx.gpr[3] << " r4=0x" << ctx.gpr[4]
                  << " r5=0x" << ctx.gpr[5]
                  << std::dec << std::endl;
    }
    if (phase == 7) watch_sync.store(false, std::memory_order_relaxed);
}

void intro_trace(CPUContext& ctx, unsigned phase, const char* description) {
    // Watch the first retrace wait after each movie's scene handoff.
    if (phase == 68) {
        for (auto& event : sync_events) event.store(0, std::memory_order_relaxed);
        watch_sync.store(true, std::memory_order_relaxed);
    }
    if (!skipping.load(std::memory_order_relaxed) || phase >= 128) return;
    unsigned slot = phase / 64;
    uint64_t bit = uint64_t{1} << (phase % 64);
    if (traced[slot].fetch_or(bit, std::memory_order_relaxed) & bit) return;
    uint32_t base = ctx.gpr[13];
    uint32_t movie = ctx.mmu.read32(base - 0x5b7c);
    std::cout << "[Scene trace] " << description
              << " r3=0x" << std::hex << ctx.gpr[3]
              << " lr=0x" << ctx.lr
              << " mode=0x" << ctx.mmu.read32(base - 0x5b68)
              << " movie=0x" << movie
              << " r12=0x" << ctx.gpr[12]
              << " r29=0x" << ctx.gpr[29] << " r30=0x" << ctx.gpr[30]
              << " r31=0x" << ctx.gpr[31]
              << " tracks=0x" << (movie ? ctx.mmu.read32(movie + 0x2e8) : 0)
              << " table=0x" << (movie ? ctx.mmu.read32(movie + 0x2f0) : 0)
              << " frame=0x" << (movie ? ctx.mmu.read32(movie + 0xc) : 0)
              << std::dec << std::endl;
    
}

// Let the startup movie take its existing pause, fade and close path on A.
// Other movies and the game’s normal input handling remain unchanged.
bool intro_skip_requested(CPUContext& ctx) {
    static bool was_intro = false;
    static bool was_down = false;
    if (!ctx.mmu.get_ptr(ctx.gpr[13] - 0x5b68) ||
        !ctx.mmu.get_ptr(ctx.gpr[13] - 0x5b7c)) {
        was_intro = was_down = false;
        return false;
    }
    uint32_t mode = ctx.mmu.read32(ctx.gpr[13] - 0x5b68);
    uint32_t movie = ctx.mmu.read32(ctx.gpr[13] - 0x5b7c);
    // Identify the startup movie loop by its guest return sites. The movie
    // pathname varies by language, so it is not a reliable startup marker.
    bool is_intro = movie != 0 && mode == 0xfe &&
        (ctx.lr == 0x8025ca90 || ctx.lr == 0x8025d898);
    auto pad = input::InputManager::get().get_wiimote_state(0);
    bool down = pad.err == 0 && (pad.buttons & 0x0800) != 0;
    if (!is_intro) {
        was_intro = false;
        was_down = down;
        return false;
    }
    if (!was_intro) {
        was_intro = true;
        was_down = down;
        // Discard a keyboard A latched by an earlier safety screen.
        if (down) input::MouseKeyboardSource::acknowledge_a();
        return false;
    }
    bool skip = down && !was_down;
    was_down = down;
    if (!skip) return false;
    input::MouseKeyboardSource::acknowledge_a();
    scheduler_lock_snapshot(ctx);
    skipping.store(true, std::memory_order_relaxed);
    for (auto& slot : traced) slot.store(0, std::memory_order_relaxed);
    movie_stop();
    std::cout << "[Scene] A pressed, closing startup intro through game cleanup" << std::endl;
    return true;
}
}
