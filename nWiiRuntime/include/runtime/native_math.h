#pragma once
#include <string>
#include <cstdint>

namespace nwii::runtime {
struct CPUContext;

// Native versions of the game's busiest geometry and copy routines. Each returns
// false, having changed nothing, when it cannot handle the call.
bool native_compute_normals(CPUContext& ctx);
bool native_serial_skin(CPUContext& ctx);
bool native_mul_matrix_simple(CPUContext& ctx);
bool native_copy_longs(CPUContext& ctx);
// Refuses a copy larger than all of the console's memory and logs who asked for it.
bool native_refuse_copy(CPUContext& ctx);
// "address address ...": the callers saved on the game's stack, nearest first.
std::string guest_callers(CPUContext& ctx);
bool native_fill_mem(CPUContext& ctx);
bool native_sqrt(CPUContext& ctx);
bool native_make_ogl_matrix(CPUContext& ctx);
bool native_orthonormalize(CPUContext& ctx);
bool native_plain_vertex_colors(CPUContext& ctx);
// AI_EvalKeyword_call (801E5A84): true when the call was skipped.
bool native_skip_wrong_object_call(CPUContext& ctx);
bool native_copy_colors(CPUContext& ctx, uint32_t a, uint32_t b, uint32_t set, uint32_t flip,
                        uint32_t list, uint32_t count);

// Calls the function in the count register the way a direct call is made. False when
// it did not come back to `back`, and the caller has to return.
bool call_through_ctr(CPUContext& ctx, uint32_t back);
} // namespace nwii::runtime
