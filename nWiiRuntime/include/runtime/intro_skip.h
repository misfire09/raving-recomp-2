#pragma once
namespace nwii::runtime {
struct CPUContext;
bool intro_skip_requested(CPUContext& ctx);
void intro_trace(CPUContext& ctx, unsigned phase, const char* description);
void frame_sync_trace(CPUContext& ctx, unsigned phase, const char* description);
bool scene_transition_trace_active();
void scene_transition_trace(CPUContext& ctx, unsigned phase, const char* description);
void scheduler_lock_trace(CPUContext& ctx, bool acquiring);
void scheduler_lock_snapshot(CPUContext& ctx);
}
