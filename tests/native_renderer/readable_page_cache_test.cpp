#include "native_renderer/forzatech_bridge/bridge_probe_throttle.h"
#include "native_renderer/forzatech_bridge/bridge_view_policy.h"
#include "native_renderer/forzatech_bridge/coherent_pose_snapshot.h"
#include "native_renderer/forzatech_bridge/readable_page_cache.h"
#include "native_renderer/forzatech_bridge/ui4_stream_latch.h"
#include "native_renderer/resource_cache_budget.h"

#include <array>
#include <atomic>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <limits>
#include <set>
#include <thread>
#include <vector>

using lavender_shift::native_renderer::IsIdleFor;
using lavender_shift::native_renderer::NativeResourceCacheBudget;
using lavender_shift::native_renderer::forzatech_bridge::CoherentCarPose;
using lavender_shift::native_renderer::forzatech_bridge::CoherentPoseRing;
using lavender_shift::native_renderer::forzatech_bridge::CoherentSimPoseSnapshot;
using lavender_shift::native_renderer::forzatech_bridge::FindCoherentCarPose;
using lavender_shift::native_renderer::forzatech_bridge::ReadablePageCache;
using lavender_shift::native_renderer::forzatech_bridge::ScopedReadablePageCache;

namespace {

struct MockMemory {
  std::set<uint32_t> mapped_pages;
  uint64_t query_calls = 0;
  uint32_t last_low = 0;
  uint32_t last_high = 0;

  bool Query(uint32_t low, uint32_t high) {
    ++query_calls;
    last_low = low;
    last_high = high;
    const uint32_t p0 = low >> 12;
    const uint32_t p1 = high >> 12;
    for (uint32_t p = p0;; ++p) {
      if (mapped_pages.find(p) == mapped_pages.end()) return false;
      if (p == p1) break;
    }
    return true;
  }
};

void TestSamePageCaching() {
  MockMemory mem;
  mem.mapped_pages.insert(0x82000u);  // 0x82000000..0x82000FFF
  ReadablePageCache cache;
  {
    ScopedReadablePageCache scope(cache);
    auto q = [&](uint32_t l, uint32_t h) { return mem.Query(l, h); };
    for (uint32_t off = 0; off < 4096; off += 16) {
      assert(cache.CheckReadable(0x82000000u + off, 4u, q));
    }
    // 256 reads on the same 4 KiB page must invoke Query() exactly once.
    assert(mem.query_calls == 1u);
    assert(cache.GetStats().misses == 1u);
    assert(cache.GetStats().hits == 255u);
  }
  assert(!cache.IsActive());
}

void TestNegativeControlUnmappedPage() {
  MockMemory mem;
  mem.mapped_pages.insert(0x82000u);
  ReadablePageCache cache;
  ScopedReadablePageCache scope(cache);
  auto q = [&](uint32_t l, uint32_t h) { return mem.Query(l, h); };

  // Unmapped page must be rejected every time and never cached as readable.
  assert(!cache.CheckReadable(0x82005000u, 4u, q));
  assert(!cache.CheckReadable(0x82005000u, 4u, q));
  assert(mem.query_calls == 2u);
  assert(cache.GetStats().rejects == 2u);

  // If the page is later committed, the uncached negative result recovers immediately.
  mem.mapped_pages.insert(0x82005u);
  assert(cache.CheckReadable(0x82005000u, 4u, q));
  assert(cache.CheckReadable(0x82005100u, 4u, q));
  assert(mem.query_calls == 3u);
}

void TestNegativeControlResetOnUnmap() {
  MockMemory mem;
  mem.mapped_pages.insert(0x83000u);
  ReadablePageCache cache;
  auto q = [&](uint32_t l, uint32_t h) { return mem.Query(l, h); };

  {
    ScopedReadablePageCache frame1(cache);
    assert(cache.CheckReadable(0x83000010u, 4u, q));
    assert(mem.query_calls == 1u);
  }
  // Simulate page decommit between frames.
  mem.mapped_pages.erase(0x83000u);
  {
    ScopedReadablePageCache frame2(cache);
    // ScopedReadablePageCache resets on entry, so the decommitted page MUST fail.
    assert(!cache.CheckReadable(0x83000010u, 4u, q));
    assert(mem.query_calls == 2u);
  }
}

void TestNegativeControlInactiveCache() {
  MockMemory mem;
  mem.mapped_pages.insert(0x84000u);
  ReadablePageCache cache;
  auto q = [&](uint32_t l, uint32_t h) { return mem.Query(l, h); };

  assert(cache.CheckReadable(0x84000000u, 4u, q));
  assert(cache.CheckReadable(0x84000000u, 4u, q));
  assert(mem.query_calls == 2u);
}

void TestMultiPageRangeAndPartialHit() {
  MockMemory mem;
  for (uint32_t p = 0x85000u; p <= 0x85005u; ++p) mem.mapped_pages.insert(p);
  ReadablePageCache cache;
  ScopedReadablePageCache scope(cache);
  auto q = [&](uint32_t l, uint32_t h) { return mem.Query(l, h); };

  // Contiguous 6-page validation issues one query and populates all 6 pages.
  assert(cache.CheckReadable(0x85000000u, 6u * 4096u, q));
  assert(mem.query_calls == 1u);
  assert(cache.CheckReadable(0x85001000u, 4u, q));
  assert(cache.CheckReadable(0x85005FFCu, 4u, q));
  assert(mem.query_calls == 1u);

  // Spanning into an unmapped page (0x85006) fails and only queries the uncached tail.
  assert(!cache.CheckReadable(0x85000000u, 7u * 4096u, q));
  assert(mem.query_calls == 2u);
  assert(mem.last_low == 0x85006000u);
  assert(mem.last_high == 0x85006FFFu);

  // Map 0x85006 and re-check: single query covers 0x85006, then all 7 pages hit cache.
  mem.mapped_pages.insert(0x85006u);
  assert(cache.CheckReadable(0x85000000u, 7u * 4096u, q));
  assert(mem.query_calls == 3u);
  assert(mem.last_low == 0x85006000u);
  assert(cache.CheckReadable(0x85000000u, 7u * 4096u, q));
  assert(mem.query_calls == 3u);
}

void TestNegativeControlBoundsAndOverflow() {
  MockMemory mem;
  mem.mapped_pages.insert(0xFFFFFu);
  ReadablePageCache cache;
  ScopedReadablePageCache scope(cache);
  auto q = [&](uint32_t l, uint32_t h) { return mem.Query(l, h); };

  assert(!cache.CheckReadable(0u, 4u, q));
  assert(!cache.CheckReadable(0x0FFFCu, 4u, q));
  assert(!cache.CheckReadable(0x82000000u, 0u, q));
  assert(!cache.CheckReadable(0xFFFFFFF8u, 16u, q));
  assert(mem.query_calls == 0u);

  // Top byte boundary without overflow is accepted.
  assert(cache.CheckReadable(0xFFFFFFFCu, 4u, q));
  assert(mem.query_calls == 1u);
}

void TestSaturationAndEviction() {
  MockMemory mem;
  ReadablePageCache cache;
  ScopedReadablePageCache scope(cache);
  auto q = [&](uint32_t l, uint32_t h) { return mem.Query(l, h); };

  static_assert(ReadablePageCache::kSlotCount >= 4096u, "ReadablePageCache must have >= 4096 slots");
  // Map more distinct pages than slots to exercise linear-probe eviction.
  const uint32_t count = uint32_t(ReadablePageCache::kSlotCount) * 2u;
  for (uint32_t i = 0; i < count; ++i) {
    const uint32_t p = 0x90000u + i;
    mem.mapped_pages.insert(p);
    assert(cache.CheckReadable(p << 12, 4u, q));
  }
  assert(cache.GetStats().evictions > 0u);
  assert(mem.query_calls == count);
}

void TestGenerationAdvanceInvalidatesOldEntries() {
  MockMemory mem;
  mem.mapped_pages.insert(0x86000u);
  ReadablePageCache cache;
  auto q = [&](uint32_t l, uint32_t h) { return mem.Query(l, h); };

  const uint32_t g0 = cache.generation();
  {
    ScopedReadablePageCache f1(cache);
    assert(cache.generation() == g0 + 1u);
    assert(cache.CheckReadable(0x86000000u, 4u, q));
    assert(cache.CheckReadable(0x86000004u, 4u, q));
    assert(mem.query_calls == 1u);
  }
  {
    ScopedReadablePageCache f2(cache);
    assert(cache.generation() == g0 + 2u);
    assert(cache.CheckReadable(0x86000000u, 4u, q));
    assert(mem.query_calls == 2u);
  }
}

void TestEpochRetainsAcrossFramesAndInvalidatesOnBump() {
  MockMemory mem;
  mem.mapped_pages.insert(0x87000u);
  ReadablePageCache cache;
  auto q = [&](uint32_t l, uint32_t h) { return mem.Query(l, h); };

  const int owner_a = 1;
  const int owner_b = 2;
  // Frame 1: cold miss populates cache.
  {
    ScopedReadablePageCache f1(cache, &owner_a, 10u);
    assert(cache.CheckReadable(0x87000010u, 4u, q));
    assert(mem.query_calls == 1u);
    assert(cache.GetStats().misses == 1u);
    assert(cache.GetStats().hits == 0u);
  }
  // Frame 2: unchanged (owner, epoch) retains 100% cache hits with zero Query calls.
  {
    ScopedReadablePageCache f2(cache, &owner_a, 10u);
    assert(cache.CheckReadable(0x87000010u, 4u, q));
    assert(cache.CheckReadable(0x87000040u, 4u, q));
    assert(mem.query_calls == 1u);
    assert(cache.GetStats().misses == 0u);
    assert(cache.GetStats().hits == 2u);
  }
  // Negative control A: decommit + epoch bump immediately invalidates cached page.
  mem.mapped_pages.erase(0x87000u);
  {
    ScopedReadablePageCache f3(cache, &owner_a, 11u);
    assert(!cache.CheckReadable(0x87000010u, 4u, q));
    assert(mem.query_calls == 2u);
    assert(cache.GetStats().rejects == 1u);
  }
  // Re-map and warm under owner_a, then negative control B: owner change invalidates too.
  mem.mapped_pages.insert(0x87000u);
  {
    ScopedReadablePageCache f4(cache, &owner_a, 11u);
    assert(cache.CheckReadable(0x87000010u, 4u, q));
    assert(mem.query_calls == 3u);
  }
  mem.mapped_pages.erase(0x87000u);
  {
    ScopedReadablePageCache f5(cache, &owner_b, 11u);
    assert(!cache.CheckReadable(0x87000010u, 4u, q));
    assert(mem.query_calls == 4u);
    assert(cache.GetStats().rejects == 1u);
  }
}

void TestPerHeapEpochIsolationAndGlobalReset() {
  MockMemory mem;
  mem.mapped_pages.insert(0x82000u);  // Bucket 2: v80000000.
  mem.mapped_pages.insert(0xE0000u);  // Bucket 4: physical (vA/vC/vE).
  ReadablePageCache cache;
  auto q = [&](uint32_t l, uint32_t h) { return mem.Query(l, h); };

  const int owner = 1;
  std::array<uint64_t, ReadablePageCache::kHeapBucketCount> epochs{1u, 1u, 1u, 1u, 1u};
  // Frame 1: warm both v80000000 and physical buckets.
  {
    ScopedReadablePageCache f1(cache, &owner, 1u, epochs);
    assert(cache.CheckReadable(0x82000000u, 4u, q));
    assert(cache.CheckReadable(0xE0000000u, 4u, q));
    assert(mem.query_calls == 2u);
  }
  // Frame 2: physical heap unmaps/bumps bucket 4 ONLY.
  // v80000000 MUST stay cached (0 new Query calls); physical MUST be rejected.
  mem.mapped_pages.erase(0xE0000u);
  epochs[4] = 2u;
  {
    ScopedReadablePageCache f2(cache, &owner, 1u, epochs);
    assert(cache.CheckReadable(0x82000000u, 4u, q));
    assert(mem.query_calls == 2u);
    assert(cache.GetStats().hits == 1u);
    assert(!cache.CheckReadable(0xE0000000u, 4u, q));
    assert(mem.query_calls == 3u);
    assert(cache.GetStats().rejects == 1u);
  }
  // Negative control: global epoch bump MUST invalidate v80000000 as well.
  mem.mapped_pages.erase(0x82000u);
  {
    ScopedReadablePageCache f3(cache, &owner, 2u, epochs);
    assert(!cache.CheckReadable(0x82000000u, 4u, q));
    assert(mem.query_calls == 4u);
    assert(cache.GetStats().rejects == 1u);
  }
}

void TestCoherentPoseRingBasicAndMatching() {
  CoherentPoseRing<> ring;
  CoherentSimPoseSnapshot out{};
  assert(!ring.ReadLatest(out, 0x1000u, 317u, 1000u, 250'000'000ull));

  CoherentSimPoseSnapshot snap{};
  snap.valid = 1u;
  snap.camera_valid = 1u;
  snap.world_addr = 0x1000u;
  snap.track_id = 317u;
  snap.game_mode = 17u;
  snap.camera_mode = 0u;
  snap.player_stable_id = 0x2000u;
  snap.sim_step_seq = 42u;
  snap.steady_ns = 1'000'000'000ull;
  snap.v_guest[12] = -10.5f;
  snap.car_count = 1u;
  snap.cars[0].stable_id = 0x2000u;
  snap.cars[0].position[0] = 5.25;
  snap.cars[0].wheels[0].local_centre[0] = -0.85f;
  assert(ring.Publish(snap));

  assert(ring.ReadLatest(out, 0x1000u, 317u, 1'100'000'000ull, 250'000'000ull));
  assert(out.sim_step_seq == 42u);
  assert(out.v_guest[12] == -10.5f);
  const CoherentCarPose* car = FindCoherentCarPose(out, 0x2000u);
  assert(car != nullptr && car->position[0] == 5.25 && car->wheels[0].local_centre[0] == -0.85f);
  assert(FindCoherentCarPose(out, 0x9999u) == nullptr);

  // Negative controls: wrong world, wrong track, stale age, or clock rewind MUST fail.
  assert(!ring.ReadLatest(out, 0x1004u, 317u, 1'100'000'000ull, 250'000'000ull));
  assert(!ring.ReadLatest(out, 0x1000u, 999u, 1'100'000'000ull, 250'000'000ull));
  assert(!ring.ReadLatest(out, 0x1000u, 317u, 1'300'000'000ull, 250'000'000ull));
  assert(!ring.ReadLatest(out, 0x1000u, 317u, 999'000'000ull, 250'000'000ull));

  // Negative control: a newer world's committed slot MUST NOT resurrect an older world's slot.
  snap.world_addr = 0x3000u;
  snap.sim_step_seq = 43u;
  assert(ring.Publish(snap));
  assert(!ring.ReadLatest(out, 0x1000u, 317u, 1'100'000'000ull, 250'000'000ull));
  assert(ring.ReadLatest(out, 0x3000u, 317u, 1'100'000'000ull, 250'000'000ull));
  assert(out.sim_step_seq == 43u);
}

void TestCoherentPoseRingTornReadRejectionAndFallback() {
  CoherentPoseRing<> ring;
  CoherentSimPoseSnapshot s1{};
  s1.valid = 1u;
  s1.camera_valid = 1u;
  s1.world_addr = 0x1000u;
  s1.track_id = 317u;
  s1.player_stable_id = 0x2000u;
  s1.sim_step_seq = 1u;
  s1.steady_ns = 1'000'000'000ull;
  s1.car_count = 1u;
  s1.cars[0].stable_id = 0x2000u;
  s1.cars[0].position[0] = 10.0;
  s1.v_guest[0] = 20.0f;
  assert(ring.Publish(s1));  // slot 1

  CoherentSimPoseSnapshot s2 = s1;
  s2.sim_step_seq = 2u;
  s2.cars[0].position[0] = 999.0;  // Simulate half-written slot 2.
  s2.v_guest[0] = 0.0f;
  assert(ring.Publish(s2));  // slot 2

  // Negative control: mark newest slot 2 as odd (write in progress). Reader MUST skip
  // slot 2 and return coherent slot 1 instead of torn slot 2.
  ring.DebugSetSlotSeq(2u, 3u);
  CoherentSimPoseSnapshot out{};
  assert(ring.ReadLatest(out, 0x1000u, 317u, 1'050'000'000ull, 250'000'000ull));
  assert(out.sim_step_seq == 1u);
  assert(out.cars[0].position[0] == 10.0 && out.v_guest[0] == 20.0f);

  // Negative control: if all committed slots are mid-write, ReadLatest MUST return false.
  ring.DebugSetSlotSeq(1u, 3u);
  assert(!ring.ReadLatest(out, 0x1000u, 317u, 1'050'000'000ull, 250'000'000ull));
}

void TestCoherentPoseRingConcurrentWriterReader() {
  CoherentPoseRing<> ring;
  std::atomic<bool> stop{false};
  std::atomic<uint64_t> torn{0u};
  std::atomic<uint64_t> valid_reads{0u};

  std::thread writer([&]() {
    CoherentSimPoseSnapshot s{};
    s.valid = 1u;
    s.camera_valid = 1u;
    s.world_addr = 0x4000u;
    s.track_id = 317u;
    s.player_stable_id = 0x5000u;
    s.car_count = 1u;
    s.cars[0].stable_id = 0x5000u;
    for (uint64_t step = 1u; step <= 100000u; ++step) {
      const double car_x = double(step);
      s.sim_step_seq = step;
      s.steady_ns = step;
      s.cars[0].position[0] = car_x;
      s.cars[0].wheels[0].local_centre[0] = float(car_x + 1.5);
      s.v_guest[12] = float(car_x * 2.0);
      ring.Publish(s);
    }
    stop.store(true, std::memory_order_release);
  });

  CoherentSimPoseSnapshot out{};
  while (!stop.load(std::memory_order_acquire) || valid_reads.load() == 0u) {
    if (ring.ReadLatest(out, 0x4000u, 317u, 0u, 0u)) {
      const double expected_car = double(out.sim_step_seq);
      const float expected_cam = float(expected_car * 2.0);
      const float expected_wheel = float(expected_car + 1.5);
      if (out.cars[0].position[0] != expected_car || out.v_guest[12] != expected_cam ||
          out.cars[0].wheels[0].local_centre[0] != expected_wheel) {
        torn.fetch_add(1u, std::memory_order_relaxed);
      }
      valid_reads.fetch_add(1u, std::memory_order_relaxed);
    }
  }
  writer.join();
  assert(torn.load() == 0u);
  assert(valid_reads.load() > 0u);
}

void TestBridgeViewPolicyMapUnlockCinematic() {
  using lavender_shift::native_renderer::forzatech_bridge::ShouldAllowNativeValid3d;
  assert(ShouldAllowNativeValid3d(true, true, true, false, false, false, true, false, false, true,
                                  true, false));
  assert(ShouldAllowNativeValid3d(true, true, true, true, false, false, false, true, false, true,
                                  false, false));
  assert(ShouldAllowNativeValid3d(true, true, true, false, true, false, false, true, false, true,
                                  false, false));
  assert(ShouldAllowNativeValid3d(true, true, true, false, false, true, false, true, false, true,
                                  false, false));
  assert(ShouldAllowNativeValid3d(true, true, true, false, false, false, false, true, false, true,
                                  true, false));
  // Negative control: 2D full-screen unlock/map cinematic where pass9 stopped -> MUST yield.
  assert(!ShouldAllowNativeValid3d(true, true, true, false, false, false, false, true, false, true,
                                   false, false));
  assert(!ShouldAllowNativeValid3d(true, true, true, false, false, false, true, false, false, true,
                                   false, false));
  assert(!ShouldAllowNativeValid3d(true, true, true, true, true, true, true, false, false, true,
                                   true, true));
  assert(!ShouldAllowNativeValid3d(true, true, true, false, false, false, false, true, true, true,
                                   true, false));
}

void TestBridgeNativeHudPolicyDualCapture() {
  using lavender_shift::native_renderer::forzatech_bridge::ShouldDrawNativeHud;
  assert(ShouldDrawNativeHud(0u, false, 4u, true, false, true, false, true));
  assert(ShouldDrawNativeHud(3u, true, 4u, false, false, true, true, true));
  assert(!ShouldDrawNativeHud(3u, false, 4u, false, false, true, true, true));
  assert(!ShouldDrawNativeHud(3u, true, 3u, false, false, true, true, true));
  assert(!ShouldDrawNativeHud(3u, true, 4u, false, false, false, true, true));
  assert(!ShouldDrawNativeHud(3u, true, 4u, false, false, true, true, false));
  assert(ShouldDrawNativeHud(4u, false, 4u, false, false, false, true, true));
  assert(ShouldDrawNativeHud(5u, false, 4u, false, false, false, true, true));
}

void TestLoadingScreenHoldPolicy() {
  using lavender_shift::native_renderer::forzatech_bridge::ShouldHoldLoadingScreenForPriming;
  assert(ShouldHoldLoadingScreenForPriming(true, 0u, true));
  assert(ShouldHoldLoadingScreenForPriming(true, 3u, true));
  assert(!ShouldHoldLoadingScreenForPriming(true, 4u, true));
  assert(!ShouldHoldLoadingScreenForPriming(true, 5u, true));
  assert(!ShouldHoldLoadingScreenForPriming(true, 1u, true));
  assert(!ShouldHoldLoadingScreenForPriming(true, 2u, true));
  assert(!ShouldHoldLoadingScreenForPriming(false, 0u, true));
  assert(!ShouldHoldLoadingScreenForPriming(false, 3u, true));
  assert(!ShouldHoldLoadingScreenForPriming(true, 0u, false));
  assert(!ShouldHoldLoadingScreenForPriming(true, 3u, false));
}

void TestSeparateLegacyHudOverlayPolicy() {
  using lavender_shift::native_renderer::forzatech_bridge::ShouldRecordSeparateLegacyHudOverlay;
  using lavender_shift::native_renderer::forzatech_bridge::ShouldUseSeparateLegacyHudOverlay;
  assert(ShouldUseSeparateLegacyHudOverlay(true, false, true, true, true, false));
  assert(ShouldRecordSeparateLegacyHudOverlay(true, false));
  assert(!ShouldUseSeparateLegacyHudOverlay(true, false, true, true, true, true));
  assert(!ShouldRecordSeparateLegacyHudOverlay(true, true));
  assert(!ShouldUseSeparateLegacyHudOverlay(false, false, true, true, true, false));
  assert(!ShouldUseSeparateLegacyHudOverlay(true, true, true, true, true, false));
  assert(!ShouldUseSeparateLegacyHudOverlay(true, false, false, true, true, false));
  assert(!ShouldUseSeparateLegacyHudOverlay(true, false, true, false, true, false));
  assert(!ShouldUseSeparateLegacyHudOverlay(true, false, true, true, false, false));
  assert(!ShouldRecordSeparateLegacyHudOverlay(false, false));
}

void TestHudOnlyDiffModeAndUi4LatchCarry() {
  using lavender_shift::native_renderer::forzatech_bridge::ResolveHudOnlyDiffMode;
  using lavender_shift::native_renderer::forzatech_bridge::Ui4StreamLatchRing;
  assert(ResolveHudOnlyDiffMode(true, false, false) == 1u);
  assert(ResolveHudOnlyDiffMode(true, true, true) == 1u);
  assert(ResolveHudOnlyDiffMode(false, true, false) == 2u);
  assert(ResolveHudOnlyDiffMode(false, false, true) == 2u);
  assert(ResolveHudOnlyDiffMode(false, false, false) == 0u);

  struct DummyStream {
    uint64_t frame_index = 0u;
    uint32_t command_count = 0u;
    const uint8_t* command_bytes = nullptr;
    uint32_t command_bytes_size = 0u;
  };
  Ui4StreamLatchRing<DummyStream> ring;
  const uint8_t payload[4] = {1u, 2u, 3u, 4u};
  DummyStream non_empty{10u, 3u, payload, 4u};
  DummyStream empty_near{12u, 0u, nullptr, 0u};
  DummyStream empty_far{25u, 0u, nullptr, 0u};
  ring.Publish(non_empty);
  ring.Publish(empty_near);
  ring.Publish(empty_far);

  assert(ring.HasFrame(10u, true));
  assert(!ring.HasFrame(11u, true));
  assert(ring.HasFrame(11u, false));
  assert(!ring.HasFrame(9u, false));

  DummyStream out{};
  std::vector<uint8_t> bytes;
  // Free-running (lockstep_exact=false): near empty frame (12, gap 2 <= 8) carries non-empty 10.
  assert(ring.SelectForFrame(12u, false, out, bytes));
  assert(out.frame_index == 10u && out.command_count == 3u && bytes.size() == 4u);
  // Negative control (lockstep_exact=true): compare=4/5 MUST return exact empty slot 12!
  assert(ring.SelectForFrame(12u, true, out, bytes));
  assert(out.frame_index == 12u && out.command_count == 0u && bytes.empty());
  // Negative control (gap > kMaxFreeRunEmptyCarryFrames=8): frame 25 stays empty even free-running.
  assert(ring.SelectForFrame(25u, false, out, bytes));
  assert(out.frame_index == 25u && out.command_count == 0u && bytes.empty());
  // Loading-screen carry (gap 15 <= kMaxLoadingEmptyCarryFrames=300): carries non-empty 10 free-running.
  assert(ring.SelectForFrame(25u, false, out, bytes,
                             Ui4StreamLatchRing<DummyStream>::kMaxLoadingEmptyCarryFrames));
  assert(out.frame_index == 10u && out.command_count == 3u && bytes.size() == 4u);
  // Negative control: lockstep_exact=true MUST ignore kMaxLoadingEmptyCarryFrames and return empty 25.
  assert(ring.SelectForFrame(25u, true, out, bytes,
                             Ui4StreamLatchRing<DummyStream>::kMaxLoadingEmptyCarryFrames));
  assert(out.frame_index == 25u && out.command_count == 0u && bytes.empty());
}

void TestCockpitSteerWheelPolicy() {
  using lavender_shift::native_renderer::forzatech_bridge::ResolveCockpitSteerWheelRad;
  constexpr float kHalfPi = 1.5707963f;
  assert(std::fabs(ResolveCockpitSteerWheelRad(1.0f, true, 0.04f) - kHalfPi) < 1e-4f);
  assert(std::fabs(ResolveCockpitSteerWheelRad(-1.0f, true, -0.04f) + kHalfPi) < 1e-4f);
  assert(std::fabs(ResolveCockpitSteerWheelRad(0.5f, true, 0.02f) - 0.5f * kHalfPi) < 1e-4f);
  assert(std::fabs(ResolveCockpitSteerWheelRad(2.5f, false, 0.0f) - kHalfPi) < 1e-4f);
  assert(std::fabs(ResolveCockpitSteerWheelRad(-2.5f, false, 0.0f) + kHalfPi) < 1e-4f);
  const float nan = std::numeric_limits<float>::quiet_NaN();
  assert(std::fabs(ResolveCockpitSteerWheelRad(nan, true, 0.25f) - 0.6f) < 1e-4f);
  assert(std::fabs(ResolveCockpitSteerWheelRad(nan, false, 0.25f)) < 1e-4f);
}

void TestFestivalHubPageCacheZeroEvictions() {
  // Verify the expanded 32768-slot / 16-probe Fibonacci-mixed table handles 13,000
  // distinct scattered pages across heap buckets with zero evictions.
  static_assert(ReadablePageCache::kSlotCount >= 32768u,
                "ReadablePageCache must have >= 32768 slots");
  static_assert(ReadablePageCache::kProbeLimit >= 16u,
                "ReadablePageCache must have >= 16 probe limit");
  MockMemory mem;
  ReadablePageCache cache;
  ScopedReadablePageCache scope(cache);
  auto q = [&](uint32_t l, uint32_t h) { return mem.Query(l, h); };

  constexpr uint32_t kHubPages = 13000u;
  for (uint32_t i = 0; i < kHubPages; ++i) {
    const uint32_t p = ((i & 1u) ? 0x41000u : 0x2E000u) + (i * 3u);
    mem.mapped_pages.insert(p);
    assert(cache.CheckReadable(p << 12, 4u, q));
  }
  assert(cache.GetStats().evictions == 0u);
  const uint64_t queries_after_cold = mem.query_calls;
  for (uint32_t i = 0; i < kHubPages; ++i) {
    const uint32_t p = ((i & 1u) ? 0x41000u : 0x2E000u) + (i * 3u);
    assert(cache.CheckReadable(p << 12, 4u, q));
  }
  assert(mem.query_calls == queries_after_cold);
  assert(cache.GetStats().hits == kHubPages);
}

void TestBridgeProbeThrottlePolicies() {
  using namespace lavender_shift::native_renderer::forzatech_bridge;
  const uint64_t t0 = 1'000'000'000ull;

  // Cold cache must always refresh.
  assert(ShouldRefreshCrowdProbe(false, t0, 0u, 0.0, 0.0, 0.0, 0.0, 1u, 1u, 17u, 17u, 1u, 1u, false));
  // Within 30 ms and < 2.5 m movement at 144 Hz (7 ms step): reuse cached crowds.
  assert(!ShouldRefreshCrowdProbe(true, t0 + 7'000'000ull, t0, 1.0, 1.0, 0.0, 0.0,
                                  1u, 1u, 17u, 17u, 1u, 1u, false));
  // Negative control 1: after 30 ms elapsed -> MUST refresh (~33 Hz).
  assert(ShouldRefreshCrowdProbe(true, t0 + kCrowdProbeMinIntervalNs, t0, 0.0, 0.0, 0.0, 0.0,
                                 1u, 1u, 17u, 17u, 1u, 1u, false));
  // Negative control 2: moving > 2.5 m -> MUST refresh immediately.
  assert(ShouldRefreshCrowdProbe(true, t0 + 7'000'000ull, t0, 3.0, 0.0, 0.0, 0.0,
                                 1u, 1u, 17u, 17u, 1u, 1u, false));
  // Negative control 3: show_extra_crowds, track, mode, or showroom change -> MUST refresh.
  assert(ShouldRefreshCrowdProbe(true, t0 + 7'000'000ull, t0, 0.0, 0.0, 0.0, 0.0,
                                 1u, 1u, 17u, 17u, 0u, 1u, false));
  assert(ShouldRefreshCrowdProbe(true, t0 + 7'000'000ull, t0, 0.0, 0.0, 0.0, 0.0,
                                 1u, 1u, 17u, 17u, 1u, 1u, true));

  // Anim scene throttle (~71 Hz / 14 ms): skips 7 ms intermediate frame, refreshes at 14 ms or > 4 m.
  assert(!ShouldRefreshAnimSceneProbe(true, t0 + 7'000'000ull, t0, 1.0, 1.0, 0.0, 0.0,
                                      1u, 1u, 17u, 17u, 0u, 0u, false));
  assert(ShouldRefreshAnimSceneProbe(true, t0 + kAnimSceneProbeMinIntervalNs, t0, 0.0, 0.0, 0.0, 0.0,
                                     1u, 1u, 17u, 17u, 0u, 0u, false));
  assert(ShouldRefreshAnimSceneProbe(true, t0 + 7'000'000ull, t0, 5.0, 0.0, 0.0, 0.0,
                                     1u, 1u, 17u, 17u, 0u, 0u, false));

  // Retail map POI throttle (~15 Hz / 66 ms): skips within 66 ms & <= 8 m, refreshes on state change.
  assert(!ShouldRefreshRetailMapPoi(true, t0 + 20'000'000ull, t0, 3.0, 3.0, 0.0, 0.0,
                                    1u, 1u, 17u, 17u, 3u, 3u));
  assert(ShouldRefreshRetailMapPoi(true, t0 + kRetailPoiProbeMinIntervalNs, t0, 0.0, 0.0, 0.0, 0.0,
                                   1u, 1u, 17u, 17u, 3u, 3u));
  assert(ShouldRefreshRetailMapPoi(true, t0 + 7'000'000ull, t0, 9.0, 0.0, 0.0, 0.0,
                                   1u, 1u, 17u, 17u, 3u, 3u));
  assert(ShouldRefreshRetailMapPoi(true, t0 + 7'000'000ull, t0, 0.0, 0.0, 0.0, 0.0,
                                   1u, 1u, 17u, 17u, 1u, 3u));
}

void TestResourceCacheBudget() {
  NativeResourceCacheBudget budget{};
  budget.maximum_live_bytes = 0u;
  budget.maximum_live_count = 100u;
  budget.maximum_state_count = 10u;
  budget.normal_idle_frames = 30u;
  budget.pressure_idle_frames = 90u;
  budget.Normalize();
  assert(budget.maximum_live_bytes == 1u);
  assert(budget.maximum_state_count == 100u);
  assert(budget.pressure_idle_frames == 30u);
  assert(IsIdleFor(100u, 70u, 30u));
  assert(!IsIdleFor(100u, 71u, 30u));
  assert(!IsIdleFor(10u, 20u, 5u));
}

}  // namespace

int main() {
  TestSamePageCaching();
  TestNegativeControlUnmappedPage();
  TestNegativeControlResetOnUnmap();
  TestNegativeControlInactiveCache();
  TestMultiPageRangeAndPartialHit();
  TestNegativeControlBoundsAndOverflow();
  TestSaturationAndEviction();
  TestGenerationAdvanceInvalidatesOldEntries();
  TestEpochRetainsAcrossFramesAndInvalidatesOnBump();
  TestPerHeapEpochIsolationAndGlobalReset();
  TestCoherentPoseRingBasicAndMatching();
  TestCoherentPoseRingTornReadRejectionAndFallback();
  TestCoherentPoseRingConcurrentWriterReader();
  TestBridgeViewPolicyMapUnlockCinematic();
  TestBridgeNativeHudPolicyDualCapture();
  TestLoadingScreenHoldPolicy();
  TestSeparateLegacyHudOverlayPolicy();
  TestHudOnlyDiffModeAndUi4LatchCarry();
  TestCockpitSteerWheelPolicy();
  TestFestivalHubPageCacheZeroEvictions();
  TestBridgeProbeThrottlePolicies();
  TestResourceCacheBudget();
  return 0;
}
