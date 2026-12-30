#pragma once

#include <atomic>
#include <cstdint>

namespace lavender_shift::guest_native {

// Lock-free relaxed counters for periodic 600-frame RenderThreadProfile logging
// of the render/swap thread and simulation thread.
struct RenderProfileCounters {
  std::atomic<uint64_t> cull_calls{0};
  std::atomic<uint64_t> model_calls{0};
  std::atomic<uint64_t> model_p9_calls{0};
  std::atomic<uint64_t> model_v48_ns{0};
  std::atomic<uint64_t> model_tot_ns{0};
  std::atomic<uint64_t> pass9b18_calls{0};
  std::atomic<uint64_t> pass9b18_p9_ns{0};
  std::atomic<uint64_t> pass9b18_other_ns{0};
  std::atomic<uint64_t> sleep_calls{0};
  std::atomic<uint64_t> sleep_ns{0};
  std::atomic<uint64_t> sleep_r22_misses{0};
  std::atomic<uint64_t> sleep_b38_misses{0};
  std::atomic<uint64_t> sleep_wakes{0};
  std::atomic<uint64_t> queue_depth_sum{0};
  std::atomic<uint64_t> queue_depth_samples{0};
  std::atomic<uint32_t> tu2_render_queue_addr{0};
  std::atomic<uint32_t> tu2_render_queue_mode{0};
  std::atomic<uint64_t> gate_raises{0};
  std::atomic<uint64_t> gate_holds{0};
  std::atomic<uint64_t> gate_swap_raises{0};
  std::atomic<uint64_t> gate_timeouts{0};
  std::atomic<uint64_t> gate_realigns{0};
  std::atomic<uint64_t> e078_ns{0};
  std::atomic<uint64_t> ui_full_calls{0};
  std::atomic<uint64_t> ui_skip_calls{0};
};

inline RenderProfileCounters& GetRenderProfileCounters() {
  static RenderProfileCounters s_counters;
  return s_counters;
}

// Breaks a sim/render ping-pong if render is asleep on an empty TU2 render
// queue (sub_82404DD0(r24) == 0) while step_gate holds the simulation thread.
void OnRenderQueueEmpty();

// Called from LavenderObserveSimulationDelta (simulation thread) and
// LavenderObserveGraphicsFrame (render/swap thread) to drive backpressure
// pacing, periodic RenderThreadProfile logs, and deferred SQL index setup.
void NoteSimulationStep(double seconds);
void NoteTitleSwap();

}  // namespace lavender_shift::guest_native
