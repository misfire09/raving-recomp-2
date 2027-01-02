#pragma once
// Support for generated functions whose guest registers live in local variables
// (see localize_registers.py). The operations match CPUContext's member versions.
#include "runtime/cpu_context.h"

namespace nwii::runtime::local {

// Loops poll for interrupts on every 16th pass. Registers are written back to
// the context only then.
#ifndef NWII_LOOP_POLL_MASK
#define NWII_LOOP_POLL_MASK 15u
#endif

#define NWII_PS_BINARY(name, expr0, expr1)                                              \
  NWII_FORCEINLINE void name(double& d0, double& d1, double a0, double a1, double b0, double b1) { \
    const double r0 = (expr0), r1 = (expr1); d0 = r0; d1 = r1; }
NWII_PS_BINARY(ps_add, (float)(a0 + b0), (float)(a1 + b1))
NWII_PS_BINARY(ps_sub, (float)(a0 - b0), (float)(a1 - b1))
NWII_PS_BINARY(ps_mul, (float)(a0 * b0), (float)(a1 * b1))
NWII_PS_BINARY(ps_div, (float)(a0 / b0), (float)(a1 / b1))
NWII_PS_BINARY(ps_merge00, a0, b0)
NWII_PS_BINARY(ps_merge01, a0, b1)
NWII_PS_BINARY(ps_merge10, a1, b0)
NWII_PS_BINARY(ps_merge11, a1, b1)
NWII_PS_BINARY(ps_muls0, (float)(a0 * b0), (float)(a1 * b0))
NWII_PS_BINARY(ps_muls1, (float)(a0 * b1), (float)(a1 * b1))
#undef NWII_PS_BINARY
#define NWII_PS_UNARY(name, op)                                                         \
  NWII_FORCEINLINE void name(double& d0, double& d1, double b0, double b1) {            \
    const double r0 = op(b0), r1 = op(b1); d0 = r0; d1 = r1; }
NWII_PS_UNARY(ps_mr, +)
NWII_PS_UNARY(ps_neg, -)
NWII_PS_UNARY(ps_abs, std::abs)
NWII_PS_UNARY(ps_nabs, -std::abs)
#undef NWII_PS_UNARY
// Operand order follows the generated calls: D, A, C, B.
#define NWII_PS_TERNARY(name, expr0, expr1)                                             \
  NWII_FORCEINLINE void name(double& d0, double& d1, double a0, double a1, double c0,   \
                             double c1, double b0, double b1) {                         \
    const double r0 = (expr0), r1 = (expr1); d0 = r0; d1 = r1; }
NWII_PS_TERNARY(ps_madd, (float)exact_fma(a0, c0, b0), (float)exact_fma(a1, c1, b1))
NWII_PS_TERNARY(ps_msub, (float)exact_fma(a0, c0, -b0), (float)exact_fma(a1, c1, -b1))
NWII_PS_TERNARY(ps_nmadd, (float)(-exact_fma(a0, c0, b0)), (float)(-exact_fma(a1, c1, b1)))
NWII_PS_TERNARY(ps_nmsub, (float)(-exact_fma(a0, c0, -b0)), (float)(-exact_fma(a1, c1, -b1)))
NWII_PS_TERNARY(ps_madds0, (float)exact_fma(a0, c0, b0), (float)exact_fma(a1, c0, b1))
NWII_PS_TERNARY(ps_madds1, (float)exact_fma(a0, c1, b0), (float)exact_fma(a1, c1, b1))
NWII_PS_TERNARY(ps_sum0, (float)(a0 + b1), (float)c1)
NWII_PS_TERNARY(ps_sum1, (float)c0, (float)(a0 + b1))
NWII_PS_TERNARY(ps_sel, (a0 >= 0.0) ? c0 : b0, (a1 >= 0.0) ? c1 : b1)
#undef NWII_PS_TERNARY

NWII_NOINLINE inline void psq_load_scaled(CPUContext& ctx, double& d0, double& d1, uint32_t addr,
                                          uint32_t W, uint32_t gqr) {
  const uint32_t type = (gqr >> 16) & 7;
  int scale_bits = (gqr >> 24) & 0x3F;
  if (scale_bits & 0x20) scale_bits -= 0x40;
  const float scale = std::ldexp(1.0f, -scale_bits);
  auto element = [&](uint32_t a) -> double {
    switch (type) {
    case 4: return ctx.mmu.read8(a) * scale;
    case 5: return ctx.mmu.read16(a) * scale;
    case 6: return (int8_t)ctx.mmu.read8(a) * scale;
    case 7: return (int16_t)ctx.mmu.read16(a) * scale;
    default: return 0.0;
    }
  };
  const double r0 = element(addr);
  const double r1 = W == 0 ? element(addr + ((type == 4 || type == 6) ? 1 : 2)) : 1.0;
  d0 = r0; d1 = r1;
}
NWII_FORCEINLINE void psq_load(CPUContext& ctx, double& d0, double& d1, uint32_t addr, uint32_t W,
                               uint32_t I) {
  const uint32_t gqr = ctx.gqr[I];
  if (((gqr >> 16) & 7) == 0) {
    d0 = ctx.mmu.read_f32(addr);
    d1 = W == 0 ? (double)ctx.mmu.read_f32(addr + 4) : 1.0;
  } else {
    double r0, r1;
    psq_load_scaled(ctx, r0, r1, addr, W, gqr);
    d0 = r0; d1 = r1;
  }
}
NWII_NOINLINE inline void psq_store_scaled(CPUContext& ctx, double s0, double s1, uint32_t addr,
                                           uint32_t W, uint32_t gqr) {
  const uint32_t type = gqr & 7;
  int scale_bits = (gqr >> 8) & 0x3F;
  if (scale_bits & 0x20) scale_bits -= 0x40;
  const float scale = std::ldexp(1.0f, scale_bits);
  auto element = [&](uint32_t a, double v) {
    switch (type) {
    case 4: ctx.mmu.write8(a, (uint8_t)(v * scale)); break;
    case 5: ctx.mmu.write16(a, (uint16_t)(v * scale)); break;
    case 6: ctx.mmu.write8(a, (int8_t)(v * scale)); break;
    case 7: ctx.mmu.write16(a, (int16_t)(v * scale)); break;
    }
  };
  element(addr, s0);
  if (W == 0) element(addr + ((type == 4 || type == 6) ? 1 : 2), s1);
}
NWII_FORCEINLINE void psq_store(CPUContext& ctx, double s0, double s1, uint32_t addr, uint32_t W,
                                uint32_t I) {
  const uint32_t gqr = ctx.gqr[I];
  if ((gqr & 7) == 0) {
    ctx.mmu.write_f32(addr, (float)s0);
    if (W == 0) ctx.mmu.write_f32(addr + 4, (float)s1);
  } else {
    psq_store_scaled(ctx, s0, s1, addr, W, gqr);
  }
}

} // namespace nwii::runtime::local
