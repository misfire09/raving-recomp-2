#include "runtime/pause.h"
#include "runtime/cpu_context.h"
#include "runtime/movie_audio.h"
#include <chrono>
#include <thread>

namespace nwii::runtime {
std::atomic<bool> g_game_paused{false};
void set_game_paused(bool paused) {
    if (g_game_paused.load() == paused) return;
    if (!paused) movie_resume();
    g_game_paused.store(paused);
}
void wait_while_paused(CPUContext& ctx) {
    const auto start = std::chrono::steady_clock::now();
    while (g_game_paused.load(std::memory_order_acquire) && ctx.is_running)
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    ctx.tb_start += std::chrono::steady_clock::now() - start;
}
}
