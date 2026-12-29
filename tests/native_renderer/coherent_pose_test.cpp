#include "native_renderer/forzatech_bridge/coherent_pose_snapshot.h"

#include <atomic>
#include <cassert>
#include <cstdint>
#include <thread>

using lavender_shift::native_renderer::forzatech_bridge::CoherentCarPose;
using lavender_shift::native_renderer::forzatech_bridge::CoherentPoseRing;
using lavender_shift::native_renderer::forzatech_bridge::CoherentSimPoseSnapshot;
using lavender_shift::native_renderer::forzatech_bridge::FindCoherentCarPose;

namespace {

void TestBasicAndMatching() {
  CoherentPoseRing<> ring;
  CoherentSimPoseSnapshot out{};
  assert(!ring.ReadLatest(out, 0x1000u, 100u, 1000u, 250'000'000ull));

  CoherentSimPoseSnapshot snap{};
  snap.valid = 1u;
  snap.camera_valid = 1u;
  snap.world_addr = 0x1000u;
  snap.track_id = 100u;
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
  snap.cars[0].speed_mps = 38.25f;
  snap.cars[0].rpm_rads = 520.0f;
  snap.cars[0].red_rads = 780.0f;
  snap.cars[0].max_rads = 900.0f;
  snap.cars[0].raw_gear = 4u;
  snap.cars[0].has_telemetry = 1u;
  assert(ring.Publish(snap));

  assert(ring.ReadLatest(out, 0x1000u, 100u, 1'100'000'000ull, 250'000'000ull));
  assert(out.sim_step_seq == 42u);
  assert(out.v_guest[12] == -10.5f);
  const CoherentCarPose* car = FindCoherentCarPose(out, 0x2000u);
  assert(car != nullptr && car->position[0] == 5.25 && car->wheels[0].local_centre[0] == -0.85f);
  assert(car->has_telemetry == 1u && car->speed_mps == 38.25f && car->rpm_rads == 520.0f &&
         car->raw_gear == 4u);
  assert(FindCoherentCarPose(out, 0x9999u) == nullptr);

  // Negative controls: wrong world, wrong track, stale age, or clock rewind MUST fail.
  assert(!ring.ReadLatest(out, 0x1004u, 100u, 1'100'000'000ull, 250'000'000ull));
  assert(!ring.ReadLatest(out, 0x1000u, 300u, 1'100'000'000ull, 250'000'000ull));
  assert(!ring.ReadLatest(out, 0x1000u, 100u, 1'300'000'000ull, 250'000'000ull));
  assert(!ring.ReadLatest(out, 0x1000u, 100u, 999'000'000ull, 250'000'000ull));

  // Negative control: a newer world's committed slot MUST NOT resurrect an older world's slot.
  snap.world_addr = 0x3000u;
  snap.sim_step_seq = 43u;
  assert(ring.Publish(snap));
  assert(!ring.ReadLatest(out, 0x1000u, 100u, 1'100'000'000ull, 250'000'000ull));
  assert(ring.ReadLatest(out, 0x3000u, 100u, 1'100'000'000ull, 250'000'000ull));
  assert(out.sim_step_seq == 43u);
}

void TestTornReadRejectionAndFallback() {
  CoherentPoseRing<> ring;
  CoherentSimPoseSnapshot s1{};
  s1.valid = 1u;
  s1.camera_valid = 1u;
  s1.world_addr = 0x1000u;
  s1.track_id = 100u;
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
  s2.cars[0].position[0] = 999.0;
  s2.v_guest[0] = 0.0f;
  assert(ring.Publish(s2));  // slot 2

  // Negative control: mark newest slot 2 as odd (write in progress). Reader MUST skip
  // slot 2 and return coherent slot 1 instead of torn slot 2.
  ring.DebugSetSlotSeq(2u, 3u);
  CoherentSimPoseSnapshot out{};
  assert(ring.ReadLatest(out, 0x1000u, 100u, 1'050'000'000ull, 250'000'000ull));
  assert(out.sim_step_seq == 1u);
  assert(out.cars[0].position[0] == 10.0 && out.v_guest[0] == 20.0f);

  // Negative control: if all committed slots are mid-write, ReadLatest MUST return false.
  ring.DebugSetSlotSeq(1u, 3u);
  assert(!ring.ReadLatest(out, 0x1000u, 100u, 1'050'000'000ull, 250'000'000ull));
}

void TestConcurrentWriterReaderTearFree() {
  CoherentPoseRing<> ring;
  std::atomic<bool> stop{false};
  std::atomic<uint64_t> torn{0u};
  std::atomic<uint64_t> valid_reads{0u};

  std::thread writer([&]() {
    CoherentSimPoseSnapshot s{};
    s.valid = 1u;
    s.camera_valid = 1u;
    s.world_addr = 0x4000u;
    s.track_id = 100u;
    s.player_stable_id = 0x5000u;
    s.car_count = 1u;
    s.cars[0].stable_id = 0x5000u;
    for (uint64_t step = 1u; step <= 100000u; ++step) {
      const double car_x = double(step);
      s.sim_step_seq = step;
      s.steady_ns = step;
      s.cars[0].position[0] = car_x;
      s.cars[0].wheels[0].local_centre[0] = float(car_x + 1.5);
      s.cars[0].speed_mps = float(step % 120u);
      s.cars[0].has_telemetry = 1u;
      s.v_guest[12] = float(car_x * 2.0);
      ring.Publish(s);
    }
    stop.store(true, std::memory_order_release);
  });

  CoherentSimPoseSnapshot out{};
  while (!stop.load(std::memory_order_acquire) || valid_reads.load() == 0u) {
    if (ring.ReadLatest(out, 0x4000u, 100u, 0u, 0u)) {
      const double expected_car = double(out.sim_step_seq);
      const float expected_cam = float(expected_car * 2.0);
      const float expected_wheel = float(expected_car + 1.5);
      const float expected_speed = float(out.sim_step_seq % 120u);
      if (out.cars[0].position[0] != expected_car || out.v_guest[12] != expected_cam ||
          out.cars[0].wheels[0].local_centre[0] != expected_wheel ||
          out.cars[0].speed_mps != expected_speed) {
        torn.fetch_add(1u, std::memory_order_relaxed);
      }
      valid_reads.fetch_add(1u, std::memory_order_relaxed);
    }
  }
  writer.join();
  assert(torn.load() == 0u);
  assert(valid_reads.load() > 0u);
}

}  // namespace

int main() {
  TestBasicAndMatching();
  TestTornReadRejectionAndFallback();
  TestConcurrentWriterReaderTearFree();
  return 0;
}
