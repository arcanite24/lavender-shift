// Title waits that spin (ported from Pinyon Shift's src/guest_native/title_waits.cpp).
//
// The render thread's frame function (FH2 TU2 sub_82617D30) returns early when
// the simulation has no new frame for it, after rebuilding the gamma ramp,
// reading the time and calling SleepEx(0, TRUE) (the wrapper sub_82BF0D50 at
// 0x82618530, return address 0x82618534). The host returns from a zero
// alertable sleep at once, so while the render thread waits for the simulation
// it runs that path back to back.
//
// With lavender_render_idle_sleep_us > 0 (25 us default), calls from that site
// wait on a sub-quantum _mm_pause() poll against the exact TU2 published-frame
// counter (r24 + 120) and queue depth (r24 + 60 / r24 + 128) up to 500 us
// (waking in <1 us as soon as a new frame is published), or on WaitUntil when
// >= 500 us, then decline so the original SleepEx(0, TRUE) still delivers APCs.

#include <atomic>
#include <bit>
#include <chrono>
#include <cstdint>
#include <thread>
#if defined(_M_X64) || defined(__x86_64__)
#include <immintrin.h>
#endif

#include <rex/cs_scheduler.h>
#include <rex/cvar.h>
#include <rex/ppc/context.h>
#include <rex/system/xmemory.h>
#include <rex/thread.h>

#include "guest_native/guest_native.h"
#include "guest_native/render_profile.h"

REXCVAR_DEFINE_UINT32(
    lavender_render_idle_sleep_us, 25, "Lavender Shift",
    "Microseconds the render thread sleeps when it has no new frame to draw, instead of "
    "yielding and polling again (0 = the title's own spin; <500 = sub-quantum wait with "
    "instant guest frame-ready wake on desktop)")
    .lifecycle(rex::cvar::Lifecycle::kHotReload);

namespace lavender_shift::guest_native {
namespace {

// Return address of the render frame's idle SleepEx(0, TRUE) in sub_82617D30
// (call bl 0x82BF0D50 at 0x82618530).
constexpr uint32_t kRenderIdleReturn = 0x82618534u;

inline uint32_t LoadGuestBe32Acquire(const uint8_t* base, uint32_t address) {
  const uint8_t* ptr = base + address + rex::memory::detail::PhysicalHostOffset(address);
  const auto* a = reinterpret_cast<const std::atomic<uint32_t>*>(ptr);
  return std::byteswap(a->load(std::memory_order_acquire));
}

inline uint32_t GuestQueueDepth(const uint8_t* base, uint32_t queue_addr) {
  // TU2 sub_82404DD0(r24): *(r24 + 60) != 0 ? 1 : *(r24 + 128).
  if (LoadGuestBe32Acquire(base, queue_addr + 60u) != 0u) return 1u;
  return LoadGuestBe32Acquire(base, queue_addr + 128u);
}

inline bool GuestQueueReady(const uint8_t* base, uint32_t queue_addr, uint32_t last_rendered,
                            uint32_t mode_flag) {
  // TU2 sub_82D90A88(r24): *(r24 + 120) is the published sim frame counter.
  if (LoadGuestBe32Acquire(base, queue_addr + 120u) <= last_rendered) return false;
  if (mode_flag == 2u) {
    return GuestQueueDepth(base, queue_addr) != 0u;
  }
  return true;
}

bool SleepIdle(PPCContext& ctx, uint8_t* base) {
  const uint32_t sleep_us = REXCVAR_GET(lavender_render_idle_sleep_us);
  if (sleep_us && ctx.r3.u32 == 0 && static_cast<uint32_t>(ctx.lr) == kRenderIdleReturn) {
    const auto t0 = std::chrono::steady_clock::now();
    auto& prof = GetRenderProfileCounters();
    bool woke_early = false;
    const uint32_t r31 = ctx.r31.u32;
    const uint32_t r24 = ctx.r24.u32;
    const bool can_poll = base && r31 >= 0x10000u && r24 == r31 + 2520u &&
                          r31 < 0xDFFFE000u && ((r31 & 3u) == 0u);
    const uint32_t last_rendered = can_poll ? LoadGuestBe32Acquire(base, r31 + 2380u) : 0u;
    const uint32_t mode_flag = can_poll ? LoadGuestBe32Acquire(base, r31 + 3248u) : 0u;
    bool queue_empty = false;
    if (can_poll) {
      if (prof.tu2_render_queue_addr.load(std::memory_order_relaxed) != r24) {
        prof.tu2_render_queue_addr.store(r24, std::memory_order_relaxed);
      }
      if (prof.tu2_render_queue_mode.load(std::memory_order_relaxed) != mode_flag) {
        prof.tu2_render_queue_mode.store(mode_flag, std::memory_order_relaxed);
      }
      const uint32_t qd = GuestQueueDepth(base, r24);
      prof.queue_depth_sum.fetch_add(qd, std::memory_order_relaxed);
      prof.queue_depth_samples.fetch_add(1u, std::memory_order_relaxed);
      if (ctx.r22.u32 <= last_rendered) {
        prof.sleep_r22_misses.fetch_add(1u, std::memory_order_relaxed);
      } else {
        prof.sleep_b38_misses.fetch_add(1u, std::memory_order_relaxed);
        queue_empty = (mode_flag == 2u && qd == 0u);
      }
    }
    if (queue_empty) {
      OnRenderQueueEmpty();
    }
    if (rex::cs_scheduler::InActor()) {
      rex::cs_scheduler::Sleep(uint64_t(sleep_us) * 1000);
    } else if (sleep_us >= 500u) {
      rex::thread::WaitUntil(t0 + std::chrono::microseconds(sleep_us));
    } else {
      // Windows SetWaitableTimer floors to ~542 us even for 25 us requests.
      // Poll the exact TU2 published-frame counter briefly with _mm_pause() (up to
      // clamp(sleep_us, 25..60) us) for <1 us frame-ready wake, then yield the core
      // so simulation/physics/audio/Vulkan threads are never starved when step_gate holds.
      const uint32_t spin_cap_us = sleep_us < 60u ? sleep_us : 60u;
      const auto deadline = t0 + std::chrono::microseconds(spin_cap_us);
      uint32_t spins = 0u;
      while (true) {
        if (can_poll && GuestQueueReady(base, r24, last_rendered, mode_flag)) {
          woke_early = true;
          break;
        }
        if (((++spins) & 31u) == 0u && std::chrono::steady_clock::now() >= deadline) {
          break;
        }
#if defined(_M_X64) || defined(__x86_64__)
        _mm_pause();
#endif
      }
      if (woke_early) {
        prof.sleep_wakes.fetch_add(1u, std::memory_order_relaxed);
      } else {
        std::this_thread::yield();
      }
    }
    prof.sleep_calls.fetch_add(1u, std::memory_order_relaxed);
    prof.sleep_ns.fetch_add(
        uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
                     std::chrono::steady_clock::now() - t0)
                     .count()),
        std::memory_order_relaxed);
  }
  return false;
}

bool SleepEnabled() { return REXCVAR_GET(lavender_render_idle_sleep_us) != 0; }

Replacement sleep_replacement = {
    .name = "title.sleep_ex",
    .guest_address = 0x82BF0D50u,
    .guest_code_size = 56,
    .guest_code_fnv1a = 0x55426CA58921F8BEull,
    .returns = kReturnR3,
    .enabled = SleepEnabled,
    .native = SleepIdle,
    .written = nullptr,
};

}  // namespace
}  // namespace lavender_shift::guest_native

LAVENDER_GUEST_NATIVE(82BF0D50, ::lavender_shift::guest_native::sleep_replacement)
