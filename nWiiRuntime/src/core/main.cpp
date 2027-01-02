#include "runtime/motion_actions.h"
#include "runtime/lockstep.h"
#include "runtime/own_copies.h"
#include "input/input_manager.h"
#include "input/active_device.h"
#include "input/sources/gamepad_source.h"
#include "input/sources/mouse_keyboard_source.h"
#include "input/sources/phone_source.h"
#include "input/sources/network_source.h"
#include "loader/loader.h"
#include "runtime/config.h"
#include "runtime/cpu_context.h"
#include "runtime/virtual_disc.h"
#include "runtime/movie_audio.h"
#include "runtime/texture_cache_gl.h"
#include "runtime/intro_skip.h"
#include "runtime/overlay.h"
#include "runtime/control_text.h"
#include "runtime/hud.h"
#include "runtime/presence.h"
#include "runtime/menu.h"
#include "runtime/pause.h"
#include "runtime/settings.h"
#include "online/session.h"
#include "online/stream_view.h"
#include "runtime/control_text.h"
#include "runtime/name_typing.h"
#include "runtime/native_math.h"
#include "runtime/game_log.h"
#include "runtime/program_cache.h"
#include "runtime/audio_pacer.h"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#define SDL_MAIN_HANDLED
#include <SDL.h>
#include <glad/glad.h>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <vector>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <psapi.h>

// Move only a console owned by this process. An existing shell stays put.
static void position_game_console() {
  // Clicking in a console pauses the program that writes to it. Turn that off.
  if (HANDLE input = GetStdHandle(STD_INPUT_HANDLE); input && input != INVALID_HANDLE_VALUE) {
    DWORD mode = 0;
    if (GetConsoleMode(input, &mode))
      SetConsoleMode(input, (mode & ~DWORD(ENABLE_QUICK_EDIT_MODE)) | ENABLE_EXTENDED_FLAGS);
  }
  DWORD processes[2]{};
  HWND console = GetConsoleWindow();
  if (!console || !IsWindowVisible(console) || GetConsoleProcessList(processes, 2) != 1)
    return;
  SDL_Rect bounds{};
  if (SDL_GetNumVideoDisplays() < 3 || SDL_GetDisplayBounds(2, &bounds) != 0)
    return;
  POINT point{bounds.x + 1, bounds.y + 1};
  HMONITOR monitor = MonitorFromPoint(point, MONITOR_DEFAULTTONULL);
  MONITORINFO info{};
  info.cbSize = sizeof(info);
  RECT rect{};
  if (!monitor || !GetMonitorInfoW(monitor, &info) || !GetWindowRect(console, &rect))
    return;
  int x = info.rcWork.left + ((info.rcWork.right - info.rcWork.left) - (rect.right - rect.left)) / 2;
  int y = info.rcWork.top + ((info.rcWork.bottom - info.rcWork.top) - (rect.bottom - rect.top)) / 2;
  SetWindowPos(console, nullptr, x, y, 0, 0, SWP_NOACTIVATE | SWP_NOZORDER | SWP_NOSIZE);
}
#endif

#include "runtime/gx_state.h"
namespace nwii::runtime::gx {
bool GetDisplayCopy(uint32_t address, uint32_t* framebuffer, int* width, int* height);
extern int g_picture_scale;
extern uint64_t g_stat_compiles, g_stat_compile_us, g_stat_batches;
void PrepareSavedShaders(void* window);
}
#include "runtime/hw/hw.h"

namespace nwii::runtime {
    namespace hw { extern uint32_t g_vi_top_field_base; }
}

namespace nwii::runtime {
uint32_t g_debug_pc = 0;
MMU *g_mmu = nullptr;
CPUContext *g_ctx_ptr = nullptr;

bool init(const char *config_path = "config.toml") {
  Config::get().load(config_path);
  hw::register_all_hw(MMIODispatcher::get());
  return true;
}
void shutdown() {}
} 

extern "C" void run_game(nwii::runtime::CPUContext &ctx);

void cpu_thread_func(nwii::runtime::CPUContext *ctx) {
  nwii::runtime::game_log::guard_stack();
  nwii::runtime::g_ctx_ptr = ctx;
  nwii::runtime::own_copies::wait_for_start(*ctx);
  std::cout << "[Thread] CPU Core started. pc=" << std::hex << ctx->pc << " is_running=" << ctx->is_running << std::endl;
  std::flush(std::cout);
  run_game(*ctx);

  
  
  if (!ctx->is_running) {
    std::cout << (nwii::runtime::game_log::stopped_itself()
                      ? "[Thread] CPU Core exited: the game's code could not go on, see [Exit] above."
                      : "[Thread] CPU Core exited: shutdown requested (window closed "
                        "or quit). NOT a crash.") << std::endl;
  } else {
    std::cout << "[Thread] CPU Core CRASHED (jumped to 0). Final PC: 0x"
              << std::hex << ctx->pc << ", LR: 0x" << ctx->lr << std::dec
              << std::endl;
    nwii::runtime::game_log::game_stopped(*ctx, "it jumped to address 0");
  }
}

// Opt-in performance report (NWII_PERF_SUMMARY). One line every five seconds,
// plus a sampled profile of guest code printed when the game closes.
struct PerfSummary {
  using Clock = std::chrono::steady_clock;
  int stuck_reports = 0, pause_reports = 0;
  uint64_t pause_compiles = 0, pause_compile_us = 0, report_batches = 0;
  explicit PerfSummary(nwii::runtime::CPUContext& context) : ctx(context) {
    if (!enabled) return;
    sampler = std::thread([this] {
      while (!stop.load(std::memory_order_relaxed)) {
        const uint32_t pc = ctx.pc;
        ++samples;
        // The scheduler's idle loop and the game's own wait for a retrace.
        if (pc == 0 || pc == 0x800B7D34 || pc == 0x800B7D44 || pc == 0x8023B594 ||
            pc == 0x8023B534 || pc == 0x800B8BC0) ++idle;
        else {
          if (profile.size() < 20000 || profile.count(pc)) ++profile[pc];
          std::lock_guard<std::mutex> lock(window_mutex);
          if (window.size() < 20000) ++window[pc];
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
      }
    });
  }
  ~PerfSummary() {
    if (!enabled) return;
    stop = true;
    sampler.join();
    std::vector<std::pair<uint32_t, uint32_t>> top;
    uint64_t total = 0;
    for (auto& entry : profile) { top.push_back({entry.second, entry.first}); total += entry.second; }
    std::sort(top.rbegin(), top.rend());
    std::cout << "[Guest profile] busy samples=" << total << std::endl;
    for (size_t i = 0; i < top.size() && i < 60; ++i)
      std::cout << "[Guest profile] 0x" << std::hex << top[i].second << std::dec
                << " " << top[i].first << std::endl;
  }
  void frame(Clock::time_point loop_start, Clock::time_point swap_start, Clock::time_point end) {
    if (!enabled) return;
    extern uint64_t g_stat_frames, g_stat_draws, g_stat_parse_us, g_stat_render_us;
    extern uint64_t g_stat_shown, g_stat_dropped, g_stat_held, g_stat_intervals[5];
    const double gap = ms(end - last_end), work = ms(swap_start - loop_start);
    last_end = end;
    ++frames;
    // A pause the player can see, and where the time went. At most 200 a session.
    if (gap > 80 && pause_reports++ < 200)
      std::printf("[Pause] %.0f ms: our drawing %.0f (window %.0f, controllers %.0f, menus and recording %.0f, shaders %llu, %.0f ms), driver and screen %.0f, game at %08X\n",
                  gap, work, ms(marks[0] - loop_start), ms(marks[1] - marks[0]), ms(swap_start - marks[2]), (unsigned long long)(nwii::runtime::gx::g_stat_compiles - pause_compiles),
                  (nwii::runtime::gx::g_stat_compile_us - pause_compile_us) / 1000.0, ms(end - swap_start), ctx.pc);
    pause_compiles = nwii::runtime::gx::g_stat_compiles;
    pause_compile_us = nwii::runtime::gx::g_stat_compile_us;
    if (gap > 20) ++slow;
    if (gap > max_gap) max_gap = gap;
    if (work > max_work) max_work = work;
    total_work += work;
    if (g_stat_shown == last_guest) ++repeated;
    else {
      picture_gaps.push_back((float)ms(end - last_picture));
      last_picture = end;
    }
    refresh_gaps.push_back((float)gap);
    last_guest = g_stat_shown;
    if (end - report < std::chrono::seconds(5)) return;
    {
      // The busiest places in the game's code during this window.
      std::unordered_map<uint32_t, uint32_t> recent;
      { std::lock_guard<std::mutex> lock(window_mutex); recent.swap(window); }
      std::vector<std::pair<uint32_t, uint32_t>> top;
      for (auto& entry : recent) top.push_back({entry.second, entry.first});
      std::sort(top.rbegin(), top.rend());
      std::printf("[Busy]");
      for (size_t n = 0; n < top.size() && n < 12; ++n) std::printf(" %08X:%u", top[n].second, top[n].first);
      std::printf("\n");
    }
    const uint64_t s = samples.exchange(0), i = idle.exchange(0);
    const uint64_t game = g_stat_frames - report_guest;
    // Stuck: working hard without a single frame. The stack is read while the game runs, so it is a hint.
    if (!game && s > i * 2 && stuck_reports++ < 10)
      std::printf("[Stuck] size=%08X callers%s\n", ctx.gpr[5], nwii::runtime::guest_callers(ctx).c_str());
    PROCESS_MEMORY_COUNTERS memory{sizeof(memory)};
    K32GetProcessMemoryInfo(GetCurrentProcess(), &memory, sizeof(memory));
    std::printf("[Memory] program=%zu MB level at %08X batches=%llu\n", memory.PagefileUsage >> 20,
                ctx.mmu.read32(0x8055FE98), (unsigned long long)(nwii::runtime::gx::g_stat_batches - report_batches));
    report_batches = nwii::runtime::gx::g_stat_batches;
    std::printf("[Perf] host=%u slow>20ms=%u maxGap=%.1f work=%.2f/%.1fms gameFrames=%llu "
                "repeats=%u draws=%llu parse=%.2f render=%.2fms/frame shaders=%llu/%.0fms guestBusy=%.0f%%\n",
                frames, slow, max_gap, total_work / frames, max_work, (unsigned long long)game,
                repeated, (unsigned long long)(g_stat_draws - report_draws),
                (g_stat_parse_us - report_parse) / 1000.0 / (game ? game : 1),
                (g_stat_render_us - report_render) / 1000.0 / (game ? game : 1),
                (unsigned long long)(nwii::runtime::gx::g_stat_compiles - report_compiles),
                (nwii::runtime::gx::g_stat_compile_us - report_compile_us) / 1000.0,
                s ? 100.0 - 100.0 * i / s : 0.0);
    std::printf("[Pacing] shown=%llu dropped=%llu held=%llu refreshes per frame: 1x%llu 2x%llu 3x%llu 4x%llu more x%llu\n",
                (unsigned long long)g_stat_shown, (unsigned long long)g_stat_dropped,
                (unsigned long long)g_stat_held, (unsigned long long)g_stat_intervals[0],
                (unsigned long long)g_stat_intervals[1], (unsigned long long)g_stat_intervals[2],
                (unsigned long long)g_stat_intervals[3], (unsigned long long)g_stat_intervals[4]);
    // Half, 95 and 99 of every 100 gaps were no longer than these.
    auto percent = [](std::vector<float>& gaps, double part) {
      if (gaps.empty()) return 0.f;
      const auto at = gaps.begin() + (size_t)(part * (gaps.size() - 1));
      std::nth_element(gaps.begin(), at, gaps.end());
      return *at;
    };
    std::printf("[Gaps] new picture p50/p95/p99=%.1f/%.1f/%.1fms refresh=%.1f/%.1f/%.1fms\n",
                percent(picture_gaps, .5), percent(picture_gaps, .95), percent(picture_gaps, .99),
                percent(refresh_gaps, .5), percent(refresh_gaps, .95), percent(refresh_gaps, .99));
    picture_gaps.clear(); refresh_gaps.clear();
    g_stat_shown = g_stat_held = 0; last_guest = 0;
    for (auto& n : g_stat_intervals) n = 0;
    std::fflush(stdout);
    frames = slow = repeated = 0;
    max_gap = max_work = total_work = 0;
    report_guest = g_stat_frames; report_draws = g_stat_draws;
    report_parse = g_stat_parse_us; report_render = g_stat_render_us;
    report_compiles = nwii::runtime::gx::g_stat_compiles;
    report_compile_us = nwii::runtime::gx::g_stat_compile_us;
    report = end;
  }
  Clock::time_point marks[3]{}; // window messages done, controllers read, game drawn
private:
  static double ms(Clock::duration d) { return std::chrono::duration<double, std::milli>(d).count(); }
  const bool enabled = std::getenv("NWII_PERF_SUMMARY") != nullptr;
  nwii::runtime::CPUContext& ctx;
  std::atomic<bool> stop{false};
  std::atomic<uint64_t> samples{0}, idle{0};
  std::unordered_map<uint32_t, uint32_t> profile, window;
  std::mutex window_mutex;
  std::vector<float> picture_gaps, refresh_gaps;
  Clock::time_point last_picture = Clock::now();
  std::thread sampler;
  Clock::time_point last_end = Clock::now(), report = last_end;
  unsigned frames = 0, slow = 0, repeated = 0;
  double max_gap = 0, max_work = 0, total_work = 0;
  uint64_t last_guest = 0, report_guest = 0, report_draws = 0, report_parse = 0,
           report_render = 0, report_compiles = 0, report_compile_us = 0;
};

// Opt-in contact sheets (NWII_SHEET_DIR): a small picture of the game every two
// seconds, 25 to an image. F9 marks the moment and takes eight more quickly.
class ContactSheet {
public:
  using Clock = std::chrono::steady_clock;
  void mark() {
    if (!dir) return;
    burst = 8;
    std::printf("[Sheet] F9 pressed at %.1fs, next picture %u\n", seconds(Clock::now()), taken + 1);
  }
  // Call after the picture has been drawn to the window.
  void frame(GLuint source, int w, int h) {
    if (!dir) return;
    collect();
    const auto now = Clock::now();
    const auto gap = burst ? std::chrono::milliseconds(130) : std::chrono::milliseconds(2000);
    if (pending || taken >= 1500 || now - last < gap) return;
    last = now;
    if (burst) --burst;
    if (!small_fb) {
      glGenFramebuffers(1, &small_fb); glGenRenderbuffers(1, &small_rb); glGenBuffers(1, &pbo);
      glBindRenderbuffer(GL_RENDERBUFFER, small_rb);
      glRenderbufferStorage(GL_RENDERBUFFER, GL_RGBA8, W, H);
      glBindFramebuffer(GL_DRAW_FRAMEBUFFER, small_fb);
      glFramebufferRenderbuffer(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, small_rb);
      glBindBuffer(GL_PIXEL_PACK_BUFFER, pbo);
      glBufferData(GL_PIXEL_PACK_BUFFER, W * H * 4, nullptr, GL_STREAM_READ);
      sheet.assign((size_t)W * H * Side * Side * 3, 0);
    }
    glBindFramebuffer(GL_READ_FRAMEBUFFER, source);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, small_fb);
    glBlitFramebuffer(0, 0, w, h, 0, 0, W, H, GL_COLOR_BUFFER_BIT, GL_LINEAR);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, small_fb);
    glBindBuffer(GL_PIXEL_PACK_BUFFER, pbo);
    glReadPixels(0, 0, W, H, GL_BGRA, GL_UNSIGNED_BYTE, nullptr);
    glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
    pending = true; age = 0; stamp = seconds(now);
  }
  void finish() {
    if (dir && taken % (Side * Side)) save();
    if (writer.joinable()) writer.join();
  }
private:
  static constexpr int W = 320, H = 240, Side = 5;
  double seconds(Clock::time_point t) const { return std::chrono::duration<double>(t - began).count(); }
  void collect() {
    if (!pending || ++age < 3) return; // by now the copy has finished
    pending = false;
    glBindBuffer(GL_PIXEL_PACK_BUFFER, pbo);
    if (const auto* p = (const uint8_t*)glMapBufferRange(GL_PIXEL_PACK_BUFFER, 0, W * H * 4, GL_MAP_READ_BIT)) {
      const int tile = taken % (Side * Side), tx = tile % Side, ty = Side - 1 - tile / Side;
      for (int y = 0; y < H; ++y)
        for (int x = 0; x < W; ++x)
          std::memcpy(&sheet[((size_t)(ty * H + y) * W * Side + tx * W + x) * 3], p + ((size_t)y * W + x) * 4, 3);
      glUnmapBuffer(GL_PIXEL_PACK_BUFFER);
      ++taken;
      std::printf("[Sheet] picture %u at %.1fs\n", taken, stamp);
      if (taken % (Side * Side) == 0) save();
    }
    glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
  }
  void save() {
    if (writer.joinable()) writer.join();
    char name[32];
    std::snprintf(name, sizeof(name), "sheet-%02u.bmp", (taken + Side * Side - 1) / (Side * Side));
    writer = std::thread([path = std::filesystem::path(dir) / name, pixels = sheet] {
      const uint32_t size = (uint32_t)pixels.size(), w = W * Side, h = H * Side;
      uint8_t head[54] = {'B', 'M'};
      auto put = [&](int at, uint32_t v) { for (int i = 0; i < 4; ++i) head[at + i] = (uint8_t)(v >> (8 * i)); };
      put(2, 54 + size); put(10, 54); put(14, 40); put(18, w); put(22, h);
      head[26] = 1; head[28] = 24; put(34, size);
      std::ofstream out(path, std::ios::binary);
      out.write((const char*)head, 54);
      out.write((const char*)pixels.data(), size);
    });
    std::fill(sheet.begin(), sheet.end(), (uint8_t)0);
  }
  const char* const dir = std::getenv("NWII_SHEET_DIR");
  const Clock::time_point began = Clock::now();
  Clock::time_point last{};
  GLuint small_fb = 0, small_rb = 0, pbo = 0;
  bool pending = false;
  int age = 0;
  unsigned burst = 0, taken = 0;
  double stamp = 0;
  std::vector<uint8_t> sheet;
  std::thread writer;
};


// Diagnostic: saves single frames that differ sharply from both neighbours.
class FlashFinder {
  const char* const dir = std::getenv("NWII_FLASH_DIR");
  struct Shot { std::vector<unsigned char> px; int w = 0, h = 0; };
  Shot shots[3];
  uint64_t frames = 0;
  int saved = 0;
  static double difference(const Shot& a, const Shot& b) {
    if (a.px.size() != b.px.size() || a.px.empty()) return 0;
    uint64_t sum = 0, n = 0;
    for (size_t i = 0; i + 3 < a.px.size(); i += 4 * 37)
      for (int k = 0; k < 3; ++k, ++n) sum += std::abs((int)a.px[i + k] - (int)b.px[i + k]);
    return n ? (double)sum / n : 0;
  }
  void save(const Shot& s, const std::string& name) {
    std::vector<unsigned char> flip(s.px.size());
    for (int y = 0; y < s.h; ++y) std::memcpy(&flip[(size_t)y * s.w * 4], &s.px[(size_t)(s.h - 1 - y) * s.w * 4], (size_t)s.w * 4);
    if (SDL_Surface* p = SDL_CreateRGBSurfaceFrom(flip.data(), s.w, s.h, 32, s.w * 4, 0xFF, 0xFF00, 0xFF0000, 0)) {
      SDL_SaveBMP(p, (std::string(dir) + "/" + name + ".bmp").c_str());
      SDL_FreeSurface(p);
    }
  }
public:
  void frame(int w, int h) {
    if (!dir || w <= 0 || h <= 0) return;
    std::swap(shots[0], shots[1]); std::swap(shots[1], shots[2]);
    Shot& now = shots[2];
    now.w = w; now.h = h; now.px.resize((size_t)w * h * 4);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
    glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, now.px.data());
    ++frames;
    const double in = difference(shots[0], shots[1]), out = difference(shots[1], shots[2]), around = difference(shots[0], shots[2]);
    if (in > 6 && out > 6 && around < 0.5 * std::min(in, out) && saved < 60) {
      std::printf("[Flash] frame=%llu change=%.1f back=%.1f around=%.1f\n", (unsigned long long)frames, in, out, around);
      const std::string n = std::to_string(1000 + saved++);
      save(shots[0], n + "a"); save(shots[1], n + "b"); save(shots[2], n + "c");
    }
  }
};

int main(int argc, char **argv) {
  SDL_SetMainReady();
  nwii::runtime::game_log::start();
  if (argc < 2) {
    std::cerr << "Usage: " << argv[0]
              << " <path_to_unpacked_game_dir> [config_path]\n";
    return 1;
  }

  const char *config_path = (argc >= 3) ? argv[2] : "config.toml";
  if (!nwii::runtime::init(config_path))
    return 1;
  nwii::runtime::Config::get().game_dir = argv[1];

  {
    using namespace nwii::runtime::input;
    auto& im = InputManager::get();
    int mode = nwii::runtime::Config::get().input_mode;
    switch (mode) {
    case 1: 
      std::cout << "[Input] Mode 1 (Bluetooth Wiimote) not implemented, "
                   "falling back to keyboard+mouse" << std::endl;
      im.add_source(std::make_unique<MouseKeyboardSource>());
      break;
    case 2: 
    case 3: 
    case 4: 
      im.add_source(std::make_unique<GamepadSource>());
      
      im.add_source(std::make_unique<MouseKeyboardSource>());
      break;
    case 5: 
      im.add_source(std::make_unique<PhoneSource>());
      im.add_source(std::make_unique<MouseKeyboardSource>());
      break;
    case 7: 
      std::cout << "[Input] Mode 7 (touch): using pointer-as-touch mapping"
                << std::endl;
      im.add_source(std::make_unique<MouseKeyboardSource>());
      break;
    case 6:
    default:
      im.add_source(std::make_unique<MouseKeyboardSource>());
      im.add_source(std::make_unique<GamepadSource>());
      break;
    }
  }

  nwii::runtime::input::InputManager::get().shape_controls = &nwii::runtime::shape_controls;
  // Last, so friends fill only the players that nobody here is using.
  if (!nwii::runtime::lockstep::on()) nwii::runtime::input::InputManager::get().add_source(
      std::make_unique<nwii::runtime::input::NetworkSource>());
  {
    char* base = SDL_GetBasePath();
    nwii::runtime::Settings::get().path = std::string(base ? base : "") + "settings.ini";
    nwii::runtime::program_cache::set_folder(std::string(base ? base : "") + "shader-cache");
    SDL_free(base);
    nwii::runtime::Settings::get().load();
  }

  const char *headless_env = std::getenv("NWII_HEADLESS");
  bool headless = headless_env && headless_env[0] == '1';

  SDL_Window* window = nullptr;
  SDL_GLContext gl_ctx = nullptr;
  SDL_AudioDeviceID audio_dev = 0;
  int audio_period = 0; // frames the device takes at a time
  GLuint efb_fbo = 0, efb_tex = 0, efb_depth_rbo = 0;
  GLuint xfb_tex = 0;

  if (!headless) {
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO | SDL_INIT_GAMECONTROLLER) < 0) {
      std::cerr << "SDL_Init failed: " << SDL_GetError() << "\n";
      return 1;
    }

#ifdef _WIN32
    position_game_console();
#endif
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 3);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);

    
    SDL_GL_SetAttribute(SDL_GL_RED_SIZE, 8);
    SDL_GL_SetAttribute(SDL_GL_GREEN_SIZE, 8);
    SDL_GL_SetAttribute(SDL_GL_BLUE_SIZE, 8);
    SDL_GL_SetAttribute(SDL_GL_ALPHA_SIZE, 8);
    SDL_GL_SetAttribute(SDL_GL_DEPTH_SIZE, 24);
    SDL_GL_SetAttribute(SDL_GL_STENCIL_SIZE, 8);
    SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);
    {
      SDL_DisplayMode dm;
      if (SDL_GetCurrentDisplayMode(0, &dm) == 0)
        std::cout << "[GL] display 0: " << dm.w << "x" << dm.h << " fmt="
                  << SDL_GetPixelFormatName(dm.format) << std::endl;
      else
        std::cerr << "[GL] no display mode: " << SDL_GetError()
                  << " (screen locked or no display attached?)" << std::endl;
    }
#ifdef __APPLE__

    
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_FLAGS,
                        SDL_GL_CONTEXT_FORWARD_COMPATIBLE_FLAG);
#endif
    bool use_gl = (nwii::runtime::Config::get().backend == nwii::runtime::Backend::OpenGL);
    uint32_t window_flags = SDL_WINDOW_SHOWN | SDL_WINDOW_RESIZABLE | SDL_WINDOW_ALLOW_HIGHDPI;
    if (use_gl) {
        window_flags |= SDL_WINDOW_OPENGL;
    } else {
#ifdef SDL_WINDOW_METAL
        window_flags |= SDL_WINDOW_METAL;
#endif
    }
    int window_position = SDL_GetNumVideoDisplays() >= 3
        ? SDL_WINDOWPOS_CENTERED_DISPLAY(2) : SDL_WINDOWPOS_CENTERED;
    // An optional desktop origin selects a specific display for local playtests.
    if (const char* origin = std::getenv("NWII_WINDOW_ORIGIN")) {
      int x = 0, y = 0, display = -1;
      if (std::sscanf(origin, "%d,%d", &x, &y) == 2) {
        for (int i = 0; i < SDL_GetNumVideoDisplays(); ++i) {
          SDL_Rect bounds{};
          if (SDL_GetDisplayBounds(i, &bounds) == 0) {
            std::cout << "[Display] index=" << i << " origin=" << bounds.x << "," << bounds.y
                      << " size=" << bounds.w << "x" << bounds.h << std::endl;
            if (bounds.x == x && bounds.y == y) display = i;
          }
        }
      }
      if (display < 0) {
        std::cerr << "[Display] requested origin not found: " << origin << std::endl;
        return 1;
      }
      window_position = SDL_WINDOWPOS_CENTERED_DISPLAY(display);
    }
    window = SDL_CreateWindow("Raving Recomp", window_position, window_position,
                              nwii::runtime::Config::get().window_width,
                              nwii::runtime::Config::get().window_height,
                              window_flags);
    if (!window) {
      std::cerr << "SDL_CreateWindow failed: " << SDL_GetError() << "\n";
      return 1;
    }

    
    if (std::getenv("NWII_WINDOW_ORIGIN")) {
      int display = SDL_GetWindowDisplayIndex(window);
      SDL_Rect bounds{};
      if (display >= 0 && SDL_GetDisplayBounds(display, &bounds) == 0)
        std::cout << "[Display] window index=" << display << " origin=" << bounds.x << "," << bounds.y << std::endl;
    }
    // The game draws its own pointer. Hide the desktop arrow over the window so
    // the player sees one pointer, not two.
    if (!std::getenv("NWII_SHOW_CURSOR")) SDL_ShowCursor(SDL_DISABLE);
    nwii::runtime::input::MouseKeyboardSource::track_window(window);
    extern void GX_SetWindow(void *);
    GX_SetWindow(window);
    if (use_gl) {
      gl_ctx = SDL_GL_CreateContext(window);
      if (!gl_ctx) {
        std::cerr << "SDL_GL_CreateContext failed: " << SDL_GetError() << "\n";
        return 1;
      }
      if (!gladLoadGLLoader((GLADloadproc)SDL_GL_GetProcAddress)) {
        std::cerr << "glad: failed to load GL functions\n";
        return 1;
      }
      // The renderer uses OpenGL 3.3 sampler objects and GLSL 330.
      if (!GLAD_GL_VERSION_3_3 || !glGenSamplers || !glBindSampler || !glSamplerParameteri) {
        std::cerr << "[GL] OpenGL 3.3 sampler support is required.\n";
        SDL_GL_DeleteContext(gl_ctx);
        SDL_DestroyWindow(window);
        SDL_Quit();
        return 1;
      }
      std::cout << "[GL] " << (const char *)glGetString(GL_RENDERER) << " | "
                << (const char *)glGetString(GL_VERSION) << std::endl;
      SDL_GL_SetSwapInterval(nwii::runtime::Config::get().enable_vsync ? 1 : 0);
      nwii::runtime::gx::PrepareSavedShaders(window);
    }
    
    glGenFramebuffers(1, &efb_fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, efb_fbo);
    glGenTextures(1, &efb_tex);
    glBindTexture(GL_TEXTURE_2D, efb_tex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 640, 480, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, efb_tex, 0);
    {

      
      glGenRenderbuffers(1, &efb_depth_rbo);
      glBindRenderbuffer(GL_RENDERBUFFER, efb_depth_rbo);
      glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT24, 640, 480);
      glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT,
                                GL_RENDERBUFFER, efb_depth_rbo);
    }
    {
      
      GLenum st = glCheckFramebufferStatus(GL_FRAMEBUFFER);
      std::cout << "[GL] EFB FBO status: 0x" << std::hex << st << std::dec
                << (st == GL_FRAMEBUFFER_COMPLETE ? " (complete)" : " (INCOMPLETE!)")
                << std::endl;
    }
    // The EFB persists between copies. Initialize its attachments once.
    glDepthMask(GL_TRUE);
    glClearColor(0, 0, 0, 1);
    glClearDepth(1.0);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);

    glGenTextures(1, &xfb_tex);
    glBindTexture(GL_TEXTURE_2D, xfb_tex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);

    SDL_AudioSpec want = {0}, have;
    want.freq = 32000;
    want.format = AUDIO_S16SYS;
    want.channels = 2;
    want.samples = 256; // what waits here is heard late, see AudioPacer
    audio_dev = SDL_OpenAudioDevice(NULL, 0, &want, &have, 0);
    audio_period = have.samples;
  }

  auto ctx = std::make_unique<nwii::runtime::CPUContext>();
  nwii::runtime::g_mmu = &ctx->mmu;

  nwii::loader::Executable exe;
  if (!exe.load_unpacked_game(argv[1]))
    return 1;

  uint32_t arena_lo = 0x80000000;
  
  for (const auto &sec : exe.sections) {
    uint32_t end_addr = sec.address + sec.size;
    if (end_addr > arena_lo)
      arena_lo = end_addr;

    if (sec.is_bss) {
      for (size_t i = 0; i < sec.size; ++i)
        ctx->mmu.write8(sec.address + i, 0);
    }
  }

  for (const auto &sec : exe.sections) {
    if (!sec.is_bss) {
      std::cout << "[Loader] Loading section at 0x" << std::hex << sec.address << " size 0x" << sec.size << std::dec << std::endl;
      for (size_t i = 0; i < sec.size; ++i) {
        if ((sec.address + i) == 0x80003448) {
            std::cout << "[Loader] Found 0x80003448 inside section! val=" << std::hex << (uint32_t)sec.data[i] << std::dec << std::endl;
        }
        ctx->mmu.write8(sec.address + i, sec.data[i]);
      }
    }

    

    
    
    if (sec.is_text) {
      uint32_t start = sec.address;
      if (std::getenv("NWII_INTERP_LOW"))
        start = std::max<uint32_t>(sec.address, 0x80004000);
      uint32_t end = sec.address + sec.size;
      if (end > start)
        nwii::runtime::add_recompiled_range(start, end);
    }
  }

  arena_lo = (arena_lo + 31) & ~31;

  

  {
    uint32_t stack_top = 0;
    uint32_t hi = 0;
    bool have_hi = false;
    for (uint32_t off = 0; off < 0x200; off += 4) {
      uint32_t insn = ctx->mmu.read32(exe.entry_point + off);
      if ((insn & 0xFFFF0000) == 0x3C200000) { 
        hi = (insn & 0xFFFF) << 16;
        have_hi = true;
      } else if (have_hi && (insn & 0xFFFF0000) == 0x60210000) { 
        stack_top = hi | (insn & 0xFFFF);
        break;
      } else if (have_hi && (insn & 0xFFFF0000) == 0x38210000) { 
        stack_top = hi + (int16_t)(insn & 0xFFFF);
        break;
      }
    }
    if (stack_top >= arena_lo && stack_top < 0x81800000) {
      std::cout << "[Loader] crt stack top 0x" << std::hex << stack_top
                << " above section end 0x" << arena_lo
                << ", raising ArenaLo" << std::dec << std::endl;

      arena_lo = (stack_top + 0x100 + 31) & ~31u;
    }
  }

  bool is_gc = nwii::runtime::Config::get().platform ==
               nwii::runtime::Platform::GameCube;

  
  uint32_t arena_hi = 0x81700000;
  auto &vdisc = nwii::runtime::VirtualDisc::get();
  if (vdisc.init(argv[1])) {
    const auto &boot = vdisc.boot_data();
    
    for (size_t i = 0; i < 0x20 && i < boot.size(); ++i)
      ctx->mmu.write8(0x80000000 + (uint32_t)i, boot[i]);

    const auto &fst = vdisc.fst_data();
    uint32_t fst_size = (uint32_t)fst.size();
    uint32_t fst_addr = (0x81800000 - fst_size) & ~63u;
    for (uint32_t i = 0; i < fst_size; ++i)
      ctx->mmu.write8(fst_addr + i, fst[i]);

    ctx->mmu.write32(0x80000038, fst_addr); 
    ctx->mmu.write32(0x8000003C, fst_size); 
    if (fst_addr < 0x81700000)
      arena_hi = fst_addr & ~31u;
    std::cout << "[Loader] FST loaded at 0x" << std::hex << fst_addr
              << " size 0x" << fst_size << std::dec << std::endl;
  }

  // Console type (Dolphin BootManager): Wii retail Hollywood = 0x10000006,
  
  uint32_t console_type = is_gc ? 0x00000003 : 0x10000006;
  uint32_t mem1_size = 24 * 1024 * 1024; 
  uint32_t mem2_size = 64 * 1024 * 1024; 

  ctx->mmu.write32(0x80000020, is_gc ? 0x0D15EA5E : console_type); 
  
  ctx->mmu.write32(0x80000024, mem1_size);
  
  ctx->mmu.write32(0x80000028, mem1_size);
  ctx->mmu.write32(0x8000002C, console_type);
  // Arena bounds, apploader-style (matches Dolphin BS2 emulation):

  

  if (!is_gc) {
    ctx->mmu.write32(0x80000030, arena_lo);
    ctx->mmu.write32(0x80000034, arena_hi);
  }
  if (!vdisc.valid()) {
    
    ctx->mmu.write32(0x80000038, arena_hi);
  }
  if (is_gc) {

    

    uint32_t gc_arena_hi = arena_hi;
    uint32_t fst_base = ctx->mmu.read32(0x80000038);
    if (fst_base >= 0x80000000 && fst_base < 0x81800000)
      gc_arena_hi = fst_base & ~31u;
    std::filesystem::path bi2_path =
        std::filesystem::path(argv[1]) / "sys" / "bi2.bin";
    if (std::filesystem::exists(bi2_path)) {
      std::ifstream bi2(bi2_path, std::ios::binary);
      std::vector<char> bi2_data((std::istreambuf_iterator<char>(bi2)),
                                 std::istreambuf_iterator<char>());
      uint32_t bi2_addr = 0x81200000; 
      for (size_t i = 0; i < bi2_data.size(); ++i)
        ctx->mmu.write8(bi2_addr + (uint32_t)i, (uint8_t)bi2_data[i]);
      ctx->mmu.write32(0x800000F4, bi2_addr);
      std::cout << "[Loader] BI2 loaded at 0x" << std::hex << bi2_addr
                << std::dec << std::endl;
    }

    
    
    ctx->mmu.write32(0x80000030, arena_lo);
    ctx->mmu.write32(0x80000034, gc_arena_hi);
    std::cout << "[Loader] GC Arena = 0x" << std::hex << arena_lo << " - 0x"
              << gc_arena_hi << " (" << std::dec
              << (gc_arena_hi - arena_lo) / 1024 << " KiB)" << std::endl;
  }
  
  ctx->mmu.write32(0x800000F0, mem1_size);

  

  
  
  auto poke_global = [&](uint32_t addr, uint32_t val) {
    for (const auto &sec : exe.sections)
      if (!sec.is_bss && addr >= sec.address && addr < sec.address + sec.size)
        return; 
    ctx->mmu.write32(addr, val);
  };

  if (!is_gc) {

    poke_global(0x80003118, mem2_size);
    poke_global(0x8000311C, mem2_size);
    
    poke_global(0x80003124, 0x90000800);
    poke_global(0x80003128, 0x93e00000);
    poke_global(0x80003130, 0x93e00000);
    poke_global(0x80003134, nwii::runtime::control_text::kStoreAddress); // the control text sits above
    
    poke_global(0x80003158, 0x00000023);
  }

  

  

  {
    const std::string &gid = nwii::runtime::Config::get().game_id;
    char region = gid.size() >= 4 ? gid[3] : 'E';
    
    bool pal = (region == 'P' || region == 'D' || region == 'F' ||
                region == 'I' || region == 'S' || region == 'H' ||
                region == 'U' || region == 'X' || region == 'Y' ||
                region == 'Z');
    poke_global(0x800000CC, pal ? 1u : 0u);
  }

  ctx->gpr[1] = 0x816FFFF0;

  // Low memory 0xF8/0xFC hold the BUS and CPU clocks (Dolphin writes

  
  
  if (is_gc) {
    ctx->mmu.write32(0x800000F8, 162000000); 
    ctx->mmu.write32(0x800000FC, 486000000); 
    ctx->tb_freq = 40500000;                 
  } else {
    ctx->mmu.write32(0x800000F8, 243000000); 
    ctx->mmu.write32(0x800000FC, 729000000); 
    ctx->tb_freq = 60750000;                 
  }

  ctx->tb_start = std::chrono::steady_clock::now();

  nwii::runtime::init_ipc_client(*ctx);

  nwii::runtime::lockstep::start(*ctx);
  nwii::runtime::lockstep::drawing = !headless;
  nwii::runtime::own_copies::begin();
  std::thread cpu_thread(cpu_thread_func, ctx.get());
  // Keep the audio queue fed even if rendering or buffer swaps take longer
  // than a frame. SDL copies queued samples before SDL_QueueAudio returns.
  std::atomic<bool> audio_running{true};
  std::atomic<int> net_role{0};
  std::thread audio_thread;
  if (audio_dev > 0) {
    audio_thread = std::thread([audio_dev, audio_period, &audio_running, &net_role] {
      using AudioClock = std::chrono::steady_clock;
      SDL_SetThreadPriority(SDL_THREAD_PRIORITY_HIGH);
      const bool stats = std::getenv("NWII_AUDIO_STATS") != nullptr;
      const char* capture_path = std::getenv("NWII_AUDIO_CAPTURE");
      FILE* capture = capture_path ? std::fopen(capture_path, "wb") : nullptr;
      auto last_stats = AudioClock::now(), last = last_stats;
      bool queue_error = false;
      nwii::runtime::AudioPacer pacer;
      std::vector<int16_t> out;
      double carry = 0, level_sum = 0;
      int level_low = 1 << 30, level_high = 0, levels = 0;
      unsigned gaps = 0, cuts = 0;
      SDL_PauseAudioDevice(audio_dev, 0);
      while (audio_running.load(std::memory_order_relaxed)) {
        constexpr size_t kChunk = 256;
        int16_t samples[kChunk * 2];
        const auto now = AudioClock::now();
        carry += std::chrono::duration<double>(now - last).count() * nwii::runtime::AudioPacer::kRate;
        last = now;
        const int elapsed = (int)carry;
        carry -= elapsed;
        int queued = (int)(SDL_GetQueuedAudioSize(audio_dev) / 4);
        level_sum += queued; ++levels;
        level_low = std::min(level_low, queued); level_high = std::max(level_high, queued);
        out.clear();
        auto& net = nwii::runtime::online::session();
        const auto role = net_role.load(std::memory_order_relaxed);
        const bool guest = role == (int)nwii::runtime::online::Role::Guest;
        const bool paused = nwii::runtime::g_game_paused.load(std::memory_order_relaxed) || nwii::runtime::own_copies::held();
        if (guest || paused || nwii::runtime::movie_audio_playing()) {
          // These sources always have sound ready: take it as it is played.
          while (!guest && !paused && nwii::runtime::hw::dsp_audio_pull(samples, kChunk)) {}
          while (queued + (int)out.size() / 2 < pacer.margin() + (int)kChunk) {
            size_t frames = kChunk;
            std::memset(samples, 0, sizeof(samples));
            if (guest) net.take_sound(samples, frames);
            else if (!paused) frames = nwii::runtime::movie_audio_mix(samples, kChunk, 0);
            if (!frames) break;
            out.insert(out.end(), samples, samples + frames * 2);
          }
        } else {
          pacer.observe(queued, (int)nwii::runtime::hw::dsp_audio_ready(), elapsed);
          while (const size_t frames = nwii::runtime::hw::dsp_audio_pull(samples, kChunk))
            pacer.feed(samples, frames, out);
        }
        if (!out.empty()) {
          if (role && !guest && !paused) net.send_sound(out.data(), out.size() / 2);
          const float volume = nwii::runtime::Settings::get().volume;
          if (volume < 0.999f) {
            // Loudness follows the square of the slider, as ears do.
            const int gain = (int)(volume * volume * 65536.f);
            for (auto& sample : out) sample = (int16_t)((sample * gain) >> 16);
          }
          const bool failed = SDL_QueueAudio(audio_dev, out.data(), (Uint32)(out.size() * 2)) < 0;
          if (failed && !queue_error) std::cerr << "[Audio] Queue failed: " << SDL_GetError() << std::endl;
          queue_error = failed;
          if (capture) std::fwrite(out.data(), 2, out.size(), capture);
        }
        if (stats && now - last_stats >= std::chrono::seconds(5)) {
          // Everything between the game's own sound position and the speakers' driver.
          const double ms = 1000.0 / nwii::runtime::AudioPacer::kRate;
          const auto dma = nwii::runtime::hw::dsp_audio_take_stats();
          char line[320];
          std::snprintf(line, sizeof(line),
                        "[Audio] delay avg=%.0fms low=%.0f high=%.0f device=%.0f margin=%.0f speed=%+.2f%% gaps=%u cuts=%u"
                        " blocks=%u late=%u maxLate=%.1fms silent=%u lostFrames=%u",
                        level_sum / levels * ms, level_low * ms, level_high * ms, audio_period * ms, pacer.margin() * ms,
                        (pacer.speed() - 1) * 100, pacer.gaps() - gaps, pacer.cuts() - cuts, (unsigned)dma.blocks,
                        (unsigned)dma.late, dma.max_late_us / 1000.0, (unsigned)dma.silent, (unsigned)dma.lost_frames);
          std::cout << line << std::endl;
          gaps = pacer.gaps(); cuts = pacer.cuts();
          level_sum = 0; levels = 0; level_low = 1 << 30; level_high = 0;
          last_stats = now;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
      }
      if (capture) std::fclose(capture);
    });
  }

  if (headless) {
    
    uint64_t tick = 0;
    while (ctx->is_running) {
      std::this_thread::sleep_for(std::chrono::milliseconds(nwii::runtime::lockstep::on() ? 4 : 16));
      nwii::runtime::own_copies::update();

      
      nwii::runtime::input::InputManager::get().update();

      extern void ProcessGXFifo();
      ProcessGXFifo();
      if (!nwii::runtime::lockstep::on()) ctx->vblank_pending = true;
      if (std::getenv("NWII_SAMPLE") && (++tick % 60) == 0) {
        std::cout << "[Sample] pc=0x" << std::hex << ctx->pc << " lr=0x"
                  << ctx->lr << " msr=0x" << ctx->msr << " r3=0x" << ctx->gpr[3]
                  << " cb=" << (ctx->in_callback ? 1 : 0) << " inst=" << std::dec
                  << ctx->inst_count << "\n";
        
        if (const char *env = std::getenv("NWII_PEEK")) {
          uint32_t pa = 0, pw = 8;
          if (std::sscanf(env, "%x,%u", &pa, &pw) >= 1 && pa) {
            std::cout << "[Peek] " << std::hex << pa << ":";
            for (uint32_t i = 0; i < pw && i < 32; i++)
              std::cout << " " << ctx->mmu.read32(pa + i * 4);
            std::cout << std::dec << "\n";
          }
        }

        
        if ((tick % 300) == 0 && ctx->gpr[13] >= 0x80000000u) {
          uint32_t r13 = ctx->gpr[13];
          std::cout << "  [RunQ] bitmap=0x" << std::hex
                    << ctx->mmu.read32(r13 - 0x21c8) << " resched=0x"
                    << ctx->mmu.read32(r13 - 0x21c4) << " cur=0x"
                    << ctx->mmu.read32(0x800000E4)

                    << " retrace=" << std::dec << ctx->mmu.read32(r13 - 0x2358)
                    << std::hex << " postCB=0x" << ctx->mmu.read32(r13 - 0x2344)
                    << std::dec << "\n";

          
          uint32_t vs = ctx->mmu.read32(r13 - 0x29c0);

          
          uint32_t ef = ctx->mmu.read32(r13 - 0x2AF0);
          std::cout << "  [FlipG] vs=0x" << std::hex << vs
                    << " vsA2=" << std::dec << (int)ctx->mmu.read8(vs + 0xa2)
                    << " pend29b6=" << (int)ctx->mmu.read8(r13 - 0x29b6)
                    << " b29b5=" << (int)ctx->mmu.read8(r13 - 0x29b5)
                    << " b4808=" << (int)ctx->mmu.read8(r13 - 0x4808)
                    << " ef=0x" << std::hex << ef
                    << " efB0=0x" << (ef ? ctx->mmu.read32(ef + 0xb0) : 0)
                    << " efB4=0x" << (ef ? ctx->mmu.read32(ef + 0xb4) : 0)
                    << " efB8=" << std::dec << (ef ? (int)ctx->mmu.read8(ef + 0xb8) : -1)
                    << " efBE=" << (ef ? (int)ctx->mmu.read8(ef + 0xbe) : -1)
                    << " ef9C=" << (ef ? (int)ctx->mmu.read32(ef + 0x9c) : -1)
                    << " ddflag=" << (int)ctx->mmu.read8(r13 - 0x2368)
                    << std::hex << " tok=0x" << ctx->mmu.read16(r13 - 0x29b8)
                    << " pe_sr=0x" << nwii::runtime::hw::g_pe_sr
                    << std::dec << "\n";

          
          std::cout << "  [VIwrap] hwp=0x" << std::hex
                    << ctx->mmu.read32(r13 - 0x4118) << " shp=0x"
                    << ctx->mmu.read32(r13 - 0x239c) << " sdkPre=0x"
                    << ctx->mmu.read32(r13 - 0x2348) << " wrapPre=0x"
                    << ctx->mmu.read32(r13 - 0x237c) << std::dec << "\n";
        }

        
        
        if ((tick % 300) == 0) {
          uint32_t cur = ctx->mmu.read32(0x800000E4);
          uint32_t th = ctx->mmu.read32(0x800000DC);
          int guard = 0;
          while (th >= 0x80000000u && th < 0x81800000u && guard++ < 16) {
          uint32_t q = 0x803540e0;
          std::cout << "Queue " << std::hex << q << ": msgArray=" << ctx->mmu.read32(q+16) << " count=" << ctx->mmu.read32(q+20) << " first=" << ctx->mmu.read32(q+24) << " used=" << ctx->mmu.read32(q+28) << "\n";

            uint16_t state = ctx->mmu.read16(th + 0x2C8);
            uint32_t prio = ctx->mmu.read32(th + 0x2D0);
            uint32_t wq = ctx->mmu.read32(th + 0x2DC);
            uint32_t srr0 = ctx->mmu.read32(th + 0x198);
            std::cout << "  [Thr] 0x" << std::hex << th << (th == cur ? "*" : " ")
                      << " st=" << std::dec << state << " pr=" << prio
                      << " wq=0x" << std::hex << wq << " srr0=0x" << srr0;
            if (wq >= 0x80000000u && wq < 0x81800000u) {
              std::cout << " wq[-2..5]:";
              for (int i = -2; i < 6; ++i)
                std::cout << " " << ctx->mmu.read32(wq + i * 4);
            }
            std::cout << std::dec << "\n";
            th = ctx->mmu.read32(th + 0x2FC);
          }
        }
      }
    }
  } else {
    
    std::vector<unsigned char> xfb_px;
    unsigned xfb_w = 0, xfb_h = 0;
    bool quit = false;
    using FrameClock = std::chrono::steady_clock;
    constexpr auto frame_period = std::chrono::nanoseconds(1000000000 / 60);
    auto next_frame = FrameClock::now();
    static const bool frame_trace = std::getenv("NWII_FRAME_TIMING") != nullptr;
    auto timing_report = FrameClock::now(), last_loop = timing_report;
    uint64_t timing_frames = 0, timing_slow = 0;
    double fifo_ms = 0, present_ms = 0, max_loop_ms = 0;
    static const bool show_xfb = std::getenv("NWII_XFB") != nullptr;
    static const char* const shot_pfx = std::getenv("NWII_SCREENSHOT");
    bool vsync = nwii::runtime::Config::get().enable_vsync;
    bool display_paced = false;
    unsigned refresh_checks = 0;
    auto last_present = FrameClock::now();
    PerfSummary perf(*ctx);
    ContactSheet sheets;
    auto& menu = nwii::runtime::Menu::get();
    auto& net = nwii::runtime::online::session();
    auto& settings = nwii::runtime::Settings::get();
    nwii::runtime::online::PictureSender picture_sender;
    nwii::runtime::online::StreamView stream_view;
    bool window_is_wide = false;
    menu.window_changed = [&] {
      const Uint32 want = settings.fullscreen ? SDL_WINDOW_FULLSCREEN_DESKTOP : 0;
      if ((SDL_GetWindowFlags(window) & SDL_WINDOW_FULLSCREEN_DESKTOP) != want) SDL_SetWindowFullscreen(window, want);
      // A window of the wrong shape would only add bars. One that the player maximized is left alone.
      if (settings.widescreen != window_is_wide && !settings.fullscreen && !(SDL_GetWindowFlags(window) & SDL_WINDOW_MAXIMIZED)) {
        window_is_wide = settings.widescreen;
        int w = 0, h = 0;
        SDL_GetWindowSize(window, &w, &h);
        SDL_SetWindowSize(window, window_is_wide ? h * 16 / 9 : h * 4 / 3, h);
      }
    };
    if (!headless) menu.window_changed();
    bool cursor_shown = std::getenv("NWII_SHOW_CURSOR") != nullptr;
    const bool keep_cursor = cursor_shown;

    while (!quit && ctx->is_running) {
      auto loop_start = FrameClock::now();
      if (frame_trace) {
        double elapsed = std::chrono::duration<double, std::milli>(loop_start - last_loop).count();
        if (elapsed > 25) ++timing_slow;
        if (elapsed > max_loop_ms) max_loop_ms = elapsed;
        last_loop = loop_start;
      }
      if (!headless) {
        SDL_Event e;
        while (SDL_PollEvent(&e)) {
          // The shader thread's hidden window keeps SDL from seeing this one as the last.
          if (e.type == SDL_QUIT || (e.type == SDL_WINDOWEVENT && e.window.event == SDL_WINDOWEVENT_CLOSE)) quit = true;
          if (menu.handle_event(e)) continue;
          nwii::runtime::input::MouseKeyboardSource::handle_event(e);
          if (e.type == SDL_KEYDOWN && !e.key.repeat && e.key.keysym.scancode == SDL_SCANCODE_F9) {
            sheets.mark();
            nwii::runtime::overlay::show("Marked for the developer", 1.5);
          }
        }
      }

      if (!headless) nwii::runtime::input::MouseKeyboardSource::track_window(window);
      static bool was_naming = false;
      const bool naming = nwii::runtime::name_typing::active();
      if (naming && !was_naming && nwii::runtime::input::g_device.load() == nwii::runtime::input::Device::KeyboardMouse)
        nwii::runtime::overlay::show("Type your name. Enter: Next. Backspace: delete.", 5);
      was_naming = naming;
      const auto online_now = net.status();
      const bool own_copies = nwii::runtime::own_copies::on();
      nwii::runtime::own_copies::update();
      const bool guest = !own_copies && online_now.role == nwii::runtime::online::Role::Guest;
      const bool watching = guest && online_now.phase == nwii::runtime::online::Phase::Connected;
      if (!headless) {
        // Stop the game behind its menu, except while friends are playing in it.
        // It also waits while this player is in a friend's game.
        nwii::runtime::set_game_paused(!own_copies && (guest || (menu.open() && !net.wants_picture())));
        net_role = own_copies ? 0 : (int)online_now.role;
        quit |= menu.quit_requested() || nwii::runtime::own_copies::wants_restart();
        const bool want_cursor = keep_cursor || menu.open();
        if (want_cursor != cursor_shown) { cursor_shown = want_cursor; SDL_ShowCursor(want_cursor ? SDL_ENABLE : SDL_DISABLE); }
        for (const auto& text : net.take_news()) {
          std::cout << "[Online] " << text << std::endl;
          if (!menu.open()) nwii::runtime::overlay::show(text, 4);
        }
        static bool was_guest = false;
        if (watching && !was_guest) { stream_view.reset(); menu.close(); }
        if (was_guest && guest && online_now.phase == nwii::runtime::online::Phase::Failed) menu.show(nwii::runtime::Menu::kOnline);
        was_guest = watching;
        int ww = 640, wh = 480;
        SDL_GetWindowSize(window, &ww, &wh);
        const auto area = nwii::runtime::online::fit_picture(ww, wh, settings.shape(watching));
        nwii::runtime::input::MouseKeyboardSource::set_picture_area(area.x, area.y, area.w, area.h);
      }
      if (!headless) {
        // Graphics choices take effect at once.
        using nwii::runtime::gx::g_picture_scale;
        if (settings.detail != g_picture_scale) {
          g_picture_scale = settings.detail;
          glBindTexture(GL_TEXTURE_2D, efb_tex);
          glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 640 * g_picture_scale, 480 * g_picture_scale, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
          glBindRenderbuffer(GL_RENDERBUFFER, efb_depth_rbo);
          glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT24, 640 * g_picture_scale, 480 * g_picture_scale);
          glBindFramebuffer(GL_FRAMEBUFFER, efb_fbo);
          glDisable(GL_SCISSOR_TEST);
          glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
          glDepthMask(GL_TRUE);
          glClearColor(0, 0, 0, 1);
          glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
          std::cout << "[GL] picture " << 640 * g_picture_scale << "x" << 480 * g_picture_scale << std::endl;
        }
        if (settings.vsync != vsync) {
          vsync = settings.vsync;
          SDL_GL_SetSwapInterval(vsync ? 1 : 0);
          display_paced = false;
        }
      }
      perf.marks[0] = FrameClock::now();
      auto& inputs = nwii::runtime::input::InputManager::get();
      inputs.menu_open = menu.open();
      inputs.update();
      perf.marks[1] = FrameClock::now();
      if (watching) {
        auto mine = inputs.get_wiimote_state(0);
        nwii::runtime::input::MouseKeyboardSource::refresh_pointer(mine.ir_x, mine.ir_y);
        if (mine.buttons & 0x0800) nwii::runtime::input::MouseKeyboardSource::acknowledge_a();
        net.send_controls(mine);
      }

      if (!headless) {
        glBindFramebuffer(GL_FRAMEBUFFER, efb_fbo);
        glViewport(0, 0, 640 * nwii::runtime::gx::g_picture_scale, 480 * nwii::runtime::gx::g_picture_scale);
      }

      extern void GX_GetXfb(uint32_t*, unsigned*, unsigned*, unsigned*);
      uint32_t xfb_addr; unsigned xw, xh, xstride;
      GX_GetXfb(&xfb_addr, &xw, &xh, &xstride);
      if (nwii::runtime::hw::g_vi_top_field_base != 0) {
        xfb_addr = nwii::runtime::hw::g_vi_top_field_base;
      }

      if (xfb_addr && xw && xh && xw <= 720 && xh <= 576 && show_xfb && !headless) {
        xfb_px.resize((size_t)xw * xh * 4);
        auto clamp8 = [](float v) -> unsigned char { return (unsigned char)(v < 0 ? 0 : v > 255 ? 255 : v); };
        for (unsigned y = 0; y < xh; ++y) {
          uint32_t row = (xfb_addr | 0x80000000u) + (uint32_t)y * xstride;
          for (unsigned x = 0; x < xw; x += 2) {
            uint8_t y0 = ctx->mmu.read8(row + x * 2 + 0);
            uint8_t cb = ctx->mmu.read8(row + x * 2 + 1);
            uint8_t y1 = ctx->mmu.read8(row + x * 2 + 2);
            uint8_t cr = ctx->mmu.read8(row + x * 2 + 3);
            float fcb = (float)cb - 128.0f, fcr = (float)cr - 128.0f;
            for (int k = 0; k < 2; ++k) {
              float yy = (float)(k ? y1 : y0);
              size_t p = ((size_t)y * xw + x + k) * 4;
              if (x + (unsigned)k >= xw) break;
              xfb_px[p + 0] = clamp8(yy + 1.371f * fcr);
              xfb_px[p + 1] = clamp8(yy - 0.336f * fcb - 0.698f * fcr);
              xfb_px[p + 2] = clamp8(yy + 1.732f * fcb);
              xfb_px[p + 3] = 255;
            }
          }
        }
        glBindTexture(GL_TEXTURE_2D, xfb_tex);
        if (xw != xfb_w || xh != xfb_h) {
          glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, xw, xh, 0, GL_RGBA, GL_UNSIGNED_BYTE, xfb_px.data());
          xfb_w = xw; xfb_h = xh;
        } else {
          glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, xw, xh, GL_RGBA, GL_UNSIGNED_BYTE, xfb_px.data());
        }
      }

      extern void ProcessGXFifo();
      auto fifo_start = frame_trace ? FrameClock::now() : FrameClock::time_point{};
      ProcessGXFifo();
      auto fifo_end = frame_trace ? FrameClock::now() : FrameClock::time_point{};

      if (!headless) {
        static auto t0 = std::chrono::steady_clock::now();
        static int stat_n = 0;
        static const bool perf_stats = std::getenv("NWII_PERF_STATS") != nullptr;
        auto now = std::chrono::steady_clock::now();
        if (perf_stats && std::chrono::duration_cast<std::chrono::seconds>(now - t0).count() >=
            5) {
          t0 = now;
          extern uint64_t g_stat_frames, g_stat_draws;
          extern uint64_t g_stat_parse_us, g_stat_render_us;
          extern uint64_t nwii_stat_hash0(), nwii_stat_shaders();
          std::vector<unsigned char> p(640 * 480 * 4);
          glBindFramebuffer(GL_READ_FRAMEBUFFER, efb_fbo);
          glReadPixels(0, 0, 640, 480, GL_RGBA, GL_UNSIGNED_BYTE, p.data());
          glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
          size_t nonblack = 0;
          for (size_t i = 0; i < p.size(); i += 4)
            if (p[i] | p[i + 1] | p[i + 2])
              ++nonblack;
          std::cout << "[STAT] " << ++stat_n * 5 << "s frames=" << std::dec
                    << g_stat_frames << " draws=" << g_stat_draws
                    << " parse_ms=" << g_stat_parse_us / 1000
                    << " render_ms=" << g_stat_render_us / 1000
                    << " efb_nonblack=" << nonblack << "/307200"
                    << " shaders=" << nwii_stat_shaders() << " hash0=0x"
                    << std::hex << nwii_stat_hash0();
          g_stat_parse_us = 0;
          g_stat_render_us = 0;

          std::cout << " E0..E7=";
          for (int i = 0xE0; i <= 0xE7; ++i)
            std::cout << nwii::runtime::gx::g_state.bp[i] << ",";

          
          std::cout << std::dec << " projType="
                    << nwii::runtime::gx::g_state.projType
                    << " projSet=" << (int)nwii::runtime::gx::g_state.projSet
                    << " proj=";
          for (int i = 0; i < 6; ++i)
            std::cout << nwii::runtime::gx::g_state.projection[i] << ",";

          
          uint32_t base = nwii::runtime::gx::g_state.texStages[0].base_addr;
          uint32_t toff = nwii::runtime::gx::g_state.texStages[0].tlut_offset;
          uint32_t tex_nz = 0, tlut_nz = 0;
          if (nwii::runtime::g_ctx_ptr) {
            for (uint32_t i = 0; i < 2048; ++i)
              if (nwii::runtime::g_ctx_ptr->mmu.read8(base + i))
                ++tex_nz;
          }
          for (uint32_t i = 0; i < 512; ++i) {
            uint32_t idx = toff + i;
            if (idx < sizeof(nwii::runtime::gx::g_state.tlutMem) &&
                nwii::runtime::gx::g_state.tlutMem[idx])
              ++tlut_nz;
          }
          std::cout << " tex0=" << std::hex << base << std::dec << "/"
                    << nwii::runtime::gx::g_state.texStages[0].width << "x"
                    << nwii::runtime::gx::g_state.texStages[0].height << "/f"
                    << (int)nwii::runtime::gx::g_state.texStages[0].format
                    << " texnz=" << tex_nz << "/2048 tlutnz=" << tlut_nz << "/512"
                    << std::endl;
        }
      }

      if (!headless) {
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        int draw_w = 0, draw_h = 0;
        SDL_GL_GetDrawableSize(window, &draw_w, &draw_h);
        glViewport(0, 0, draw_w, draw_h);
        glClearColor(0, 0, 0, 1);
        glClear(GL_COLOR_BUFFER_BIT);

        uint32_t display_fb = 0;
        int display_w = 640 * nwii::runtime::gx::g_picture_scale, display_h = 480 * nwii::runtime::gx::g_picture_scale;
        bool have_copy = nwii::runtime::gx::GetDisplayCopy(
            nwii::runtime::hw::g_vi_top_field_base, &display_fb, &display_w, &display_h);
        glBindFramebuffer(GL_READ_FRAMEBUFFER, have_copy ? display_fb : efb_fbo);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
        const auto view = nwii::runtime::online::fit_picture(draw_w, draw_h, settings.shape(watching));
        if (!watching)
          glBlitFramebuffer(0, 0, display_w, display_h, view.x, view.y, view.x + view.w, view.y + view.h,
                            GL_COLOR_BUFFER_BIT, GL_LINEAR);
        else
          stream_view.draw(draw_w, draw_h, settings.shape(true));
        if (!guest) picture_sender.frame(have_copy ? display_fb : efb_fbo, display_w, display_h);
        if (nwii::runtime::scene_transition_trace_active()) {
          static auto last = std::chrono::steady_clock::time_point::min();
          auto now = std::chrono::steady_clock::now();
          if (last == std::chrono::steady_clock::time_point::min() ||
              now - last >= std::chrono::seconds(2)) {
            last = now;
            extern uint64_t g_stat_frames, g_stat_draws;
            std::vector<unsigned char> pixels((size_t)display_w * display_h * 4);
            glReadPixels(0, 0, display_w, display_h, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
            size_t bright = 0;
            for (size_t i = 0; i < pixels.size(); i += 4)
              if (pixels[i] > 32 || pixels[i+1] > 32 || pixels[i+2] > 32) ++bright;
            std::cout << "[Transition video] copies=" << std::dec << g_stat_frames
                      << " draws=" << g_stat_draws << " requested=0x" << std::hex
                      << nwii::runtime::hw::g_vi_top_field_base << std::dec
                      << " bright=" << bright << "/" << (size_t)display_w * display_h
                      << std::endl;
          }
        }

        if (shot_pfx) {
          static int shot_frame = 0;
          if ((++shot_frame % 300) == 0) {
            // Capture the image actually selected for presentation.
            int w = have_copy ? display_w : 640;
            int h = have_copy ? display_h : 480;
            std::vector<unsigned char> px((size_t)w * h * 4);
            glBindFramebuffer(GL_READ_FRAMEBUFFER, have_copy ? display_fb : efb_fbo);
            glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, px.data());
            std::vector<unsigned char> flip(px.size());
            for (int y = 0; y < h; ++y)
              std::memcpy(&flip[(size_t)y * w * 4],
                          &px[(size_t)(h - 1 - y) * w * 4], (size_t)w * 4);
            SDL_Surface *s = SDL_CreateRGBSurfaceFrom(
                flip.data(), w, h, 32, w * 4, 0x000000FF, 0x0000FF00,
                0x00FF0000, 0xFF000000);
            if (s) {
              std::string p = std::string(shot_pfx) + "_" +
                              std::to_string(shot_frame) + ".bmp";
              SDL_SaveBMP(s, p.c_str());
              SDL_FreeSurface(s);
            }
            glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
          }
        }

        perf.marks[2] = FrameClock::now();
        sheets.frame(have_copy ? display_fb : efb_fbo, display_w, display_h);
        if (menu.open()) menu.draw(draw_w, draw_h);
        nwii::runtime::overlay::draw(draw_w, draw_h);
        if (!headless) {
          nwii::runtime::presence::g_on = settings.discord;
          static const bool talking = (nwii::runtime::presence::start(), true);
          (void)talking;
        }
        static nwii::runtime::hud::PictureCounter counter;
        extern uint64_t g_stat_shown;
        if (guest || (menu.open() && !net.wants_picture() && !own_copies)) counter.pause(); // the game stands still
        else counter.tick(g_stat_shown, FrameClock::now());
        const auto spot = nwii::runtime::online::fit_picture(draw_w, draw_h, settings.shape(watching));
        nwii::runtime::hud::draw(draw_w, draw_h, settings.show_fps && !guest ? counter.shown() : -1,
                                 nwii::runtime::control_text::g_title && !guest && !menu.open(), spot.x, spot.y + spot.h);
        static FlashFinder flashes;
        flashes.frame(draw_w, draw_h);
        auto swap_start = FrameClock::now();
        SDL_GL_SwapWindow(window);
        // Stop the driver from queueing several finished frames, which would
        // make the pointer trail the mouse.
        static const bool low_latency = std::getenv("NWII_QUEUE_FRAMES") == nullptr;
        if (low_latency) {
          if (GLsync fence = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0)) {
            glClientWaitSync(fence, GL_SYNC_FLUSH_COMMANDS_BIT, 20000000);
            glDeleteSync(fence);
          }
        }
        perf.frame(loop_start, swap_start, FrameClock::now());
        nwii::runtime::hle::finish_movie_video_swap();
      }
      if (frame_trace) {
        auto end = FrameClock::now();
        fifo_ms += std::chrono::duration<double, std::milli>(fifo_end - fifo_start).count();
        present_ms += std::chrono::duration<double, std::milli>(end - fifo_end).count();
        ++timing_frames;
        if (end - timing_report >= std::chrono::seconds(3)) {
          std::printf("[Frame timing] frames=%llu gaps>25ms=%llu max=%.1fms fifo=%.1fms present=%.1fms\n",
                      (unsigned long long)timing_frames, (unsigned long long)timing_slow,
                      max_loop_ms, fifo_ms, present_ms);
          timing_frames = timing_slow = 0;
          fifo_ms = present_ms = max_loop_ms = 0;
          timing_report = end;
        }
      }

      // Limit VI delivery to the target refresh rate, including when swap
      // interval is disabled. Do not accumulate a backlog after a slow frame.
      // On a 60 Hz display the swap already sets the pace. Sleeping to a second
      // clock as well drifts against it and misses a refresh now and then.
      if (vsync && !headless && (refresh_checks++ % 120) == 0) {
        SDL_DisplayMode mode{};
        const int display = SDL_GetWindowDisplayIndex(window);
        display_paced = display >= 0 && SDL_GetCurrentDisplayMode(display, &mode) == 0 &&
                        mode.refresh_rate >= 59 && mode.refresh_rate <= 61;
      }
      next_frame += frame_period;
      auto now = FrameClock::now();
      if (display_paced && now - last_present >= std::chrono::milliseconds(12)) {
        next_frame = now;
      } else if (next_frame > now) {
        std::this_thread::sleep_until(next_frame);
      } else if (now - next_frame >= frame_period) {
        next_frame = now;
      }
      last_present = FrameClock::now();
      if (!nwii::runtime::g_game_paused && !nwii::runtime::lockstep::on()) ctx->vblank_pending = true;
    }

    if (!headless) {
      net.leave();
      settings.save();
      sheets.finish();
      audio_running.store(false, std::memory_order_relaxed);
      if (audio_thread.joinable()) audio_thread.join();
      if (audio_dev > 0) SDL_CloseAudioDevice(audio_dev);
      nwii::runtime::program_cache::stop();
      SDL_GL_DeleteContext(gl_ctx);
      SDL_DestroyWindow(window);
      SDL_Quit();
      if (nwii::runtime::own_copies::wants_restart()) nwii::runtime::own_copies::start_anew();
    }
  }

  extern void GX_StopWorker();
  GX_StopWorker();
  ctx->is_running = false;
  ctx->pc = 0; 
  if (cpu_thread.joinable())
    cpu_thread.join();

  nwii::runtime::shutdown();
  std::cout << (nwii::runtime::game_log::stopped_itself() ? "[Exit] Closed because the game stopped itself."
                                                          : "[Exit] Closed normally.") << std::endl;
  return 0;
}
