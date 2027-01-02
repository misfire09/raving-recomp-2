
#include <map>
#include "runtime/lockstep.h"
#include <deque>
#include <memory>
#include "runtime/cpu_context.h"

namespace nwii::runtime { extern CPUContext *g_ctx_ptr; }

#include "runtime/gx/fifo_parser.h"
#include "runtime/gx/renderer.h"
#include "runtime/hw/hw.h"
#include "runtime/hw/fifo_ring.h"
#include "runtime/gx_state.h"
#include "runtime/cpu_context.h"
#include <iostream>
#include <cstdlib>
#include <cstdio>
#include <vector>
#include <mutex>
#include <iterator>
#include <chrono>
#include <cstring>
#include <array>
#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <thread>

using namespace nwii::runtime;
using namespace nwii::runtime::gx;

GXState nwii::runtime::gx::g_state = {};

static std::unique_ptr<nwii::runtime::gx::IRenderer> g_renderer = nullptr;
static void* g_window = nullptr;

void GX_SetWindow(void* window) { g_window = window; }

void GX_Init() {
    g_renderer = nwii::runtime::gx::IRenderer::Create();
    if (g_renderer) g_renderer->Initialize(nullptr);
}

namespace nwii::runtime {
    extern MMU* g_mmu;
}

std::mutex g_fifo_mutex;
static std::condition_variable g_fifo_ready;
static constexpr size_t kFifoChunk = 16384;
std::vector<uint8_t> g_hw_fifo;

// Display lists are read out of guest RAM when the FIFO is parsed, which is
// long after the game issued the call -- and the game double-buffers those
// buffers, so by then the bytes can already belong to the next frame. The
// GXCallDisplayList seam copies them at the moment of the call; the parser
// takes the copy when one exists.
static std::mutex g_dl_snap_mtx;
struct DLSnapshot {
    std::shared_ptr<std::vector<uint8_t>> bytes;
    std::shared_ptr<const std::vector<uint8_t>> mem1;
};
static std::map<uint64_t, std::deque<DLSnapshot>> g_dl_snap;
static size_t g_dl_pending_bytes = 0;
static size_t g_vertex_target_pending = 0;

namespace nwii::runtime {
static std::atomic<uint32_t> g_vertex_target_base{0};
struct ArrayBindingRecord {
    uint32_t base = 0, attr = 0, stride = 0, lr = 0;
    uint8_t sample[12] = {};
};
static std::mutex g_binding_mutex;
static std::array<ArrayBindingRecord, 8192> g_bindings{};
static size_t g_binding_count = 0;
void GX_TraceArrayBinding(uint32_t attr, uint32_t addr, uint32_t stride, uint32_t lr) {
    static const bool enabled = std::getenv("NWII_VERTEX_BIND_TRACE") != nullptr;
    if (!enabled || !nwii::runtime::g_mmu || attr < 9 || attr > 24) return;
    uint32_t base = addr & 0x3fffffffu;
    ArrayBindingRecord rec;
    rec.base = base; rec.attr = attr; rec.stride = stride; rec.lr = lr;
    const uint8_t* p = nwii::runtime::g_mmu->get_ptr(base);
    if (p && nwii::runtime::g_mmu->get_ptr(base + 11)) std::memcpy(rec.sample, p, 12);
    std::lock_guard<std::mutex> lock(g_binding_mutex);
    g_bindings[g_binding_count++ % g_bindings.size()] = rec;
}
static void ReportArrayBindings(uint32_t base) {
    static const bool enabled = std::getenv("NWII_VERTEX_BIND_TRACE") != nullptr;
    if (!enabled) return;
    std::lock_guard<std::mutex> lock(g_binding_mutex);
    size_t found = 0, available = std::min(g_binding_count, g_bindings.size());
    for (size_t i = 0; i < available && found < 6; ++i) {
        const auto& b = g_bindings[(g_binding_count - 1 - i) % g_bindings.size()];
        if (b.base != base) continue;
        ++found;
        std::fprintf(stderr, "[Vertex binding] base=%08x attr=%u stride=%u lr=%08x sample=", base, b.attr, b.stride, b.lr);
        for (uint8_t v : b.sample) std::fprintf(stderr, "%02x", v);
        std::fprintf(stderr, "\n");
    }
    if (!found) std::fprintf(stderr, "[Vertex binding] no matching SDK binding in last %zu records\n", available);
}
uint32_t GX_VertexTargetBase() { return g_vertex_target_base.load(); }
void GX_SetVertexTarget(uint32_t base) {
    if (!base || base > 0x01800000u - 8192u) return;
    uint32_t expected = 0;
    if (g_vertex_target_base.compare_exchange_strong(expected, base)) {
        std::fprintf(stderr, "[Vertex target selected] base=%08x\n", base);
        ReportArrayBindings(base);
    }
}
void GX_DL_Snapshot(uint32_t addr, uint32_t size) {
    if (!nwii::runtime::g_mmu || size == 0 || size > (8u << 20)) return;
    const uint32_t src = 0x80000000u | (addr & 0x03FFFFFFu);
    const uint8_t* p = nwii::runtime::g_mmu->get_ptr(src);
    if (!p || !nwii::runtime::g_mmu->get_ptr(src + size - 1)) p = nullptr;
    std::lock_guard<std::mutex> lk(g_dl_snap_mtx);
    auto& pending = g_dl_snap[((uint64_t)(addr & 0x03FFFFFF) << 24) ^ size];
    DLSnapshot snapshot;
    if (p && !pending.empty() && pending.back().bytes &&
        std::memcmp(pending.back().bytes->data(), p, size) == 0) {
        snapshot.bytes = pending.back().bytes;
    } else if (g_dl_pending_bytes + size <= (256u << 20)) {
        if (p) snapshot.bytes = std::make_shared<std::vector<uint8_t>>(p, p + size);
        else snapshot.bytes = std::make_shared<std::vector<uint8_t>>(size);
        if (!p) for (uint32_t i = 0; i < size; ++i)
            (*snapshot.bytes)[i] = nwii::runtime::g_mmu->read8(src + i);
    }
    // Optional trace of the indexed position array found in the previous run.
    // Store only the 8 KiB range needed for 8-bit indices at stride 12.
    static const char* trigger = std::getenv("NWII_VERTEX_TARGET_TRIGGER");
    static bool armed = false;
    static unsigned checks = 0;
    static std::shared_ptr<const std::vector<uint8_t>> previous;
    if (!armed && trigger && (++checks & 31) == 0) {
        if (FILE* f = std::fopen(trigger, "rb")) {
            std::fclose(f);
            armed = true;
            std::fprintf(stderr, "[Vertex target trace] armed\n");
        }
    }
    const uint32_t target_base = GX_VertexTargetBase();
    constexpr size_t target_size = 8192;
    if (armed && target_base && snapshot.bytes && g_vertex_target_pending < 4096) {
        const uint8_t* target = nwii::runtime::g_mmu->get_ptr(target_base);
        if (target && nwii::runtime::g_mmu->get_ptr(target_base + target_size - 1)) {
            if (!previous || std::memcmp(previous->data(), target, target_size) != 0)
                previous = std::make_shared<const std::vector<uint8_t>>(target, target + target_size);
            snapshot.mem1 = previous;
            ++g_vertex_target_pending;
        }
    }
    pending.push_back(std::move(snapshot));
    g_dl_pending_bytes += size;
}

bool GX_DL_FetchWithMemory(uint32_t addr, uint32_t size, std::vector<uint8_t>& out,
                           std::shared_ptr<const std::vector<uint8_t>>& mem1) {
    std::lock_guard<std::mutex> lk(g_dl_snap_mtx);
    auto it = g_dl_snap.find(((uint64_t)(addr & 0x03FFFFFF) << 24) ^ size);
    if (it == g_dl_snap.end() || it->second.empty()) return false;
    DLSnapshot snapshot = std::move(it->second.front());
    it->second.pop_front();
    g_dl_pending_bytes -= size;
    if (it->second.empty()) g_dl_snap.erase(it);
    mem1 = std::move(snapshot.mem1);
    if (mem1) --g_vertex_target_pending;
    if (!snapshot.bytes) return false;
    if (snapshot.bytes.use_count() == 1) out = std::move(*snapshot.bytes);
    else out = *snapshot.bytes;
    return true;
}

bool GX_DL_Fetch(uint32_t addr, uint32_t size, std::vector<uint8_t>& out) {
    std::shared_ptr<const std::vector<uint8_t>> unused;
    return GX_DL_FetchWithMemory(addr, size, out, unused);
}
} // namespace nwii::runtime


static std::vector<nwii::runtime::gx::GXCommand> s_carry;

uint64_t g_stat_frames = 0;
uint64_t g_stat_draws = 0;


uint64_t g_stat_parse_us = 0;
uint64_t g_stat_render_us = 0;

void GX_GetClearColor(unsigned char rgba[4]) {
    rgba[0] = (unsigned char)(g_state.clearAR & 0xFF);
    rgba[1] = (unsigned char)(g_state.clearGB >> 8);
    rgba[2] = (unsigned char)(g_state.clearGB & 0xFF);
    rgba[3] = (unsigned char)(g_state.clearAR >> 8);
}

void GX_GetXfb(uint32_t* addr, unsigned* w, unsigned* h, unsigned* stride) {
    *addr   = g_state.xfbAddr;
    *w      = g_state.xfbW;
    *h      = g_state.xfbH;
    *stride = g_state.xfbStride;
}

// Parse everything the guest has submitted. Returns true with a complete frame
// in `frame` once the guest has issued its display copy. The parser owns the CP
// state (vertex formats, arrays, matrix indices) and the renderer owns the BP
// and XF state, so this can run on its own thread beside Render().
// A dropped frame loses its geometry. Its screen copies would then hold only the
// background colour, which flashed on screen or replaced effect textures.
static void MarkSkippedCopy(nwii::runtime::gx::GXCommand& c) {
    if (c.type == nwii::runtime::gx::GXCommandType::BPRegister && c.reg == 0x52)
        c.val |= nwii::runtime::gx::kSkippedCopy;
}

static bool BuildGXFrame(std::vector<nwii::runtime::gx::GXCommand>& frame, bool decode_early) {

    
    
    static std::vector<uint8_t> s_parse_buf;
    static const char* capture_path = std::getenv("NWII_GXCAPTURE");
    static std::vector<uint8_t> capture(capture_path ? (2u << 20) : 0);
    static uint64_t capture_total = 0;
    static bool captured = false;
    static const bool flow = std::getenv("NWII_GXFLOW") != nullptr;
    static uint64_t flow_bytes = 0, flow_commands = 0, flow_draws = 0;
    static uint64_t flow_display = 0, flow_texture = 0;
    static uint32_t flow_copy_value = 0;
    {
        std::lock_guard<std::mutex> lock(g_fifo_mutex);
        if (!g_hw_fifo.empty()) {
            if (capture_path && !captured) {
                for (uint8_t b : g_hw_fifo) {
                    capture[capture_total % capture.size()] = b;
                    ++capture_total;
                }
            }
            if (flow) flow_bytes += g_hw_fifo.size();
            // Swap when possible so the guest never waits for a large copy.
            if (s_parse_buf.empty()) s_parse_buf.swap(g_hw_fifo);
            else s_parse_buf.insert(s_parse_buf.end(), g_hw_fifo.begin(),
                                    g_hw_fifo.end());
            g_hw_fifo.clear();
        }
    }
    if (flow) {
        static auto last = std::chrono::steady_clock::now();
        auto now = std::chrono::steady_clock::now();
        if (now - last >= std::chrono::seconds(3)) {
            last = now;
            std::cout << "[GX flow] bytes=" << flow_bytes << " commands=" << flow_commands
                      << " draws=" << flow_draws << " displayCopies=" << flow_display
                      << " textureCopies=" << flow_texture << " lastCopy=0x" << std::hex
                      << flow_copy_value << " head=";
            for (size_t i = 0; i < s_parse_buf.size() && i < 12; ++i)
                std::cout << " " << (unsigned)s_parse_buf[i];
            std::cout << std::dec << " remainder=" << s_parse_buf.size()
                      << " carry=" << s_carry.size() << " rendered=" << g_stat_frames
                      << "/" << g_stat_draws << std::endl;
            flow_bytes = flow_commands = flow_draws = flow_display = flow_texture = 0;
        }
    }
    if (s_parse_buf.empty()) return false;

    auto t0 = std::chrono::steady_clock::now();
    std::vector<nwii::runtime::gx::GXCommand> commands;
    nwii::runtime::gx::FifoParser::Parse(s_parse_buf, commands);
    // Indexed vertices are read from guest memory. Reading them now, close to
    // the submission, leaves less time for the game to reuse the buffers.
    if (decode_early)
        nwii::runtime::gx::FifoParser::DecodeDraws(commands);
    // Keep the raw stream around the first unusually large incomplete draw.
    if (capture_path && !captured && s_parse_buf.size() > 65536 &&
        s_parse_buf[0] >= 0x80 && s_parse_buf[0] <= 0xBF) {
        captured = true;
        FILE* f = std::fopen(capture_path, "wb");
        if (f) {
            size_t size = capture_total < capture.size() ? (size_t)capture_total : capture.size();
            size_t start = (size_t)((capture_total - size) % capture.size());
            size_t first = (size < capture.size() - start) ? size : capture.size() - start;
            std::fwrite(capture.data() + start, 1, first, f);
            std::fwrite(capture.data(), 1, size - first, f);
            std::fclose(f);
            std::cout << "[GX capture] total=" << capture_total << " size=" << size
                      << " pending=" << s_parse_buf.size() << " headOffset="
                      << (size >= s_parse_buf.size() ? size - s_parse_buf.size() : 0)
                      << std::endl;
        } else std::cerr << "[GX capture] Could not open output file\n";
    }
    if (flow) {
        flow_commands += commands.size();
        for (const auto& c : commands) {
            if (c.type == nwii::runtime::gx::GXCommandType::DrawPrimitive) ++flow_draws;
            if (c.type == nwii::runtime::gx::GXCommandType::BPRegister && c.reg == 0x52) {
                flow_copy_value = c.val;
                if (c.val & 0x4000) ++flow_display;
                else ++flow_texture;
            }
        }
    }
    auto t1 = std::chrono::steady_clock::now();
    g_stat_parse_us +=
        std::chrono::duration_cast<std::chrono::microseconds>(t1 - t0).count();

    static const bool s_sample = std::getenv("NWII_SAMPLE") != nullptr;
    if (s_sample && !s_parse_buf.empty()) {
        static size_t last_size = 0;
        static int stuck_ticks = 0, dumps = 0;
        if (s_parse_buf.size() == last_size) {
            if (++stuck_ticks == 60 && dumps < 8) {
                dumps++;
                stuck_ticks = 0;
                std::cout << "[GX] stalled remainder " << std::dec
                          << s_parse_buf.size() << " bytes, head:" << std::hex;
                for (size_t i = 0; i < s_parse_buf.size() && i < 24; i++)
                    std::cout << " " << (unsigned)s_parse_buf[i];
                std::cout << std::dec << "\n";
            }
        } else {
            last_size = s_parse_buf.size();
            stuck_ticks = 0;
        }
    }

    // A valid large primitive can exceed 4 MiB. Retain it until complete.
    if (s_parse_buf.size() > (16u << 20)) {
        std::cerr << "[GX] Invalid FIFO remainder exceeds maximum primitive size\n";
        s_parse_buf.clear();
    }

    

    // "sometimes only Press any button" frames. Dolphin has no such boundary

    
    
    s_carry.insert(s_carry.end(), std::make_move_iterator(commands.begin()),
                   std::make_move_iterator(commands.end()));

    int last_frame_end = -1;
    int prev_frame_end = -1; 
    for (size_t i = 0; i < s_carry.size(); ++i) {
        const auto &c = s_carry[i];
        if (c.type == nwii::runtime::gx::GXCommandType::BPRegister &&
            c.reg == 0x52 && (c.val & 0x4000)) {
            prev_frame_end = last_frame_end;
            last_frame_end = (int)i;
        }
    }
    if (last_frame_end < 0)
        return false;

    

    

    

    frame.clear();
    frame.reserve(s_carry.size());
    for (int i = 0; i <= last_frame_end; ++i) {
        auto &c = s_carry[i];
        if (i <= prev_frame_end &&
            c.type == nwii::runtime::gx::GXCommandType::DrawPrimitive)
            continue; 
        if (i <= prev_frame_end) MarkSkippedCopy(c);
        frame.push_back(std::move(c));
    }
    s_carry.erase(s_carry.begin(), s_carry.begin() + last_frame_end + 1);

    // NWII_FRAMESIG: per-frame signature (draw count + TEV colour/konst regs
    // + alpha test). If the WARNING "press" blink exists in our command
    // stream, some field here must alternate between frames.
    static const bool framesig = std::getenv("NWII_FRAMESIG") != nullptr;
    if (framesig && g_stat_frames < 240) {
        size_t draws = 0, verts = 0;
        for (const auto &c : frame)
            if (c.type == nwii::runtime::gx::GXCommandType::DrawPrimitive) {
                draws++;
                verts += c.raw ? c.raw.count : c.vertices.size();
            }
        // Sampled hash of guest MEM1: distinguishes "game logic frozen" from
        // "logic running but the screen is legitimately static".
        uint32_t ramsig = 0;
        if (nwii::runtime::g_mmu) {
            for (uint32_t a = 0x80003000; a < 0x81800000; a += 4096)
                ramsig = ramsig * 33 + nwii::runtime::g_mmu->read32(a);
        }
        // Hash the actual draw payloads and XF matrix payloads: counts alone
        // can't distinguish "static screen" from "animation we drop".
        uint32_t drawsig = 0, xfsig = 0;
        for (const auto &c : frame) {
            if (c.type == nwii::runtime::gx::GXCommandType::DrawPrimitive && c.raw)
                for (size_t i = 0; i < c.raw.size; i += 4)
                    drawsig = drawsig * 33 + c.raw.bytes[i];
            if (c.type == nwii::runtime::gx::GXCommandType::XFRegister)
                for (float f : c.payload) {
                    uint32_t u; std::memcpy(&u, &f, 4);
                    xfsig = xfsig * 33 + u;
                }
        }
        uint32_t tevsig = 0;
        for (int r = 0xE0; r <= 0xE7; r++) tevsig = tevsig * 33 + g_state.bp[r];
        std::cout << "[FRAMESIG] f=" << g_stat_frames << " draws=" << draws
                  << " verts=" << verts << " tev=" << std::hex << tevsig
                  << " draw=" << drawsig << " xf=" << xfsig
                  << " ram=" << ramsig
                  << " alpha=" << g_state.bp[0xF3] << " cmode=" << g_state.bp[0x41]
                  << std::dec << "\n";
    }

    ++g_stat_frames;
    // Decode only the surviving frame's draws (stale frames' draws were
    // dropped above and their vertices are never built).
    auto d0 = std::chrono::steady_clock::now();
    nwii::runtime::gx::FifoParser::DecodeDraws(frame);
    for (const auto &c : frame)
        if (c.type == nwii::runtime::gx::GXCommandType::DrawPrimitive) ++g_stat_draws;
    auto d1 = std::chrono::steady_clock::now();
    uint64_t decode_us =
        std::chrono::duration_cast<std::chrono::microseconds>(d1 - d0).count();
    g_stat_parse_us += decode_us;

    // [GXPROF]: once a second, split the drain cost by cause. Prints in
    // headless too (the [STAT] line is window-only), so the 3D-scene
    // bottleneck can be measured without a display.
    static const bool perf_stats = std::getenv("NWII_PERF_STATS") != nullptr;
    if (perf_stats) {
        namespace fp = nwii::runtime::gx;
        extern uint64_t g_prof_decode_us_accum;
        g_prof_decode_us_accum += decode_us;
        static auto last = std::chrono::steady_clock::now();
        auto now = std::chrono::steady_clock::now();
        if (std::chrono::duration_cast<std::chrono::seconds>(now - last).count() >= 2) {
            last = now;
            std::cout << "[GXPROF] parse+decode_ms=" << g_stat_parse_us / 1000
                      << " (decode_ms=" << g_prof_decode_us_accum / 1000 << ")"
                      << " draws_snap=" << fp::g_prof_draws
                      << " draw_bytes=" << fp::g_prof_draw_bytes
                      << " dl_calls=" << fp::g_prof_dl_calls
                      << " dl_bytes=" << fp::g_prof_dl_bytes
                      << " dl_ms=" << fp::g_prof_dl_us / 1000
                      << " snap_ms=" << fp::g_prof_snap_us / 1000
                      << " dl_loadindx=" << fp::g_prof_dl_loadindx
                      << " dl_hits=" << fp::g_prof_dl_hits
                      << " unknown=" << fp::g_prof_unknown
                      << " carry=" << s_carry.size()
                      << " buf=" << s_parse_buf.size() << "\n";
            g_prof_decode_us_accum = 0;
            fp::g_prof_draws = 0;
            fp::g_prof_draw_bytes = 0;
            fp::g_prof_dl_calls = 0;
            fp::g_prof_dl_bytes = 0;
            fp::g_prof_unknown = 0;
            fp::g_prof_dl_us = 0;
            fp::g_prof_snap_us = 0;
            fp::g_prof_dl_loadindx = 0;
            fp::g_prof_dl_hits = 0;
        }
    }

    return true;
}

static void RenderGXFrame(const std::vector<nwii::runtime::gx::GXCommand>& frame) {
    if (!g_window) return;
    if (!g_renderer) {
        g_renderer = nwii::runtime::gx::IRenderer::Create();
        g_renderer->Initialize(nullptr);
    }
    if (!g_renderer) return;
    auto r0 = std::chrono::steady_clock::now();
    g_renderer->Render(frame);
    auto r1 = std::chrono::steady_clock::now();
    g_stat_render_us +=
        std::chrono::duration_cast<std::chrono::microseconds>(r1 - r0).count();
}

// Frame hand-off from the parser thread to the thread that owns OpenGL.
static std::thread s_gx_worker;
static std::atomic<bool> s_gx_stop{false};
static std::mutex s_ready_mutex;
static std::vector<nwii::runtime::gx::GXCommand> s_ready_frame;
static bool s_ready = false;
static size_t s_ready_draws = 0;
static uint32_t s_arrivals = 0;
uint64_t g_stat_shown = 0, g_stat_dropped = 0, g_stat_held = 0;
uint64_t g_stat_intervals[5] = {}; // refreshes between new frames: 1, 2, 3, 4, more

static void GXWorker() {
    std::vector<nwii::runtime::gx::GXCommand> frame;
    while (!s_gx_stop.load(std::memory_order_relaxed)) {
        {
            // Take data in large pieces, or once a millisecond when it trickles.
            std::unique_lock<std::mutex> lock(g_fifo_mutex);
            g_fifo_ready.wait_for(lock, std::chrono::milliseconds(1), [] {
                return g_hw_fifo.size() >= kFifoChunk || s_gx_stop.load();
            });
        }
        if (!BuildGXFrame(frame, true)) continue;
        size_t draws = 0;
        for (const auto& c : frame)
            if (c.type == nwii::runtime::gx::GXCommandType::DrawPrimitive) ++draws;
        std::lock_guard<std::mutex> lock(s_ready_mutex);
        ++s_arrivals;
        if (s_ready) {
            // The last frame was never drawn. Keep its register writes, which
            // later frames depend on, and drop its geometry.
            ++g_stat_dropped;
            s_ready_frame.erase(std::remove_if(s_ready_frame.begin(), s_ready_frame.end(),
                [](const auto& c) { return c.type == nwii::runtime::gx::GXCommandType::DrawPrimitive; }),
                s_ready_frame.end());
            for (auto& c : s_ready_frame) MarkSkippedCopy(c);
            s_ready_frame.insert(s_ready_frame.end(), std::make_move_iterator(frame.begin()),
                                 std::make_move_iterator(frame.end()));
        } else {
            s_ready_frame.swap(frame);
        }
        s_ready = true;
        s_ready_draws = draws;
    }
}

void GX_StopWorker() {
    s_gx_stop = true;
    g_fifo_ready.notify_all();
    if (s_gx_worker.joinable()) s_gx_worker.join();
}

// Called once per display refresh.
void ProcessGXFifo() {
    static const bool threaded = std::getenv("NWII_NO_GX_THREAD") == nullptr;
    if (!threaded || !g_window) {
        std::vector<nwii::runtime::gx::GXCommand> frame;
        if (BuildGXFrame(frame, false)) { ++g_stat_shown; RenderGXFrame(frame); }
        return;
    }
    if (!s_gx_worker.joinable()) s_gx_worker = std::thread(GXWorker);

    // Scenes built for 30 fps finish near a refresh boundary, so frames would
    // alternate between one and three refreshes on screen. When the game runs
    // at half rate, hold an early frame so each one lasts at least two.
    static uint64_t tick = 0, last_shown = 0;
    static double cadence = 1.0;
    static std::vector<nwii::runtime::gx::GXCommand> frame;
    ++tick;
    {
        std::lock_guard<std::mutex> lock(s_ready_mutex);
        if (tick % 20 == 0) {
            cadence = s_arrivals ? 20.0 / s_arrivals : 60.0;
            s_arrivals = 0;
        }
        if (!s_ready) return;
        // Flat screens and video have few draws and are shown at once.
        if (tick - last_shown < 2 && cadence > 1.7 && cadence < 2.4 && s_ready_draws >= 50) {
            ++g_stat_held;
            return;
        }
        frame.swap(s_ready_frame);
        s_ready_frame.clear();
        s_ready = false;
    }
    const uint64_t interval = tick - last_shown;
    ++g_stat_intervals[interval < 5 ? interval - 1 : 4];
    last_shown = tick;
    ++g_stat_shown;
    RenderGXFrame(frame);
}

namespace nwii::runtime {

static inline void wgp_push(uint8_t b) {

    static const char* s_dump_path = std::getenv("NWII_GXDUMP");
    static const char* s_seg_path = std::getenv("NWII_WGSEG");
    if (s_dump_path) {
        static FILE* f = fopen(s_dump_path, "wb");
        static size_t n = 0;
        if (f && n < 4000000) {
            fputc(b, f);
            fflush(f);
            ++n;
        }
    }

    
    if (const char* segp = s_seg_path) {
        static FILE* sf = fopen(segp, "w");
        static uint64_t off = 0;
        static uint32_t last_pc = 0;
        extern CPUContext* g_ctx_ptr;
        uint32_t pc = g_ctx_ptr ? g_ctx_ptr->pc : 0;
        if (sf && pc != last_pc) {
            fprintf(sf, "%llx %x\n", (unsigned long long)off, pc);
            last_pc = pc;
        }
        ++off;
    }

    
    static const bool wgtrace = std::getenv("NWII_WGTRACE") != nullptr;
    if (wgtrace) {
        static int zeros = 0;
        static int logged = 0;
        static uint8_t prev = 0xFF;
        static int vcd_collect = 0;      
        static uint32_t vcd_val = 0;
        static uint8_t vcd_reg = 0;
        extern CPUContext* g_ctx_ptr;
        if (vcd_collect > 0) {
            vcd_val = (vcd_val << 8) | b;
            if (--vcd_collect == 0)
                std::cout << "[WGP] VCD 0x" << std::hex << (unsigned)vcd_reg
                          << " = 0x" << vcd_val << " lr=0x"
                          << (g_ctx_ptr ? g_ctx_ptr->lr : 0) << std::dec << "\n";
        } else if (prev == 0x08 && (b == 0x50 || b == 0x60) && g_ctx_ptr &&
                   (g_ctx_ptr->pc == 0x800bbbac)) {
            vcd_collect = 4; vcd_val = 0; vcd_reg = b;
        }
        prev = b;
        if (b == 0) {
            ++zeros;
        } else {
            if (zeros >= 24 && b >= 0x80 && logged < 16 && g_ctx_ptr) {
                std::cout << "[WGP] draw 0x" << std::hex << (unsigned)b
                          << " after " << std::dec << zeros << " zeros pc=0x"
                          << std::hex << g_ctx_ptr->pc << " lr=0x"
                          << g_ctx_ptr->lr << std::dec << "\n";
                ++logged;
            }
            zeros = 0;
        }
    }
    g_hw_fifo.push_back(b);
}





// A write-gather pipe transfers complete 32-byte bursts into the CPU FIFO.
// The command processor consumes that FIFO only while it is linked and reading.
// Only the guest CPU thread touches the gather pipe, so it needs no lock.
static std::array<uint8_t, 32> g_gather_bytes{};
static size_t g_gather_count = 0;

void GX_ResetGatherPipe() {
    g_gather_count = 0;
}

// The CP has already read these bytes from guest RAM. Do not send them back
// through the CPU write-gather pipe.
void GX_CP_Enqueue(const uint8_t* data, size_t size) {
    bool wake = false;
    {
        std::lock_guard<std::mutex> lock(g_fifo_mutex);
        const size_t before = g_hw_fifo.size();
        g_hw_fifo.insert(g_hw_fifo.end(), data, data + size);
        wake = before < kFifoChunk && g_hw_fifo.size() >= kFifoChunk;
    }
    if (wake) g_fifo_ready.notify_one();
}

static void wgp_write_value(uint64_t value, int bytes) {
    if (nwii::runtime::lockstep::on()) nwii::runtime::lockstep::gx_write(value, bytes);
    // Most writes only extend the current burst.
    if (g_gather_count + (size_t)bytes < g_gather_bytes.size()) {
        uint8_t* out = g_gather_bytes.data() + g_gather_count;
        if (bytes == 4) store_be32(out, (uint32_t)value);
        else if (bytes == 2) store_be16(out, (uint16_t)value);
        else if (bytes == 1) *out = (uint8_t)value;
        else store_be64(out, value);
        g_gather_count += (size_t)bytes;
        return;
    }
    uint32_t base, end, wptr;
    hw::pi_fifo_get(base, end, wptr);
    const bool recording = base == 0 && end == 0x04000000u;
    base = hw::fifo_burst_address(base);
    if (!recording) {
        end = hw::fifo_burst_address(end);
        wptr = hw::fifo_burst_address(wptr);
    }
    // The gather pipe retains partial bursts across FIFO register changes.
    // Decide the destination only when a complete burst is ready.
    bool valid_fifo = g_mmu && base && end >= base && wptr >= base && wptr <= end &&
        g_mmu->get_ptr(wptr) && g_mmu->get_ptr(wptr + 31);
    for (int shift = (bytes - 1) * 8; shift >= 0; shift -= 8) {
        g_gather_bytes[g_gather_count++] = (uint8_t)(value >> shift);
        if (g_gather_count != g_gather_bytes.size()) continue;
        static const bool pipe_check = std::getenv("NWII_GXPIPE_CHECK") != nullptr;
        if (pipe_check) {
            static unsigned matches = 0;
            const uint8_t color[] = {0x8d, 0x8d, 0x8d, 0xbb};
            for (size_t i = 0; i + 4 <= g_gather_bytes.size(); ++i) {
                if (std::memcmp(g_gather_bytes.data() + i, color, 4) == 0 && matches++ < 12) {
                    std::cout << "[GX producer] color at burst+" << i
                              << " wptr=0x" << std::hex << wptr
                              << " pc=0x" << (g_ctx_ptr ? g_ctx_ptr->pc : 0)
                              << " lr=0x" << (g_ctx_ptr ? g_ctx_ptr->lr : 0)
                              << std::dec << std::endl;
                    break;
                }
            }
        }
        g_gather_count = 0;
        if (recording) {
            // Display-list recording writes linearly into guest RAM while
            // the graphics FIFO is disconnected. Never enqueue these bytes.
            if (g_mmu && wptr < end && g_mmu->get_ptr(wptr) && g_mmu->get_ptr(wptr + 31)) {
                g_mmu->write_bytes(wptr, g_gather_bytes.data(), (uint32_t)g_gather_bytes.size());
                wptr += 32;
                hw::pi_fifo_set_wptr(wptr);
            } else {
                static bool warned = false;
                if (!warned) {
                    std::cerr << "[GX] Display-list recording exceeded guest RAM\n";
                    warned = true;
                }
            }
            continue;
        }
        if (!valid_fifo) {
            // Preserve early initialization commands in the same ordered stream.
            GX_CP_Enqueue(g_gather_bytes.data(), g_gather_bytes.size());
            continue;
        }
        g_mmu->write_bytes(wptr, g_gather_bytes.data(), (uint32_t)g_gather_bytes.size());
        wptr = hw::fifo_next_burst(wptr, base, end);
        hw::pi_fifo_set_wptr(wptr);
        hw::cp_gather_pipe_bursted();
        valid_fifo = g_mmu && base && end >= base && wptr >= base && wptr <= end &&
            g_mmu->get_ptr(wptr) && g_mmu->get_ptr(wptr + 31);
    }
}

void GX_WGPIPE_Write8(uint8_t val) { wgp_write_value(val, 1); }
void GX_WGPIPE_Write16(uint16_t val) { wgp_write_value(val, 2); }
void GX_WGPIPE_Write32(uint32_t val) { wgp_write_value(val, 4); }

void GX_WGPIPE_WriteF32(float val) {
    uint32_t bits;
    std::memcpy(&bits, &val, sizeof(bits));
    GX_WGPIPE_Write32(bits);
}

void GX_WGPIPE_WriteF64(double val) {
    uint64_t bits;
    std::memcpy(&bits, &val, sizeof(bits));
    wgp_write_value(bits, 8);
}

} 
uint64_t g_prof_decode_us_accum = 0;
