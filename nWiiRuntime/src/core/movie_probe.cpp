#include "runtime/movie_probe.h"
#include "runtime/cpu_context.h"
#include "runtime/hw/hw.h"
#include <chrono>
#include <cstdio>
#include <cstdlib>

namespace nwii::runtime {
void movie_probe(CPUContext& ctx, unsigned event) {
    static const bool enabled = std::getenv("NWII_MOVIE_PROBE") != nullptr;
    if (!enabled) return;
    struct Movie { uint32_t address, decodes, ready, waiting, due, start, now; };
    static Movie movies[8] = {};
    static uint32_t busy = 0, busy_token = 0, paused = 0, notes = 0;
    static auto report = std::chrono::steady_clock::now();
    auto read = [&](uint32_t a) { return ctx.mmu.get_ptr(a) ? ctx.mmu.read32(a) : 0u; };
    auto slot = [&](uint32_t address) -> Movie& {
        for (auto& m : movies) if (m.address == address) return m;
        Movie* oldest = movies;
        for (auto& m : movies) if (!m.address || m.decodes + m.ready + m.waiting == 0) { oldest = &m; break; }
        *oldest = Movie{address};
        std::printf("[Movie] opened %08X %ux%u frames=%u rate=%u/%u flags=%08X tracks=%u\n", address,
                    read(address), read(address + 4), read(address + 8), read(address + 20),
                    read(address + 24), read(address + 32), read(address + 744));
        return *oldest;
    };
    switch (event) {
    case kMovieDecode: if (ctx.gpr[3]) ++slot(ctx.gpr[3]).decodes; break;
    case kMovieWait: {
        if (!ctx.gpr[31]) break;
        Movie& m = slot(ctx.gpr[31]);
        ctx.gpr[3] ? ++m.waiting : ++m.ready;
        m.start = read(ctx.gpr[31] + 616);
        m.now = ctx.gpr[30];
        break;
    }
    case kMovieBufferBusy: ++busy; busy_token = ctx.gpr[3]; break;
    case kMoviePlayerPaused: ++paused; break;
    case kMoviePause:
    case kMovieGoto:
        if (notes < 200 && ++notes)
            std::printf("[Movie] %s %08X value=%u frame=%u lr=%08X\n", event == kMoviePause ? "pause" : "go to",
                        ctx.gpr[3], ctx.gpr[4], read(ctx.gpr[3] + 12), ctx.lr);
        break;
    }
    const auto now = std::chrono::steady_clock::now();
    if (now - report < std::chrono::seconds(2)) return;
    report = now;
    for (auto& m : movies) {
        if (!m.address || m.decodes + m.ready + m.waiting == 0) continue;
        std::printf("[Movie] %08X %ux%u frame=%u/%u played=%u decodes=%u ready=%u waiting=%u start=%u now=%u "
                    "base=%u speed=%X paused=%u readError=%u skip=%u\n",
                    m.address, read(m.address), read(m.address + 4), read(m.address + 12), read(m.address + 8),
                    read(m.address + 600), m.decodes, m.ready, m.waiting, m.start, m.now, read(m.address + 620),
                    read(read(m.address + 752) + 108), read(m.address + 220), read(m.address + 28),
                    read(m.address + 760));
        m.decodes = m.ready = m.waiting = 0;
    }
    if (busy || paused)
        std::printf("[Movie] buffer busy=%u token=%X player paused=%u\n", busy, busy_token, paused);
    busy = paused = 0;
}
}
