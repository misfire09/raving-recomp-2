#pragma once
#include <array>
#include <cmath>
#include <chrono>
#include <csetjmp>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <new>
#include <iostream>
#include <vector>
#include <mutex>
#include <atomic>
#include <queue>
#include <stack>
#ifdef _MSC_VER
#include <stdlib.h>
#define NWII_FORCEINLINE __forceinline
#define NWII_NOINLINE __declspec(noinline)
#else
#define NWII_FORCEINLINE inline __attribute__((always_inline))
#define NWII_NOINLINE __attribute__((noinline))
#endif

#ifdef _WIN32
// As in windows.h, which is too much to include here.
extern "C" __declspec(dllimport) void* __stdcall VirtualAlloc(void*, size_t, unsigned long, unsigned long);
extern "C" __declspec(dllimport) int __stdcall VirtualFree(void*, size_t, unsigned long);
#endif

namespace nwii {
namespace runtime {

struct ConditionField {
  bool lt; 
  bool gt; 
  bool eq; 
  bool so; 

  ConditionField() : lt(false), gt(false), eq(false), so(false) {}
};

void GX_WGPIPE_Write8(uint8_t val);
void GX_WGPIPE_Write16(uint16_t val);
void GX_WGPIPE_Write32(uint32_t val);
void GX_DL_Snapshot(uint32_t addr, uint32_t size);
bool GX_DL_Fetch(uint32_t addr, uint32_t size, std::vector<uint8_t>& out);
void GX_WGPIPE_WriteF32(float val);
void GX_WGPIPE_WriteF64(double val);

uint16_t HW_Reg_Read16(uint32_t addr);
uint32_t HW_Reg_Read32(uint32_t addr);
void HW_Reg_Write16(uint32_t addr, uint16_t val);
void HW_Reg_Write32(uint32_t addr, uint32_t val);

struct CPUContext;
void init_ipc_client(CPUContext &ctx);
bool handle_syscall(CPUContext &ctx);
bool process_pending_callbacks(CPUContext &ctx);

struct CallbackInfo {
    uint32_t cb_addr;
    uint32_t arg1;
    uint32_t arg2;
    bool is_irq;
};



void watch_hit(uint32_t addr, uint32_t value, int width);
extern uint32_t g_watch_addr;

// Guest memory is big-endian. These compile to one load or store plus a swap.
NWII_FORCEINLINE uint16_t load_be16(const uint8_t* p) {
  uint16_t v; std::memcpy(&v, p, 2);
#ifdef _MSC_VER
  return _byteswap_ushort(v);
#else
  return __builtin_bswap16(v);
#endif
}
NWII_FORCEINLINE uint32_t load_be32(const uint8_t* p) {
  uint32_t v; std::memcpy(&v, p, 4);
#ifdef _MSC_VER
  return _byteswap_ulong(v);
#else
  return __builtin_bswap32(v);
#endif
}
NWII_FORCEINLINE uint64_t load_be64(const uint8_t* p) {
  uint64_t v; std::memcpy(&v, p, 8);
#ifdef _MSC_VER
  return _byteswap_uint64(v);
#else
  return __builtin_bswap64(v);
#endif
}
NWII_FORCEINLINE void store_be16(uint8_t* p, uint16_t v) { v = load_be16((const uint8_t*)&v); std::memcpy(p, &v, 2); }
NWII_FORCEINLINE void store_be32(uint8_t* p, uint32_t v) { v = load_be32((const uint8_t*)&v); std::memcpy(p, &v, 4); }
NWII_FORCEINLINE void store_be64(uint8_t* p, uint64_t v) { v = load_be64((const uint8_t*)&v); std::memcpy(p, &v, 8); }

// Fused multiply-add. When both factors are single precision, which is nearly
// always, their product is exact in a double, so an ordinary multiply and add
// rounds exactly once and gives the fused result without a library call.
NWII_FORCEINLINE double exact_fma(double a, double c, double b) {
  if (a == (double)(float)a && c == (double)(float)c) return a * c + b;
  return std::fma(a, c, b);
}

// Strict Dolphin-accurate MMU
struct MMU {
  static constexpr uint32_t MEM1_SIZE = 24 * 1024 * 1024;
  static constexpr uint32_t MEM2_SIZE = 64 * 1024 * 1024;
  // Raw base pointers for the hot paths. The vectors are never resized.
  uint8_t* m1 = nullptr;
  uint8_t* m2 = nullptr;
  // Both memories lie in one stretch of addresses, as far apart as on the console, so one
  // test and one addition reach either. The gap above the first one's 24 MB up to 64 MB is
  // there but stays empty: it reads as zero, as before.
  struct Block {
    uint8_t* at = nullptr;
    size_t length = 0;
    uint8_t* data() const { return at; }
    size_t size() const { return length; }
    uint8_t& operator[](size_t i) const { return at[i]; }
    uint8_t* begin() const { return at; }
    uint8_t* end() const { return at + length; }
  };
  Block mem1, mem2;
  MMU() {
    constexpr size_t span = 0x14010000, part = 0x04010000; // each with room behind it
#ifdef _WIN32
    m1 = (uint8_t*)VirtualAlloc(nullptr, span, 0x2000, 0x04); // reserve
    if (!m1 || !VirtualAlloc(m1, part, 0x1000, 0x04) || !VirtualAlloc(m1 + 0x10000000, part, 0x1000, 0x04)) throw std::bad_alloc();
#else
    m1 = (uint8_t*)std::calloc(span, 1);
    if (!m1) throw std::bad_alloc();
#endif
    m2 = m1 + 0x10000000;
    mem1 = {m1, MEM1_SIZE + 8};
    mem2 = {m2, MEM2_SIZE + 8};
  }
  ~MMU() {
#ifdef _WIN32
    VirtualFree(m1, 0, 0x8000); // release
#else
    std::free(m1);
#endif
  }
  NWII_FORCEINLINE static bool plain(uint32_t addr) { return !(addr & 0x2C000000u); }
  MMU(const MMU&) = delete;
  MMU& operator=(const MMU&) = delete;

  NWII_FORCEINLINE uint8_t *get_ptr(uint32_t addr) {
    uint32_t paddr = addr & 0x3FFFFFFF;
    if (paddr < MEM1_SIZE) return m1 + paddr;
    uint32_t offset = paddr - 0x10000000u;
    if (offset < MEM2_SIZE) return m2 + offset;
    return nullptr;
  }

  inline bool is_hw_reg(uint32_t paddr) const {
      return (paddr >= 0x0C000000 && paddr < 0x0C010000) || 
             (paddr >= 0x0D000000 && paddr < 0x0D010000);
  }

  NWII_NOINLINE uint8_t read8_slow(uint32_t addr) {
    uint32_t paddr = addr & 0x3FFFFFFF;

    if (is_hw_reg(paddr)) {
        
        uint32_t val = HW_Reg_Read32(paddr & ~3);
        int shift = 24 - ((paddr & 3) * 8);
        return (val >> shift) & 0xFF;
    }
    uint8_t *ptr = get_ptr(addr);
    return ptr ? *ptr : 0;
  }

  void custom_watch(uint32_t, uint32_t, int) {}

  // Hot paths. Both memories are handled inline. Hardware registers, the
  // write-gather pipe and an armed watchpoint use the out-of-line versions.
  NWII_FORCEINLINE uint8_t read8(uint32_t addr) {
    uint32_t paddr = addr & 0x3FFFFFFF;
    return plain(addr) ? m1[paddr] : read8_slow(addr);
  }
  NWII_FORCEINLINE uint16_t read16(uint32_t addr) {
    uint32_t paddr = addr & 0x3FFFFFFF;
    return plain(addr) ? load_be16(m1 + paddr) : read16_slow(addr);
  }
  NWII_FORCEINLINE uint32_t read32(uint32_t addr) {
    // Address 0xC always reads as zero and takes the slow path.
    uint32_t paddr = addr & 0x3FFFFFFF;
    return (plain(addr) && paddr != 0x0000000C) ? load_be32(m1 + paddr) : read32_slow(addr);
  }
  NWII_FORCEINLINE void write8(uint32_t addr, uint8_t value) {
    uint32_t paddr = addr & 0x3FFFFFFF;
    if (plain(addr) && !g_watch_addr) m1[paddr] = value;
    else write8_slow(addr, value);
  }
  NWII_FORCEINLINE void write16(uint32_t addr, uint16_t value) {
    uint32_t paddr = addr & 0x3FFFFFFF;
    if (plain(addr) && !g_watch_addr) store_be16(m1 + paddr, value);
    else write16_slow(addr, value);
  }
  NWII_FORCEINLINE void write32(uint32_t addr, uint32_t value) {
    uint32_t paddr = addr & 0x3FFFFFFF;
    if (plain(addr) && paddr != 0x0000000C && !g_watch_addr) store_be32(m1 + paddr, value);
    else write32_slow(addr, value);
  }
  NWII_FORCEINLINE void write_f32(uint32_t addr, float value) {
    uint32_t paddr = addr & 0x3FFFFFFF;
    if (plain(addr) && !g_watch_addr) {
      uint32_t bits; std::memcpy(&bits, &value, 4);
      store_be32(m1 + paddr, bits);
    } else write_f32_slow(addr, value);
  }
  NWII_FORCEINLINE void write_f64(uint32_t addr, double value) {
    uint32_t paddr = addr & 0x3FFFFFFF;
    if (plain(addr) && !g_watch_addr) {
      uint64_t bits; std::memcpy(&bits, &value, 8);
      store_be64(m1 + paddr, bits);
    } else write_f64_slow(addr, value);
  }

  NWII_NOINLINE void write8_slow(uint32_t addr, uint8_t value) {
    custom_watch(addr, value, 8);
    uint32_t paddr = addr & 0x3FFFFFFF;
    if (g_watch_addr && (paddr & ~3u) == (g_watch_addr & 0x3FFFFFFC))
      watch_hit(addr, value, 8);

    // The whole 0x0C008xxx page mirrors the write-gather pipe (Dolphin

    
    if ((paddr & 0xFFFFF000u) == 0x0C008000) { GX_WGPIPE_Write8(value); return; } 
    if (is_hw_reg(paddr)) return; 

    uint8_t *ptr = get_ptr(addr);
    if (ptr) *ptr = value;
  }

  // Disc and IOS DMA writes usually target one contiguous RAM region.
  void write_bytes(uint32_t addr, const uint8_t* source, uint32_t length) {
    if (!length) return;
    uint32_t physical = addr & 0x3FFFFFFF;
    uint64_t end = (uint64_t)physical + length;
    uint8_t* destination = nullptr;
    if (end <= mem1.size() - 8) destination = mem1.data() + physical;
    else if (physical >= 0x10000000u &&
             end <= 0x10000000ull + mem2.size() - 8)
        destination = mem2.data() + (physical - 0x10000000u);
    uint32_t watched = g_watch_addr & 0x3FFFFFFCu;
    if (destination && (!g_watch_addr ||
        (end <= watched || physical >= (uint64_t)watched + 4))) {
        std::memcpy(destination, source, length);
        return;
    }
    for (uint32_t i = 0; i < length; ++i) write8(addr + i, source[i]);
  }

  NWII_NOINLINE uint16_t read16_slow(uint32_t addr) {
    uint32_t paddr = addr & 0x3FFFFFFF;

    if (is_hw_reg(paddr)) return HW_Reg_Read16(paddr);
    
    uint8_t *ptr = get_ptr(addr);
    if (ptr) return (ptr[0] << 8) | ptr[1];
    return 0;
  }

  NWII_NOINLINE void write16_slow(uint32_t addr, uint16_t value) {
    custom_watch(addr, value, 16);
    uint32_t paddr = addr & 0x3FFFFFFF;
    if (g_watch_addr && (paddr & ~3u) == (g_watch_addr & 0x3FFFFFFC))
      watch_hit(addr, value, 16);

    if ((paddr & 0xFFFFF000u) == 0x0C008000) { GX_WGPIPE_Write16(value); return; } 
    if (is_hw_reg(paddr)) { HW_Reg_Write16(paddr, value); return; }

    uint8_t *ptr = get_ptr(addr);
    if (ptr) { ptr[0] = value >> 8; ptr[1] = value & 0xFF; }
  }

  NWII_NOINLINE uint32_t read32_slow(uint32_t addr) {
    uint32_t paddr = addr & 0x3FFFFFFF;
    if (paddr == 0x0000000C) return 0; 

    if (is_hw_reg(paddr)) return HW_Reg_Read32(paddr);

    uint8_t *ptr = get_ptr(addr);
    if (!ptr) return 0;
    uint32_t val = ((uint32_t)ptr[0] << 24) | ((uint32_t)ptr[1] << 16) | ((uint32_t)ptr[2] << 8) | ptr[3];

    return val;
  }

  NWII_NOINLINE void write32_slow(uint32_t addr, uint32_t value) {
    custom_watch(addr, value, 32);
    uint32_t paddr = addr & 0x3FFFFFFF;
    if (paddr == 0x0000000C) return; 
    if (g_watch_addr && (paddr & ~3u) == (g_watch_addr & 0x3FFFFFFC))
      watch_hit(addr, value, 32);

    if ((paddr & 0xFFFFF000u) == 0x0C008000) { GX_WGPIPE_Write32(value); return; }
    if (is_hw_reg(paddr)) { HW_Reg_Write32(paddr, value); return; }

    uint8_t *ptr = get_ptr(addr);
    if (ptr) { ptr[0] = value >> 24; ptr[1] = (value >> 16) & 0xFF; ptr[2] = (value >> 8) & 0xFF; ptr[3] = value & 0xFF; }
  }

  float read_f32(uint32_t addr) { uint32_t val = read32(addr); float f; std::memcpy(&f, &val, 4); return f; }
  NWII_NOINLINE void write_f32_slow(uint32_t addr, float value) {
    uint32_t paddr = addr & 0x3FFFFFFF;
    
    uint32_t v;
    std::memcpy(&v, &value, sizeof(float));
    if (g_watch_addr && (paddr & ~3u) == (g_watch_addr & 0x3FFFFFFC))
      watch_hit(addr, v, 32);

    if ((paddr & 0xFFFFF000u) == 0x0C008000) { GX_WGPIPE_WriteF32(value); return; } 

    uint8_t *ptr = get_ptr(addr);
    if (ptr) {
      ptr[0] = v >> 24; ptr[1] = (v >> 16) & 0xFF; ptr[2] = (v >> 8) & 0xFF; ptr[3] = v & 0xFF;
    }
  }

  NWII_NOINLINE void write_f64_slow(uint32_t addr, double value) {
    uint32_t paddr = addr & 0x3FFFFFFF;
    
    uint64_t v;
    std::memcpy(&v, &value, sizeof(double));
    if (g_watch_addr && (paddr & ~7u) == (g_watch_addr & 0x3FFFFFF8))
      watch_hit(addr, v >> 32, 64);

    if ((paddr & 0xFFFFF000u) == 0x0C008000) { GX_WGPIPE_WriteF64(value); return; } 

    uint8_t *ptr = get_ptr(addr);
    if (ptr) {
      ptr[0] = v >> 56; ptr[1] = (v >> 48) & 0xFF; ptr[2] = (v >> 40) & 0xFF; ptr[3] = (v >> 32) & 0xFF;
      ptr[4] = (v >> 24) & 0xFF; ptr[5] = (v >> 16) & 0xFF; ptr[6] = (v >> 8) & 0xFF; ptr[7] = v & 0xFF;
    }
  }

  uint64_t read64(uint32_t addr) {
    uint8_t *ptr = get_ptr(addr);
    if (!ptr) return 0;
    return ((uint64_t)ptr[0] << 56) | ((uint64_t)ptr[1] << 48) | ((uint64_t)ptr[2] << 40) | ((uint64_t)ptr[3] << 32) |
           ((uint64_t)ptr[4] << 24) | ((uint64_t)ptr[5] << 16) | ((uint64_t)ptr[6] << 8) | ptr[7];
  }
  void write64(uint32_t addr, uint64_t value) {
    uint32_t paddr = addr & 0x3FFFFFFF;
    if (g_watch_addr && (paddr & ~7u) == (g_watch_addr & 0x3FFFFFF8))
      watch_hit(addr, value >> 32, 64);

    uint8_t *ptr = get_ptr(addr);
    if (!ptr) return;
    ptr[0] = value >> 56; ptr[1] = (value >> 48) & 0xFF; ptr[2] = (value >> 40) & 0xFF; ptr[3] = (value >> 32) & 0xFF;
    ptr[4] = (value >> 24) & 0xFF; ptr[5] = (value >> 16) & 0xFF; ptr[6] = (value >> 8) & 0xFF; ptr[7] = value & 0xFF;
  }
  double read_f64(uint32_t addr) { 
      uint8_t *ptr = get_ptr(addr);
      if (ptr) {
          uint64_t val = ((uint64_t)ptr[0] << 56) | ((uint64_t)ptr[1] << 48) | ((uint64_t)ptr[2] << 40) | ((uint64_t)ptr[3] << 32) |
                         ((uint64_t)ptr[4] << 24) | ((uint64_t)ptr[5] << 16) | ((uint64_t)ptr[6] << 8) | ptr[7];
          double f; std::memcpy(&f, &val, 8); return f;
      }
      return 0.0;
  }

};

// The generated code writes "++ctx.inst_count" after every guest instruction.
// Nothing needs an exact count, so the increment costs nothing and the
// callback poll advances the value instead. It stays odd, which keeps the
// "count % N == 0" progress messages in the generated code silent.
struct GuestCounter {
  uint64_t value = 1;
  NWII_FORCEINLINE GuestCounter& operator++() { return *this; }
  NWII_FORCEINLINE GuestCounter& operator+=(uint64_t) { return *this; }
  NWII_FORCEINLINE operator uint64_t() const { return value; }
  void advance(uint64_t n) { value += n * 2; }
};

// The Wii's reciprocal square root is a table estimate, never exact. The game relies on that:
// with an exact one a normalised axis comes out as 1.0, its small parts are rounded away, and
// turning an object straight up flattens its matrix (Spider-Rabbid's rockets).
inline double frsqrte_estimate(double value) {
  static constexpr struct { uint32_t base, step; } table[32] = {
      {0x3ffa000, 0x7a4}, {0x3c29000, 0x700}, {0x38aa000, 0x670}, {0x3572000, 0x5f2},
      {0x3279000, 0x584}, {0x2fb7000, 0x524}, {0x2d26000, 0x4cc}, {0x2ac0000, 0x47e},
      {0x2881000, 0x43a}, {0x2665000, 0x3fa}, {0x2468000, 0x3c2}, {0x2287000, 0x38e},
      {0x20c1000, 0x35e}, {0x1f12000, 0x332}, {0x1d79000, 0x30a}, {0x1bf4000, 0x2e6},
      {0x1a7e800, 0x568}, {0x17cb800, 0x4f3}, {0x1552800, 0x48d}, {0x130c000, 0x435},
      {0x10f2000, 0x3e7}, {0x0eff000, 0x3a2}, {0x0d2e000, 0x365}, {0x0b7c000, 0x32e},
      {0x09e5000, 0x2fc}, {0x0867000, 0x2d0}, {0x06ff000, 0x2a8}, {0x05ab800, 0x283},
      {0x046a000, 0x261}, {0x0339800, 0x243}, {0x0218800, 0x226}, {0x0105800, 0x20b}};
  uint64_t bits;
  std::memcpy(&bits, &value, 8);
  uint64_t mantissa = bits & 0xFFFFFFFFFFFFFull;
  int64_t exponent = (int64_t)(bits >> 52); // a set sign makes it 2048 or more
  if (exponent >= 0x7FF || !(bits << 1)) return 1.0 / std::sqrt(value); // negative, infinite, NaN, zero
  if (!exponent) {
    for (exponent = 1; !(mantissa >> 52); --exponent) mantissa <<= 1;
    mantissa &= 0xFFFFFFFFFFFFFull;
  }
  const uint32_t i = (uint32_t)(mantissa >> 37);
  const auto &entry = table[(i >> 11) + ((exponent & 1) ? 0 : 16)];
  // 1023 - (exponent - 1022) / 2, rounded up
  bits = (uint64_t)(1023 - ((exponent - 1021) >> 1)) << 52;
  bits |= (uint64_t)(entry.base - entry.step * (i & 0x7FF)) << 26;
  std::memcpy(&value, &bits, 8);
  return value;
}

struct CPUContext {
  
  std::array<uint32_t, 32> gpr;

  std::array<double, 32> fpr;

  std::array<double, 32> ps1;

  std::array<ConditionField, 8> cr;

  uint32_t pc;    
  uint32_t lr;    
  uint32_t ctr;   
  uint32_t xer;   
  uint32_t msr;   
  uint32_t fpscr; 
  uint32_t srr0;  
  uint32_t srr1;  

  std::array<uint32_t, 8> gqr;
  std::array<uint32_t, 4> sprg; 

  struct BackupState {
    std::array<uint32_t, 32> gpr;
    std::array<double, 32> fpr;
    std::array<double, 32> ps1;
    std::array<ConditionField, 8> cr;
    uint32_t lr;
    uint32_t ctr;
    uint32_t xer;
    uint32_t pc;
    uint32_t srr0;
    uint32_t srr1;
    uint32_t msr;
    uint32_t fpscr;
    std::array<uint32_t, 8> gqr;
    std::array<uint32_t, 4> sprg;
  };
  std::stack<BackupState> backup_stack;
  bool in_callback = false;
  int callback_depth = 0;

  MMU mmu;

  uint32_t exception_pc;
  GuestCounter inst_count;
  
  std::atomic<bool> is_running;
  std::atomic<bool> vblank_pending;
  std::mutex cb_mutex;
  std::queue<CallbackInfo> pending_callbacks;
  
  std::atomic<int> pending_cb_count{0};
  jmp_buf exception_jmp_buf;

  uint32_t reservation_addr = 0xFFFFFFFF;

  

  uint32_t dispatch_saved_ctx = 0;

  
  bool ext_resched_pending = false;

  



  

  
  uint64_t tb_freq = 40500000;
  std::chrono::steady_clock::time_point tb_start =
      std::chrono::steady_clock::now();

  

  
  // The guest time base follows elapsed host time. The virtual clock remains
  // available for diagnostics when explicitly requested.
  uint64_t read_timebase() const {
    static const bool wall = !std::getenv("NWII_LOCKSTEP") &&
                             (std::getenv("NWII_VIRTUAL_TB") == nullptr ||
                              std::getenv("NWII_WALLTB") != nullptr);
    if (wall) {
      uint64_t us = (uint64_t)std::chrono::duration_cast<std::chrono::microseconds>(
                        std::chrono::steady_clock::now() - tb_start)
                        .count();
      return us / 1000000 * tb_freq + us % 1000000 * tb_freq / 1000000;
    }
    return inst_count;
  }

  
  uint64_t dec_value = 0xFFFFFFFF;
  uint64_t dec_written_tb = 0;
  bool dec_irq_pending = false;

  void write_dec(uint32_t v) {
    static const bool sample = std::getenv("NWII_SAMPLE") != nullptr;
    if (sample) {
      static uint64_t n = 0;
      ++n;
      if (n <= 10 || (n % 500) == 0)
        std::cout << "[DEC] mtdec #" << n << " val=" << v << " pc=0x"
                  << std::hex << pc << " lr=0x" << lr << std::dec
                  << " inst=" << inst_count << "\n";
    }
    dec_value = v;
    dec_written_tb = read_timebase();
    dec_irq_pending = (v != 0xFFFFFFFF);
  }

  uint32_t read_dec() {
    uint64_t elapsed = read_timebase() - dec_written_tb;
    if (elapsed >= dec_value)
      return 0;
    return (uint32_t)(dec_value - elapsed);
  }

  bool dec_expired() {
    return dec_irq_pending && (read_timebase() - dec_written_tb) >= dec_value;
  }

  CPUContext() : gpr{0}, fpr{0.0}, ps1{0.0}, cr{}, pc(0), lr(0), ctr(0), xer(0), 
                 msr(0), fpscr(0), srr0(0), srr1(0), gqr{0}, exception_pc(0), is_running(true), vblank_pending(false) {}

  void queue_callback(uint32_t cb, uint32_t arg1, uint32_t arg2, bool is_irq = false) {
    std::lock_guard<std::mutex> lock(cb_mutex);
    pending_callbacks.push({cb, arg1, arg2, is_irq});
    pending_cb_count.fetch_add(1, std::memory_order_relaxed);
  }

  void psq_load(uint32_t frD, uint32_t addr, uint32_t W, uint32_t I) {
    uint32_t gqr_val = gqr[I];
    uint32_t ld_type = (gqr_val >> 16) & 0x7;
    int ld_scale = (gqr_val >> 24) & 0x3F;
    if (ld_scale & 0x20) ld_scale -= 0x40;
    if (ld_type == 0) { // plain floats, by far the most common case
      fpr[frD] = mmu.read_f32(addr);
      ps1[frD] = W == 0 ? (double)mmu.read_f32(addr + 4) : 1.0;
      return;
    }
    float scale = std::ldexp(1.0f, -ld_scale);

    auto load_element = [&](uint32_t a) -> double {
      switch (ld_type) {
      case 0:
        return mmu.read_f32(a);
      case 4:
        return mmu.read8(a) * scale;
      case 5:
        return mmu.read16(a) * scale;
      case 6:
        return (int8_t)mmu.read8(a) * scale;
      case 7:
        return (int16_t)mmu.read16(a) * scale;
      default:
        return 0.0;
      }
    };

    uint32_t elem_size =
        (ld_type == 0) ? 4 : ((ld_type == 4 || ld_type == 6) ? 1 : 2);

    fpr[frD] = load_element(addr);
    if (W == 0) { 
      ps1[frD] = load_element(addr + elem_size);
    } else { 
      ps1[frD] = 1.0;
    }
  }

  void psq_store(uint32_t frS, uint32_t addr, uint32_t W, uint32_t I) {
    uint32_t gqr_val = gqr[I];
    uint32_t st_type = gqr_val & 0x7;
    int st_scale = (gqr_val >> 8) & 0x3F;
    if (st_scale & 0x20) st_scale -= 0x40;
    if (st_type == 0) {
      mmu.write_f32(addr, (float)fpr[frS]);
      if (W == 0) mmu.write_f32(addr + 4, (float)ps1[frS]);
      return;
    }
    float scale = std::ldexp(1.0f, st_scale);

    auto store_element = [&](uint32_t a, double val) {
      switch (st_type) {
      case 0:
        mmu.write_f32(a, (float)val);
        break;
      case 4:
        mmu.write8(a, (uint8_t)(val * scale));
        break;
      case 5:
        mmu.write16(a, (uint16_t)(val * scale));
        break;
      case 6:
        mmu.write8(a, (int8_t)(val * scale));
        break;
      case 7:
        mmu.write16(a, (int16_t)(val * scale));
        break;
      }
    };

    uint32_t elem_size =
        (st_type == 0) ? 4 : ((st_type == 4 || st_type == 6) ? 1 : 2);

    store_element(addr, fpr[frS]);
    if (W == 0) {
      store_element(addr + elem_size, ps1[frS]);
    }
  }

  inline void ps_add(uint32_t D, uint32_t A, uint32_t B) {
    fpr[D] = (float)(fpr[A] + fpr[B]);
    ps1[D] = (float)(ps1[A] + ps1[B]);
  }
  inline void ps_sub(uint32_t D, uint32_t A, uint32_t B) {
    fpr[D] = (float)(fpr[A] - fpr[B]);
    ps1[D] = (float)(ps1[A] - ps1[B]);
  }
  inline void ps_mul(uint32_t D, uint32_t A, uint32_t C) {
    fpr[D] = (float)(fpr[A] * fpr[C]);
    ps1[D] = (float)(ps1[A] * ps1[C]);
  }
  inline void ps_madd(uint32_t D, uint32_t A, uint32_t C, uint32_t B) {
    fpr[D] = (float)(exact_fma(fpr[A], fpr[C], fpr[B]));
    ps1[D] = (float)(exact_fma(ps1[A], ps1[C], ps1[B]));
  }
  inline void ps_msub(uint32_t D, uint32_t A, uint32_t C, uint32_t B) {
    fpr[D] = (float)(exact_fma(fpr[A], fpr[C], -fpr[B]));
    ps1[D] = (float)(exact_fma(ps1[A], ps1[C], -ps1[B]));
  }
  inline void ps_nmadd(uint32_t D, uint32_t A, uint32_t C, uint32_t B) {
    fpr[D] = (float)(-exact_fma(fpr[A], fpr[C], fpr[B]));
    ps1[D] = (float)(-exact_fma(ps1[A], ps1[C], ps1[B]));
  }
  inline void ps_nmsub(uint32_t D, uint32_t A, uint32_t C, uint32_t B) {
    fpr[D] = (float)(-exact_fma(fpr[A], fpr[C], -fpr[B]));
    ps1[D] = (float)(-exact_fma(ps1[A], ps1[C], -ps1[B]));
  }
  inline void ps_div(uint32_t D, uint32_t A, uint32_t B) {
    fpr[D] = (float)(fpr[A] / fpr[B]);
    ps1[D] = (float)(ps1[A] / ps1[B]);
  }
  inline void ps_sum0(uint32_t D, uint32_t A, uint32_t C, uint32_t B) {

    
    double s = fpr[A] + ps1[B];
    double t = ps1[C];
    fpr[D] = (float)s;
    ps1[D] = (float)t;
  }
  inline void ps_sum1(uint32_t D, uint32_t A, uint32_t C, uint32_t B) {
    
    double s = fpr[C];
    double t = fpr[A] + ps1[B];
    fpr[D] = (float)s;
    ps1[D] = (float)t;
  }
  inline void ps_muls0(uint32_t D, uint32_t A, uint32_t C) {
    double factor = fpr[C];
    fpr[D] = (float)(fpr[A] * factor);
    ps1[D] = (float)(ps1[A] * factor);
  }
  inline void ps_muls1(uint32_t D, uint32_t A, uint32_t C) {
    fpr[D] = (float)(fpr[A] * ps1[C]);
    ps1[D] = (float)(ps1[A] * ps1[C]);
  }
  inline void ps_madds0(uint32_t D, uint32_t A, uint32_t C, uint32_t B) {
    double factor = fpr[C];
    fpr[D] = (float)(exact_fma(fpr[A], factor, fpr[B]));
    ps1[D] = (float)(exact_fma(ps1[A], factor, ps1[B]));
  }
  inline void ps_madds1(uint32_t D, uint32_t A, uint32_t C, uint32_t B) {
    fpr[D] = (float)(exact_fma(fpr[A], ps1[C], fpr[B]));
    ps1[D] = (float)(exact_fma(ps1[A], ps1[C], ps1[B]));
  }
  inline void ps_sel(uint32_t D, uint32_t A, uint32_t C, uint32_t B) {
    fpr[D] = (fpr[A] >= 0.0) ? fpr[C] : fpr[B];
    ps1[D] = (ps1[A] >= 0.0) ? ps1[C] : ps1[B];
  }
  inline void ps_mr(uint32_t D, uint32_t B) {
    fpr[D] = fpr[B];
    ps1[D] = ps1[B];
  }
  inline void ps_neg(uint32_t D, uint32_t B) {
    fpr[D] = -fpr[B];
    ps1[D] = -ps1[B];
  }
  inline void ps_abs(uint32_t D, uint32_t B) {
    fpr[D] = std::abs(fpr[B]);
    ps1[D] = std::abs(ps1[B]);
  }
  inline void ps_nabs(uint32_t D, uint32_t B) {
    fpr[D] = -std::abs(fpr[B]);
    ps1[D] = -std::abs(ps1[B]);
  }

  
  inline void ps_merge00(uint32_t D, uint32_t A, uint32_t B) {
    double a = fpr[A], b = fpr[B];
    fpr[D] = a; ps1[D] = b;
  }
  inline void ps_merge01(uint32_t D, uint32_t A, uint32_t B) {
    double a = fpr[A], b = ps1[B];
    fpr[D] = a; ps1[D] = b;
  }
  inline void ps_merge10(uint32_t D, uint32_t A, uint32_t B) {
    double a = ps1[A], b = fpr[B];
    fpr[D] = a; ps1[D] = b;
  }
  inline void ps_merge11(uint32_t D, uint32_t A, uint32_t B) {
    double a = ps1[A], b = ps1[B];
    fpr[D] = a; ps1[D] = b;
  }
  inline void ps_cmpu0(uint32_t crD, uint32_t A, uint32_t B) {
    bool un = std::isnan(fpr[A]) || std::isnan(fpr[B]);
    cr[crD].lt = !un && (fpr[A] < fpr[B]);
    cr[crD].gt = !un && (fpr[A] > fpr[B]);
    cr[crD].eq = !un && (fpr[A] == fpr[B]);
    cr[crD].so = un;
  }
  inline void ps_cmpo0(uint32_t crD, uint32_t A, uint32_t B) {
    bool un = std::isnan(fpr[A]) || std::isnan(fpr[B]);
    cr[crD].lt = !un && (fpr[A] < fpr[B]);
    cr[crD].gt = !un && (fpr[A] > fpr[B]);
    cr[crD].eq = !un && (fpr[A] == fpr[B]);
    cr[crD].so = un;
  }
  inline void ps_cmpu1(uint32_t crD, uint32_t A, uint32_t B) {
    bool un = std::isnan(ps1[A]) || std::isnan(ps1[B]);
    cr[crD].lt = !un && (ps1[A] < ps1[B]);
    cr[crD].gt = !un && (ps1[A] > ps1[B]);
    cr[crD].eq = !un && (ps1[A] == ps1[B]);
    cr[crD].so = un;
  }
  inline void ps_cmpo1(uint32_t crD, uint32_t A, uint32_t B) {
    bool un = std::isnan(ps1[A]) || std::isnan(ps1[B]);
    cr[crD].lt = !un && (ps1[A] < ps1[B]);
    cr[crD].gt = !un && (ps1[A] > ps1[B]);
    cr[crD].eq = !un && (ps1[A] == ps1[B]);
    cr[crD].so = un;
  }
};

void hle_set_ipc_arm_msg(uint32_t req_addr);
void micro_interpret(CPUContext& ctx, uint32_t opcode, uint32_t pc);

bool interpret_one(CPUContext& ctx);
void interpret_step(CPUContext& ctx);
void add_recompiled_range(uint32_t start, uint32_t end);
bool in_recompiled_code(uint32_t pc);

extern bool g_trace_calls;
void trace_call(uint32_t func_addr, CPUContext& ctx);




void note_null_call(uint32_t site, uint32_t lr);

} 
} 
