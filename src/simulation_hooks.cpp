// The simulation step's time delta. FH2 stores each step's delta, in
// seconds, at owner+448 (TU v2 0x823FDEF4, the same store as FH1 v4
// 0x8241DC44; mapped by Pinyon's address mapper and checked by the store
// instruction). The hook feeds the SDK's simulation counters, so the perf
// CSV shows steps per second and simulated seconds per second.

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <thread>

#include <rex/cvar.h>
#include <rex/perf/counter.h>
#include <rex/ppc/context.h>
#include <rex/thread.h>

#include "achievements/achievement_progress.h"
#include "ai_driver.h"
#include "audio_mix.h"
#include "camera_editor.h"
#include "cheats.h"
#include "cheats_actions.h"
#include "cheats_map.h"
#include "cheats_travel.h"
#include "dev_options.h"
#include "dlc_token_unlocks.h"
#include "dlc_treasure_map.h"
#include "graphics_hooks.h"
#include "guest_memory.h"
#include "guest_native/render_profile.h"
#include "head_tracking/head_tracking.h"
#include "hud_toggle.h"
#include "mod/mod_host.h"
#include "native_renderer/forzatech_bridge/forzatech_bridge.h"
#include "oracle_trace.h"
#include "render_settings.h"
#include "simulation_hooks.h"
#include "stall_dump.h"
#include "telemetry/telemetry_probe.h"
#include "trainer.h"
#include "wide_view.h"
#include "diagnostics.h"
#include "diagnostics/cpu_profiler.h"
#include "ui/music.h"

REXCVAR_DEFINE_BOOL(lavender_simulation_log, false, "Lavender Shift",
                    "Log the simulation's steps and simulated seconds per host second every "
                    "10 s")
    .lifecycle(rex::cvar::Lifecycle::kHotReload);

namespace {
// lavender_simulation_log: steps and simulated time against host time.
void LogSimulationRate(double seconds) {
  static uint64_t steps = 0;
  static double simulated = 0.0;
  static std::chrono::steady_clock::time_point start{};
  const auto now = std::chrono::steady_clock::now();
  if (start == std::chrono::steady_clock::time_point{}) start = now;
  ++steps;
  simulated += seconds;
  const double host = std::chrono::duration<double>(now - start).count();
  if (host < 10.0) return;
  lavender_shift::diagnostics::RecordEvent(
      "simulation.rate", {{"steps_per_second", std::to_string(double(steps) / host)},
                          {"simulated_per_second", std::to_string(simulated / host)}});
  steps = 0;
  simulated = 0.0;
  start = now;
}
}  // namespace

void LavenderCoherentSimStep() {
  lavender_shift::native_renderer::forzatech_bridge::PublishCoherentSimPoseSnapshot();
}

void LavenderObserveParticleMgr(PPCRegister& r4) {
  lavender_shift::native_renderer::forzatech_bridge::ObserveParticleSystemManager(r4.u32);
}

void LavenderObserveParticleMgrComp(PPCRegister& r30) {
  if (r30.u32 >= 0x10000u) {
    lavender_shift::native_renderer::forzatech_bridge::ObserveParticleSystemManager(r30.u32 + 16u);
  }
}

void LavenderClearParticleMgrComp(PPCRegister& r3) {
  if (r3.u32 >= 0x10000u) {
    lavender_shift::native_renderer::forzatech_bridge::ClearParticleSystemManager(r3.u32 + 16u);
  }
}

void LavenderObserveSimulationDelta(PPCRegister& f31) {
  {
    thread_local int64_t title_cpu_ns = 0;
    const int64_t cpu_ns = rex::perf::CurrentThreadCpuTimeNs();
    if (title_cpu_ns && cpu_ns >= title_cpu_ns) {
      const int64_t delta_ns = cpu_ns - title_cpu_ns;
      if (lavender_shift::diagnostics::IsCpuProfilerEnabled()) {
        lavender_shift::diagnostics::AddCpuStageNs(
            lavender_shift::diagnostics::CpuStage::kSimStep, delta_ns);
      }
    }
    title_cpu_ns = cpu_ns;
  }
  const double seconds = f31.f64;
  if (!std::isfinite(seconds) || seconds < 0.0 || seconds > 0.25) {
    PROFILE_SIMULATION_DELTA_INVALID();
    return;
  }
  if (REXCVAR_GET(lavender_simulation_log)) LogSimulationRate(seconds);
  PROFILE_SIMULATION_TICK();
  PROFILE_SIMULATION_TIME_NS(int64_t(std::llround(seconds * 1e9)));
  lavender_shift::guest_native::NoteSimulationStep(seconds);
  lavender_shift::hud::Update();
  lavender_shift::graphics::ApplyMotionBlur();
  lavender_shift::render_settings::Apply();
  lavender_shift::dev_options::Update();
  lavender_shift::wide_view::Update();
  lavender_shift::ai_driver::Update();
  lavender_shift::camera_editor::Update();
  // A world exists from free roam on; the title has none (mode -1).
  lavender_shift::music::SetInGame(lavender_shift::ai_driver::GameMode() != 0xFFFFFFFFu);
  lavender_shift::audio_mix::Update();
  lavender_shift::trainer::Update(seconds);
  {
    lavender_shift::dlc::ScopedReadablePageCache dlc_cache;
    lavender_shift::cheats::UpdateLiveActions(seconds);
    lavender_shift::cheats::UpdateCollectibleMarkers();
    lavender_shift::cheats::UpdateDestinations();
    lavender_shift::dlc::UpdateTreasureMap();
    lavender_shift::dlc::UpdateTokenUnlocks();
  }
  lavender_shift::achievements::Update();
  lavender_shift::mod::RunGuestTasks();
  if (lavender_shift::mod::HasSubscribers(LAVENDER_HOOK_FRAME_TICK)) {
    LavenderHookEvent ev{};
    ev.hook = LAVENDER_HOOK_FRAME_TICK;
    ev.floats[0] = seconds;
    lavender_shift::mod::Dispatch(ev);
  }
  lavender_shift::telemetry::Update();
  lavender_shift::head_tracking::Update();
  lavender_shift::oracle_trace::OnSimulationStep(seconds);
  lavender_shift::graphics::LogHookCalls();
  lavender_shift::stall::NoteFrame();
}

// FH2's render job queue keeps its producer at most twice its threshold ahead
// of the job thread by yielding, then gives up after 1000 yields and posts
// anyway (counter at r1+84). On the 360 those yields outlast a render-thread
// stall; on the host a yield returns at once, and in FH1 a slow GPU frame let
// the main thread queue hundreds of jobs, overrun the render thread's slots
// and crash or hang. Pinyon Shift's fix, at the same site (TU v2 0x82405248,
// FH1 v4 0x82424FB0, identical instructions): before each yield after the
// first pass, sleep 50 us and hold the counter up, for at most two seconds.
REXCVAR_DEFINE_BOOL(lavender_throttle_render_jobs, true, "Lavender Shift",
                    "Wait in host time when the render job queue is full, as the 360's "
                    "yields did, instead of overrunning the render thread");

void LavenderThrottleRenderJobs(PPCRegister& r1) {
  if (!REXCVAR_GET(lavender_throttle_render_jobs)) return;
  using Clock = std::chrono::steady_clock;
  constexpr uint32_t kIterations = 1000;
  constexpr auto kLimit = std::chrono::seconds(2);
  thread_local Clock::time_point started;
  const uint32_t counter = r1.u32 + 84;
  const uint32_t left = lavender_shift::guest::LoadU32(counter);
  const Clock::time_point now = Clock::now();
  if (left >= kIterations) {
    started = now;
    return;  // The first pass yields as before; usually that is enough.
  }
  if (now - started < kLimit) {
    if (left < 2) lavender_shift::guest::StoreU32(counter, 2);
    std::this_thread::sleep_for(std::chrono::microseconds(50));
  }
}

// The swap interrupt targets the next vblank when the swap arrives more than
// its threshold (20 % of a display period) after the latest vblank. When two
// guest vblanks (one frame at 60) have already passed since the previous
// swap's target, the frame is late anyway: report it as on time (r7, the
// percent late, to 0) so it flips now instead of a vblank later. r8 is the
// previous target, r10 the current vblank count. Pinyon Shift's DR-5.2, at
// the same site (TU v2 0x82B71844, FH1 v4 0x82AABDB4, identical).
REXCVAR_DEFINE_BOOL(lavender_release_late_swaps, true, "Lavender Shift",
                    "Flip a frame that is already a whole frame late at once instead of "
                    "holding it for the next vblank");

void LavenderReleaseLateSwap(PPCRegister& r7, PPCRegister& r8, PPCRegister& r10) {
  if (REXCVAR_GET(lavender_release_late_swaps) && r10.u32 - r8.u32 >= 2) {
    r7.u64 = 0;
  }
}

namespace lavender_shift::simulation {
uint64_t RenderIdleCalls() {
  return lavender_shift::guest_native::GetRenderProfileCounters().sleep_calls.load(
      std::memory_order_relaxed);
}
}  // namespace lavender_shift::simulation
