#include "native_renderer/forzatech_bridge/async_livery_worker.h"
#include "native_renderer/forzatech_bridge/fh2_car_l4.h"

#include <atomic>
#include <cassert>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <iostream>
#include <limits>
#include <mutex>
#include <vector>

namespace {

using namespace lavender_shift::native_renderer::forzatech_bridge;

bool Near(double a, double b, double eps = 1e-4) {
  return std::isfinite(a) && std::isfinite(b) && std::fabs(a - b) <= eps;
}

void TestExactChassisOriginAndNegativeControls() {
  const double cg[3] = {120.5, 42.0, -310.25};
  // 90-degree yaw rotation around +Y: rx=(0,0,-1), ry=(0,1,0), rz=(1,0,0), det=+1.
  const float rx[3] = {0.0f, 0.0f, -1.0f};
  const float ry[3] = {0.0f, 1.0f, 0.0f};
  const float rz[3] = {1.0f, 0.0f, 0.0f};
  const float cg_off[3] = {0.05f, -0.32f, 0.40f};
  double out[3]{};
  assert(ComputeFh2ExactChassisOrigin(cg, rx, ry, rz, cg_off, out));
  assert(Near(out[0], 120.5 + 0.40));
  assert(Near(out[1], 42.0 - 0.32));
  assert(Near(out[2], -310.25 - 0.05));

  // NC-L4-1a: NaN cg_off must fail loudly.
  const float nan_f = std::numeric_limits<float>::quiet_NaN();
  const float bad_off_nan[3] = {0.0f, nan_f, 0.0f};
  assert(!ComputeFh2ExactChassisOrigin(cg, rx, ry, rz, bad_off_nan, out));

  // NC-L4-1b: Implausible cg_off (>= 3.0 m) must fail loudly.
  const float bad_off_far[3] = {0.0f, 3.5f, 0.0f};
  assert(!ComputeFh2ExactChassisOrigin(cg, rx, ry, rz, bad_off_far, out));

  // NC-L4-1c: Non-unit / sheared / left-handed basis must fail loudly.
  const float bad_rx_scale[3] = {0.0f, 0.0f, -2.5f};
  assert(!ComputeFh2ExactChassisOrigin(cg, bad_rx_scale, ry, rz, cg_off, out));
  const float bad_rx_lh[3] = {0.0f, 0.0f, 1.0f};  // det = -1
  assert(!ComputeFh2ExactChassisOrigin(cg, bad_rx_lh, ry, rz, cg_off, out));

  // NC-L4-1d: NaN CG must fail loudly.
  const double bad_cg[3] = {std::numeric_limits<double>::quiet_NaN(), 0.0, 0.0};
  assert(!ComputeFh2ExactChassisOrigin(bad_cg, rx, ry, rz, cg_off, out));
}

void TestWheelSteerPreferenceAndFallback() {
  const float rx[3] = {1.0f, 0.0f, 0.0f};
  const float rz[3] = {0.0f, 0.0f, 1.0f};
  // Visual forward (+320) steered +0.30 rad, fallback (+272) straight ahead.
  const float vfwd[3] = {std::sin(0.30f), 0.0f, std::cos(0.30f)};
  const float ffwd[3] = {0.0f, 0.0f, 1.0f};
  float steer = 0.0f;
  assert(ComputeFh2WheelSteerRad(vfwd, ffwd, rx, rz, 0.0f, steer));
  assert(Near(steer, 0.30, 1e-3));

  // Degenerate visual forward falls back to +272.
  const float zero_v[3] = {0.0f, 0.0f, 0.0f};
  const float ffwd_steered[3] = {std::sin(-0.22f), 0.0f, std::cos(-0.22f)};
  assert(ComputeFh2WheelSteerRad(zero_v, ffwd_steered, rx, rz, 0.5f, steer));
  assert(Near(steer, -0.22, 1e-3));

  // Both degenerate -> returns false and uses clamped steer_in * 0.65.
  assert(!ComputeFh2WheelSteerRad(zero_v, zero_v, rx, rz, 0.5f, steer));
  assert(Near(steer, 0.325, 1e-4));
}

void TestDriverHandsModeAndStaleCarIdNegativeControl() {
  uint8_t mode = 99u;
  assert(DecodeFh2DriverHandsMode(1425u, 0u, 1425, mode) && mode == 0u);
  assert(DecodeFh2DriverHandsMode(1425u, 1u, 1425, mode) && mode == 1u);
  assert(DecodeFh2DriverHandsMode(1425u, 2u, 1425, mode) && mode == 2u);

  // NC-L4-2: Stale car_id mismatch or invalid mode must fail loudly.
  assert(!DecodeFh2DriverHandsMode(999u, 1u, 1425, mode));
  assert(!DecodeFh2DriverHandsMode(0u, 1u, 1425, mode));
  assert(!DecodeFh2DriverHandsMode(1425u, 1u, 0, mode));
  assert(!DecodeFh2DriverHandsMode(1425u, 3u, 1425, mode));
}

void TestLiveryValidationRebakeHashAndNegativeControls() {
  // Build Xenos fetch words for a 1024x1024 tiled BC1 (0x12) texture at 0xA8120000.
  const uint32_t w0 = (1u << 31) | ((1024u / 32u) << 22);
  const uint32_t w2 = 0xA8120000u | (1u << 6) | 0x12u;
  const uint32_t w3 = (1023u) | (1023u << 13);
  Fh2ValidatedLiveryTexture desc{};
  assert(ValidateFh2LiveryTextureResource(1u, 1u, 4u, 4u, w0, w2, w3, desc) ==
         Fh2LiveryRejectReason::kOk);
  assert(desc.base_addr == 0xA8120000u);
  assert(desc.data_format == 0x12u);
  assert(desc.width == 1024u && desc.height == 1024u);
  assert(desc.tiled);
  assert(ComputeFh2LiveryByteSize(desc) == 256u * 256u * 8u);

  // BC3 (0x14) 2048x2048 also accepted.
  const uint32_t w2_bc3 = 0xA9000000u | (1u << 6) | 0x14u;
  const uint32_t w3_2k = (2047u) | (2047u << 13);
  assert(ValidateFh2LiveryTextureResource(1u, 1u, 4u, 4u, w0, w2_bc3, w3_2k, desc) ==
         Fh2LiveryRejectReason::kOk);
  assert(desc.data_format == 0x14u && desc.width == 2048u && desc.height == 2048u);

  // NC-L4-3a: Unloaded CTextureResource ([tex_res+40] != 4 or [+41] != 4) MUST fail loudly!
  assert(ValidateFh2LiveryTextureResource(1u, 1u, 3u, 4u, w0, w2, w3, desc) ==
         Fh2LiveryRejectReason::kTextureNotLoaded);
  assert(ValidateFh2LiveryTextureResource(1u, 1u, 4u, 0u, w0, w2, w3, desc) ==
         Fh2LiveryRejectReason::kTextureNotLoaded);

  // NC-L4-3b: Inactive baked flag, disabled slot, unsupported format, bad dims, null base.
  assert(ValidateFh2LiveryTextureResource(0u, 1u, 4u, 4u, w0, w2, w3, desc) ==
         Fh2LiveryRejectReason::kBakedInactive);
  assert(ValidateFh2LiveryTextureResource(1u, 0u, 4u, 4u, w0, w2, w3, desc) ==
         Fh2LiveryRejectReason::kSlotDisabled);
  assert(ValidateFh2LiveryTextureResource(1u, 1u, 4u, 4u, w0, 0xA8120000u | 0x1Au, w3, desc) ==
         Fh2LiveryRejectReason::kUnsupportedFormat);
  assert(ValidateFh2LiveryTextureResource(1u, 1u, 4u, 4u, w0, 0x00000012u, w3, desc) ==
         Fh2LiveryRejectReason::kNullBaseAddr);
  const uint32_t w3_tiny = (15u) | (15u << 13);
  assert(ValidateFh2LiveryTextureResource(1u, 1u, 4u, 4u, w0, w2, w3_tiny, desc) ==
         Fh2LiveryRejectReason::kInvalidDimensions);

  // In-place rebake detection via sampled content hash.
  std::vector<uint8_t> buf(524288u, 0x33u);
  const uint64_t h0 = ComputeFh2LiverySampleHash(buf.data(), buf.size());
  assert(h0 != 0ull);
  buf[buf.size() / 2u] ^= 0xFFu;
  const uint64_t h1 = ComputeFh2LiverySampleHash(buf.data(), buf.size());
  assert(h1 != 0ull && h1 != h0);

  // Cache invalidation on world/car transitions.
  assert(ShouldClearFh2CarLiveryCache(true, 100, 1u, false, 100, 1u));
  assert(ShouldClearFh2CarLiveryCache(true, 100, 1u, true, 200, 1u));
  assert(ShouldClearFh2CarLiveryCache(true, 100, 1u, true, 100, 301u));
  assert(!ShouldClearFh2CarLiveryCache(true, 100, 1u, true, 100, 1u));
  assert(!ShouldClearFh2CarLiveryCache(false, 100, 1u, true, 200, 301u));
}

void TestCarDamageFlagsAndNegativeControls() {
  Fh2PartDamageResult pr{};
  // TU2 part+28 detached on bumperf -> bit 0 set; part+29 pending -> detach_pending_bit set.
  assert(DecodeFh2CarPartDamage("bumperf_lod0", 1u, 0u, 0u, 0.75f, pr));
  assert(pr.detached_bit == (1u << 0));
  assert(pr.detach_pending_bit == 0u);
  assert(Near(pr.clamped_damage, 0.75));

  assert(DecodeFh2CarPartDamage("bumperr", 0u, 1u, 0u, 0.40f, pr));
  assert(pr.detached_bit == 0u);
  assert(pr.detach_pending_bit == (1u << 1));

  // Verify TU2 +28 vs +30 separation: glass_broken=+30 on bumperf MUST NOT detach bumperf!
  assert(DecodeFh2CarPartDamage("bumperf", 0u, 0u, 1u, 0.2f, pr));
  assert(pr.detached_bit == 0u);

  // Rear glass broken (+30) sets pane 1 bit; windshield (pane 0) accumulates cracks without shatter bit.
  assert(DecodeFh2CarPartDamage("glassr", 0u, 0u, 1u, 1.0f, pr));
  assert(pr.glass_pane == 1 && pr.glass_broken_bit == (1u << 1) && pr.glass_damage > 0.6f);
  assert(DecodeFh2CarPartDamage("glassf", 0u, 0u, 1u, 0.8f, pr));
  assert(pr.glass_pane == 0 && pr.glass_broken_bit == 0u && pr.glass_damage > 0.5f);

  // NC-L4-4a: Corrupted flag bytes (> 1) or NaN/negative/huge raw damage MUST fail loudly!
  assert(!DecodeFh2CarPartDamage("bumperf", 2u, 0u, 0u, 0.5f, pr));
  assert(!DecodeFh2CarPartDamage("bumperf", 0u, 7u, 0u, 0.5f, pr));
  assert(!DecodeFh2CarPartDamage("glassr", 0u, 0u, 42u, 0.5f, pr));
  assert(!DecodeFh2CarPartDamage("bumperf", 0u, 0u, 0u, std::numeric_limits<float>::quiet_NaN(), pr));
  assert(!DecodeFh2CarPartDamage("bumperf", 0u, 0u, 0u, -0.1f, pr));
  assert(!DecodeFh2CarPartDamage("bumperf", 0u, 0u, 0u, 250.0f, pr));

  // NC-L4-4b: Damage AABB validation catches NaN in any axis and inverted/degenerate boxes.
  const float ok_min[3] = {-1.0f, -0.5f, -2.3f};
  const float ok_max[3] = {1.0f, 0.9f, 2.3f};
  assert(ValidateFh2DamageAabb(ok_min, ok_max));
  const float nan_min[3] = {-1.0f, std::numeric_limits<float>::quiet_NaN(), -2.3f};
  assert(!ValidateFh2DamageAabb(nan_min, ok_max));
  const float inv_max[3] = {-1.0f, 0.9f, 2.3f};
  assert(!ValidateFh2DamageAabb(ok_min, inv_max));
}

void TestRearviewMirrorFrustumAndNegativeControls() {
  const float rx[3] = {1.0f, 0.0f, 0.0f};
  const float ry[3] = {0.0f, 1.0f, 0.0f};
  const float rz[3] = {0.0f, 0.0f, 1.0f};
  const double car_pos[3] = {10.0, 2.0, 30.0};
  float vp[16]{};
  float eye[3]{};
  assert(BuildFh2RearviewMirrorVp(rx, ry, rz, car_pos, vp, eye));
  assert(Near(eye[0], 10.0));
  assert(Near(eye[1], 2.0 + 1.08));
  assert(Near(eye[2], 30.0 + 0.25));

  // Verify exact ForzaTech 384x128 3-band mirror projection scale:
  // fovY = 15 deg -> fv = 7.595754, aspect = 4.5 -> proj00 = 1.687945.
  // Point 50 m directly behind eye (-rz) must map to clip x=0, y=0, w=50, reverse-Z z in (0, 1).
  auto project = [&](double wx, double wy, double wz, double& ndc_x, double& ndc_y, double& ndc_z) {
    const double cx = vp[0] * wx + vp[4] * wy + vp[8] * wz + vp[12];
    const double cy = vp[1] * wx + vp[5] * wy + vp[9] * wz + vp[13];
    const double cz = vp[2] * wx + vp[6] * wy + vp[10] * wz + vp[14];
    const double cw = vp[3] * wx + vp[7] * wy + vp[11] * wz + vp[15];
    assert(cw > 0.0);
    ndc_x = cx / cw;
    ndc_y = cy / cw;
    ndc_z = cz / cw;
  };
  double nx = 0.0, ny = 0.0, nz = 0.0;
  project(eye[0], eye[1], eye[2] - 50.0, nx, ny, nz);
  assert(Near(nx, 0.0, 1e-4));
  assert(Near(ny, 0.0, 1e-4));
  assert(nz > 0.0 && nz < 0.01);

  // Verify vertical FOV = 15 deg: at 50 m behind, +50 * tan(7.5 deg) maps to Vulkan NDC y = -1.0.
  const double half_h = 50.0 * std::tan(7.5 * 3.14159265358979323846 / 180.0);
  project(eye[0], eye[1] + half_h, eye[2] - 50.0, nx, ny, nz);
  assert(Near(ny, -1.0, 1e-3));

  // Verify horizontal aspect = 4.5: at 50 m behind, -half_h * 4.5 (car left) maps to NDC x = +1.0.
  project(eye[0] - half_h * 4.5, eye[1], eye[2] - 50.0, nx, ny, nz);
  assert(Near(nx, 1.0, 1e-3));

  // NC-L4-5: NaN position or degenerate/left-handed basis MUST fail loudly and zero VP!
  const double bad_pos[3] = {std::numeric_limits<double>::quiet_NaN(), 0.0, 0.0};
  assert(!BuildFh2RearviewMirrorVp(rx, ry, rz, bad_pos, vp, eye));
  for (float v : vp) assert(v == 0.0f);

  const float bad_rx[3] = {-1.0f, 0.0f, 0.0f};  // det = -1
  assert(!BuildFh2RearviewMirrorVp(bad_rx, ry, rz, car_pos, vp, eye));
}

void TestPrimeSpawnGatingAndNegativeControls() {
  static_assert(Fh2PrimeSpawnPolicy::kMaxPollAttempts >= 1500);
  static_assert(Fh2PrimeSpawnPolicy::kLoadingHoldPrimeCapNs >= 10'000'000'000ull);
  static_assert(Fh2PrimeSpawnPolicy::kLoadingHoldOuterCapNs >= 15'000'000'000ull);

  // Positive: only ready=1 && !prime_failed && !reprime_needed marks primed.
  assert(ShouldMarkFh2ScenePrimed(true, 1u, false, false));

  // NC-L4-6: Timeout (ready=0) MUST NOT mark scene_primed!
  assert(!ShouldMarkFh2ScenePrimed(true, 0u, false, false));
  // Failure or pending reprime MUST NOT mark scene_primed!
  assert(!ShouldMarkFh2ScenePrimed(true, 1u, true, false));
  assert(!ShouldMarkFh2ScenePrimed(true, 1u, false, true));
}

void TestGuestBackfireAndCameraNearPlane() {
  // Positive: TU2 CBackfireTimer active=1 && remaining_ms > 0 fires backfire.
  assert(EvaluateFh2GuestBackfire(1u, 120.0f, 0u, 0u));
  // Positive: dedicated "Backfire%d" CParticleEmitter* (pres+5520) with active live particles fires.
  assert(EvaluateFh2GuestBackfire(0u, 0.0f, 1u, 4u));
  // Idle: timer inactive & emitter empty -> NO synthetic heuristic backfire!
  assert(!EvaluateFh2GuestBackfire(0u, 0.0f, 1u, 0u));
  assert(!EvaluateFh2GuestBackfire(1u, 0.0f, 0u, 0u));

  // NC-L4-7: Corrupt timer byte (> 1), NaN/negative/huge timer, or runaway emitter count MUST fail!
  assert(!EvaluateFh2GuestBackfire(2u, 100.0f, 1u, 4u));
  assert(!EvaluateFh2GuestBackfire(1u, std::numeric_limits<float>::quiet_NaN(), 0u, 0u));
  assert(!EvaluateFh2GuestBackfire(1u, -5.0f, 0u, 0u));
  assert(!EvaluateFh2GuestBackfire(1u, 50000.0f, 0u, 0u));
  assert(!EvaluateFh2GuestBackfire(0u, 0.0f, 1u, 99999u));

  // Positive: verified TU2 camera vtable -> GetNearPlane (+32) classification.
  // Retail CarAttribs.xml <CockpitNearPlane value="0.100000"/> governs cockpit view (never 0.30 m).
  const auto cockpit_spec = ClassifyFh2CameraNearPlane(Fh2CarL4Layout::kVtCamCockpit);
  assert(cockpit_spec.source == Fh2CamNearSource::kConstDefault &&
         Near(cockpit_spec.const_value, 0.10));
  const auto driver_spec = ClassifyFh2CameraNearPlane(Fh2CarL4Layout::kVtCamDriver);
  assert(driver_spec.source == Fh2CamNearSource::kGlobalFloat &&
         driver_spec.addr_or_ofs == Fh2CarL4Layout::kCamDriverNearGlobal);
  const auto follow_spec = ClassifyFh2CameraNearPlane(Fh2CarL4Layout::kVtCamFollow);
  assert(follow_spec.source == Fh2CamNearSource::kFollowParamPtr &&
         follow_spec.addr_or_ofs == Fh2CarL4Layout::kCamFollowParamsPtrOfs);
  const auto free_spec = ClassifyFh2CameraNearPlane(Fh2CarL4Layout::kVtCamPhotoMode);
  assert(free_spec.source == Fh2CamNearSource::kCameraField &&
         free_spec.addr_or_ofs == Fh2CarL4Layout::kCamFreeNearOfs);

  float np = 0.0f;
  assert(ValidateFh2CameraNearPlane(0.08f, np) && Near(np, 0.08));
  assert(ValidateFh2CameraNearPlane(0.30f, np) && Near(np, 0.30));
  // Positive + NC-L4-11: Cockpit mode (camera_mode == 2) MUST clamp world 0.30 m near plane down
  // to retail <CockpitNearPlane> 0.10 m (prevents headliner/sun-visor y=256..335 WHITE_CLIP_WALL),
  // while preserving tighter 0.08 m near planes and leaving chase mode (0) untouched at 0.30 m.
  assert(ResolveFh2CameraNearPlane(2u, 0.30f, np) && Near(np, 0.10));
  assert(ResolveFh2CameraNearPlane(2u, 0.08f, np) && Near(np, 0.08));
  assert(ResolveFh2CameraNearPlane(0u, 0.30f, np) && Near(np, 0.30));
  assert(!ResolveFh2CameraNearPlane(2u, 0.0f, np));

  // NC-L4-8: Unknown camera vtable & invalid near-plane distances MUST fail loudly!
  assert(ClassifyFh2CameraNearPlane(0xDEADBEEFu).source == Fh2CamNearSource::kUnknown);
  assert(!ValidateFh2CameraNearPlane(0.0f, np));
  assert(!ValidateFh2CameraNearPlane(0.005f, np));
  assert(!ValidateFh2CameraNearPlane(10.0f, np));
  assert(!ValidateFh2CameraNearPlane(std::numeric_limits<float>::quiet_NaN(), np));

  // Positive + NC-L4-12: Authoritative TU2 CCar+15606 (headlights_on) && !(CCar+15605 suppressed).
  bool hl = true;
  // Golden hour 19:00 before stagger triggers: CCar+15606 == 0 -> headlamps MUST stay OFF.
  assert(DecodeFh2GuestHeadlights(0u, 0u, hl) && !hl);
  // Active night headlamps: CCar+15606 == 1 && CCar+15605 == 0 -> ON.
  assert(DecodeFh2GuestHeadlights(1u, 0u, hl) && hl);
  // Suppressed (e.g. pop-up cover closing): CCar+15606 == 1 && CCar+15605 == 1 -> OFF.
  assert(DecodeFh2GuestHeadlights(1u, 1u, hl) && !hl);
  // Negative control: corrupt non-boolean bytes (> 1) MUST fail loudly!
  assert(!DecodeFh2GuestHeadlights(2u, 0u, hl) && !hl);
  assert(!DecodeFh2GuestHeadlights(1u, 0xFFu, hl) && !hl);

  // Positive + NC-L4-13: Authoritative TU2 CCarPart upgrade visibility (part_obj+280 enabled set
  // by sub_82F3BAE8 -> sub_82F211F8 and gated by sub_82F2A350) -> SHIFT_CAR_UPGRADE_ROLL_CAGE.
  uint8_t upg = 0xFFu;
  assert(DecodeFh2CarUpgradePartFlag("cagerace", 1u, upg) &&
         upg == Fh2CarL4Layout::kUpgradeFlagRollCage);
  assert(DecodeFh2CarUpgradePartFlag("rollcagerace", 1u, upg) &&
         upg == Fh2CarL4Layout::kUpgradeFlagRollCage);
  assert(DecodeFh2CarUpgradePartFlag("cagerace_a", 1u, upg) &&
         upg == Fh2CarL4Layout::kUpgradeFlagRollCage);
  assert(DecodeFh2CarUpgradePartFlag("rollcagerace_lod0", 1u, upg) &&
         upg == Fh2CarL4Layout::kUpgradeFlagRollCage);
  // Negative control (stock car): disabled cagerace/rollcagerace (part_obj+280 == 0) MUST NOT set flag!
  assert(DecodeFh2CarUpgradePartFlag("cagerace", 0u, upg) && upg == 0u);
  assert(DecodeFh2CarUpgradePartFlag("rollcagerace", 0u, upg) && upg == 0u);
  // Negative control (unrelated parts): active non-cage parts MUST NOT set roll cage flag!
  assert(DecodeFh2CarUpgradePartFlag("interior", 1u, upg) && upg == 0u);
  assert(DecodeFh2CarUpgradePartFlag("cageracefoo", 1u, upg) && upg == 0u);
  assert(DecodeFh2CarUpgradePartFlag("bumperf", 1u, upg) && upg == 0u);
  // Negative control (offset drift): corrupt non-boolean enabled byte (> 1) MUST fail loudly!
  assert(!DecodeFh2CarUpgradePartFlag("cagerace", 2u, upg) && upg == 0u);
  assert(!DecodeFh2CarUpgradePartFlag("rollcagerace", 0xFFu, upg) && upg == 0u);
}

void TestAsyncLiveryWorkerNonBlockingAndCancellation() {
  struct DummyDesc {
    uint32_t car_id = 0u;
    uint32_t track_id = 0u;
  };
  struct DummyKey {
    uint32_t car_id = 0u;
    uint32_t track_id = 0u;
    bool operator==(const DummyKey&) const = default;
  };

  std::mutex gate_mu;
  std::condition_variable gate_cv;
  bool allow_finish = false;
  bool entered_extract = false;
  std::atomic<int> extract_calls{0};

  AsyncLiveryWorker<DummyDesc, DummyKey> worker;
  worker.Start([&](const DummyDesc& d, std::vector<uint8_t>& out, uint32_t& fmt,
                   bool& is_rgba) -> bool {
    extract_calls.fetch_add(1, std::memory_order_relaxed);
    {
      std::unique_lock<std::mutex> lk(gate_mu);
      entered_extract = true;
      gate_cv.notify_all();
      gate_cv.wait(lk, [&]() { return allow_finish; });
    }
    out.assign(16u, uint8_t(d.car_id & 0xFFu));
    fmt = 1u;
    is_rgba = false;
    return true;
  });

  // 1. Non-blocking Enqueue returns immediately even while worker is blocked in extract!
  const auto t0 = std::chrono::steady_clock::now();
  assert(worker.Enqueue(0x1001u, DummyDesc{42u, 1u}, DummyKey{42u, 1u}));
  // Duplicate key for same stable_id MUST dedup (return false).
  assert(!worker.Enqueue(0x1001u, DummyDesc{42u, 1u}, DummyKey{42u, 1u}));
  const auto dt_ms =
      std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0)
          .count();
  assert(dt_ms < 50);

  // Wait until background thread is actively inside slow extract.
  {
    std::unique_lock<std::mutex> lk(gate_mu);
    assert(gate_cv.wait_for(lk, std::chrono::seconds(2), [&]() { return entered_extract; }));
  }

  // NC-L4-9: CancelAll (world/track swap) while extract is in flight MUST discard the stale result!
  worker.CancelAll();
  {
    std::lock_guard<std::mutex> lk(gate_mu);
    allow_finish = true;
  }
  gate_cv.notify_all();

  // Enqueue a fresh job on the new world generation and verify ONLY the new job completes.
  assert(worker.Enqueue(0x1001u, DummyDesc{99u, 2u}, DummyKey{99u, 2u}));
  AsyncLiveryWorker<DummyDesc, DummyKey>::CompletedJob done{};
  bool got = false;
  for (int i = 0; i < 200; ++i) {
    if (worker.TakeCompleted(done)) {
      got = true;
      break;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  assert(got);
  assert(done.stable_id == 0x1001u);
  assert(done.desc.car_id == 99u && done.desc.track_id == 2u);
  assert(done.payload.size() == 16u && done.payload[0] == 99u);

  // NC-L4-10: CancelCar discards queued/completed livery for that car cleanly.
  assert(worker.Enqueue(0x2002u, DummyDesc{77u, 2u}, DummyKey{77u, 2u}));
  for (int i = 0; i < 100 && worker.CompletedCount() == 0u; ++i) {
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  worker.CancelCar(0x2002u);
  assert(!worker.TakeCompleted(done));

  // Clean Stop() joins background thread and rejects subsequent Enqueue calls.
  worker.Stop();
  assert(!worker.IsRunning());
  assert(!worker.Enqueue(0x3003u, DummyDesc{1u, 2u}, DummyKey{1u, 2u}));
}

void TestActiveAeroDeployAndNegativeControls() {
  constexpr uint32_t kBase = 0x300000u;
  constexpr uint32_t kSize = 0x4000u;
  uint8_t mem[kSize]{};
  auto valid = [&](uint32_t a, size_t n) {
    return a >= kBase && n > 0u && a + n <= kBase + kSize;
  };
  auto wr32 = [&](uint32_t a, uint32_t v) {
    const uint32_t o = a - kBase;
    mem[o + 0] = uint8_t(v >> 24);
    mem[o + 1] = uint8_t(v >> 16);
    mem[o + 2] = uint8_t(v >> 8);
    mem[o + 3] = uint8_t(v);
  };
  auto wrf32 = [&](uint32_t a, float v) {
    uint32_t bits = 0u;
    std::memcpy(&bits, &v, sizeof(bits));
    wr32(a, bits);
  };
  auto rd32 = [&](uint32_t a) {
    const uint32_t o = a - kBase;
    return (uint32_t(mem[o + 0]) << 24) | (uint32_t(mem[o + 1]) << 16) |
           (uint32_t(mem[o + 2]) << 8) | uint32_t(mem[o + 3]);
  };
  auto rdf32 = [&](uint32_t a) {
    const uint32_t bits = rd32(a);
    float v = 0.0f;
    std::memcpy(&v, &bits, sizeof(v));
    return v;
  };

  constexpr uint32_t kAnimBase = kBase + 0x3000u;
  constexpr uint32_t kFakeCar = kAnimBase - Fh2CarL4Layout::kCarAnimBaseOfs;
  constexpr uint32_t kCtrls = kBase + 0x3100u;
  constexpr uint32_t kClips = kBase + 0x3200u;
  auto valid_car = [&](uint32_t a, size_t n) { return valid(a, n); };

  // Positive: 2 controllers, 2nd has 2 clips (0.25 and 0.75) -> max_deploy = 0.75.
  wr32(kAnimBase + Fh2CarL4Layout::kAnimCtrlsBeginOfs, kCtrls);
  wr32(kAnimBase + Fh2CarL4Layout::kAnimCtrlsEndOfs,
       kCtrls + 2u * Fh2CarL4Layout::kAnimCtrlStride);
  wr32(kCtrls + Fh2CarL4Layout::kAnimCtrlStride + Fh2CarL4Layout::kAnimClipsBeginOfs, kClips);
  wr32(kCtrls + Fh2CarL4Layout::kAnimCtrlStride + Fh2CarL4Layout::kAnimClipsEndOfs,
       kClips + 2u * Fh2CarL4Layout::kAnimClipStride);
  // Clip 0: min=10, max=50, cur=20 -> 0.25
  wrf32(kClips + 0u, 10.0f);
  wrf32(kClips + 4u, 50.0f);
  wrf32(kClips + 12u, 20.0f);
  // Clip 1: min=0, max=2, cur=1.5 -> 0.75
  wrf32(kClips + Fh2CarL4Layout::kAnimClipStride + 0u, 0.0f);
  wrf32(kClips + Fh2CarL4Layout::kAnimClipStride + 4u, 2.0f);
  wrf32(kClips + Fh2CarL4Layout::kAnimClipStride + 12u, 1.5f);

  float dep = -1.0f;
  Fh2ActiveAeroDiag diag{};
  assert(ReadFh2ActiveAeroDeploy(valid_car, rd32, rdf32, kFakeCar, dep, &diag) &&
         Near(dep, 0.75));
  assert(diag.ctrl_count == 2u && diag.clip_count == 2u);
  assert(Near(diag.min_val, 0.0) && Near(diag.max_val, 2.0) && Near(diag.cur_val, 1.5) &&
         Near(diag.max_deploy, 0.75));

  // Positive: clamps overshoot above max to 1.0 and undershoot below min to 0.0.
  wrf32(kClips + Fh2CarL4Layout::kAnimClipStride + 12u, 5.0f);
  assert(ReadFh2ActiveAeroDeploy(valid_car, rd32, rdf32, kFakeCar, dep, &diag) &&
         Near(dep, 1.0));
  assert(Near(diag.max_deploy, 1.0) && Near(diag.cur_val, 5.0));

  // NC-AERO-1: NaN clip value ignored; corrupt clip stride fails loudly with out=0.
  wrf32(kClips + 12u, std::numeric_limits<float>::quiet_NaN());
  wrf32(kClips + Fh2CarL4Layout::kAnimClipStride + 4u, 0.0f);  // mx <= mn
  assert(!ReadFh2ActiveAeroDeploy(valid_car, rd32, rdf32, kFakeCar, dep, &diag) && dep == 0.0f);
  assert(diag.ctrl_count == 0u && diag.clip_count == 0u && diag.max_deploy == 0.0f);

  // NC-AERO-2: corrupt controller stride (% 44 != 0) MUST fail loudly.
  wr32(kAnimBase + Fh2CarL4Layout::kAnimCtrlsEndOfs, kCtrls + 45u);
  assert(!ReadFh2ActiveAeroDeploy(valid_car, rd32, rdf32, kFakeCar, dep, &diag) && dep == 0.0f);

  // NC-AERO-3: empty controller vector returns false with deploy=0 (no speed guessing).
  wr32(kAnimBase + Fh2CarL4Layout::kAnimCtrlsEndOfs, kCtrls);
  assert(!ReadFh2ActiveAeroDeploy(valid_car, rd32, rdf32, kFakeCar, dep, &diag) && dep == 0.0f);
}

void TestDiscreteWingDeployAndNegativeControls() {
  constexpr uint32_t kBase = 0x500000u;
  constexpr uint32_t kSize = 0x8000u;
  uint8_t mem[kSize]{};
  auto valid = [&](uint32_t a, size_t n) {
    return a >= kBase && n > 0u && a + n <= kBase + kSize;
  };
  auto wr32 = [&](uint32_t a, uint32_t v) {
    const uint32_t o = a - kBase;
    mem[o + 0] = uint8_t(v >> 24);
    mem[o + 1] = uint8_t(v >> 16);
    mem[o + 2] = uint8_t(v >> 8);
    mem[o + 3] = uint8_t(v);
  };
  auto wrf32 = [&](uint32_t a, float v) {
    uint32_t bits = 0u;
    std::memcpy(&bits, &v, sizeof(bits));
    wr32(a, bits);
  };
  auto wrf64 = [&](uint32_t a, double v) {
    uint64_t bits = 0u;
    std::memcpy(&bits, &v, sizeof(bits));
    wr32(a, uint32_t(bits >> 32));
    wr32(a + 4u, uint32_t(bits & 0xFFFFFFFFu));
  };
  auto wrstr = [&](uint32_t a, const char* s, uint32_t heap_buf) {
    const uint32_t len = uint32_t(std::strlen(s));
    if (len < 16u) {
      std::memcpy(mem + (a - kBase), s, len);
      wr32(a + 16u, len);
      wr32(a + 20u, 15u);
    } else {
      std::memcpy(mem + (heap_buf - kBase), s, len);
      wr32(a, heap_buf);
      wr32(a + 16u, len);
      wr32(a + 20u, 31u);
    }
  };
  auto rd32 = [&](uint32_t a) {
    const uint32_t o = a - kBase;
    return (uint32_t(mem[o + 0]) << 24) | (uint32_t(mem[o + 1]) << 16) |
           (uint32_t(mem[o + 2]) << 8) | uint32_t(mem[o + 3]);
  };
  auto rd8 = [&](uint32_t a) { return mem[a - kBase]; };
  auto rdf32 = [&](uint32_t a) {
    const uint32_t bits = rd32(a);
    float v = 0.0f;
    std::memcpy(&v, &bits, sizeof(v));
    return v;
  };
  auto rdbytes = [&](uint32_t a, void* dst, size_t n) {
    if (!valid(a, n)) return false;
    std::memcpy(dst, mem + (a - kBase), n);
    return true;
  };

  constexpr uint32_t kAnimBase = kBase + 0x4000u;
  constexpr uint32_t kCar = kAnimBase - Fh2CarL4Layout::kCarAnimBaseOfs;
  constexpr uint32_t kEnts = kBase + 0x4100u;
  constexpr uint32_t kStateOff = kBase + 0x4400u;
  constexpr uint32_t kStateDf1 = kBase + 0x4480u;
  constexpr uint32_t kTrig = kBase + 0x4500u;
  constexpr uint32_t kHeapStr = kBase + 0x4700u;

  wrstr(kStateOff, "Off", 0u);
  wrstr(kStateDf1, "DownforceOne", 0u);
  wr32(kAnimBase + Fh2CarL4Layout::kAnimDiscBeginOfs, kEnts);
  wr32(kAnimBase + Fh2CarL4Layout::kAnimDiscEndOfs,
       kEnts + 2u * Fh2CarL4Layout::kAnimDiscStride);

  // Entry 0: headlight Open (MUST be ignored — NC-WING-1).
  const uint32_t e0 = kEnts;
  wrstr(e0 + Fh2CarL4Layout::kAnimDiscPartNameOfs, "headlight", 0u);
  wr32(e0 + Fh2CarL4Layout::kAnimDiscCurStatePtrOfs, kStateDf1);
  mem[e0 + Fh2CarL4Layout::kAnimDiscPlayingOfs - kBase] = 0u;

  // Entry 1: RearWing Off (idle) -> deploy=0.0.
  const uint32_t e1 = kEnts + Fh2CarL4Layout::kAnimDiscStride;
  wrstr(e1 + Fh2CarL4Layout::kAnimDiscPartNameOfs, "RearWing", 0u);
  wr32(e1 + Fh2CarL4Layout::kAnimDiscCurStatePtrOfs, kStateOff);
  mem[e1 + Fh2CarL4Layout::kAnimDiscPlayingOfs - kBase] = 0u;

  float dep = -1.0f;
  Fh2ActiveAeroDiag diag{};
  assert(ReadFh2DiscreteWingDeploy(valid, rd32, rd8, rdf32, rdbytes, kCar, dep, &diag));
  assert(Near(dep, 0.0) && diag.disc_count == 2u && diag.disc_wing_found == 1u);

  // Positive: RearWing transitioning Off -> DownforceOne at t=0.4s / 1.0s -> 0.4.
  wrstr(kTrig + Fh2CarL4Layout::kAnimTrigTargetOfs, "DownforceOne", kHeapStr);
  wrf32(kTrig + Fh2CarL4Layout::kAnimTrigDurationOfs, 1.0f);
  wr32(e1 + Fh2CarL4Layout::kAnimDiscCurTrigPtrOfs, kTrig);
  wrf64(e1 + Fh2CarL4Layout::kAnimDiscCurTimeOfs, 0.4);
  mem[e1 + Fh2CarL4Layout::kAnimDiscPlayingOfs - kBase] = 1u;
  assert(ReadFh2DiscreteWingDeploy(valid, rd32, rd8, rdf32, rdbytes, kCar, dep, &diag));
  assert(Near(dep, 0.4) && diag.disc_playing == 1u);

  // Positive: RearWing settled in DownforceOne (idle) -> 1.0.
  wr32(e1 + Fh2CarL4Layout::kAnimDiscCurStatePtrOfs, kStateDf1);
  mem[e1 + Fh2CarL4Layout::kAnimDiscPlayingOfs - kBase] = 0u;
  assert(ReadFh2DiscreteWingDeploy(valid, rd32, rd8, rdf32, rdbytes, kCar, dep, &diag));
  assert(Near(dep, 1.0));

  // Positive: RearWing transitioning DownforceOne -> Off at t=0.75s / 1.0s -> 0.25.
  wrstr(kTrig + Fh2CarL4Layout::kAnimTrigTargetOfs, "Off", 0u);
  wrf64(e1 + Fh2CarL4Layout::kAnimDiscCurTimeOfs, 0.75);
  mem[e1 + Fh2CarL4Layout::kAnimDiscPlayingOfs - kBase] = 1u;
  assert(ReadFh2DiscreteWingDeploy(valid, rd32, rd8, rdf32, rdbytes, kCar, dep, &diag));
  assert(Near(dep, 0.25));

  // NC-WING-2: EngineVent & headlight only (no RearWing) -> returns false, deploy=0.
  wrstr(e1 + Fh2CarL4Layout::kAnimDiscPartNameOfs, "EngineVent", 0u);
  assert(!ReadFh2DiscreteWingDeploy(valid, rd32, rd8, rdf32, rdbytes, kCar, dep, &diag) &&
         dep == 0.0f);

  // NC-WING-3: corrupt playing flag (> 1) MUST be ignored loudly.
  wrstr(e1 + Fh2CarL4Layout::kAnimDiscPartNameOfs, "RearLowerWing", 0u);
  mem[e1 + Fh2CarL4Layout::kAnimDiscPlayingOfs - kBase] = 7u;
  assert(!ReadFh2DiscreteWingDeploy(valid, rd32, rd8, rdf32, rdbytes, kCar, dep, &diag) &&
         dep == 0.0f);

  // NC-WING-4: corrupt vector stride (% 96 != 0) MUST fail loudly.
  wr32(kAnimBase + Fh2CarL4Layout::kAnimDiscEndOfs, kEnts + 97u);
  assert(!ReadFh2DiscreteWingDeploy(valid, rd32, rd8, rdf32, rdbytes, kCar, dep, &diag) &&
         dep == 0.0f);
}

void TestRaceSteerWheelRadAndNegativeControls() {
  constexpr uint32_t kBase = 0x400000u;
  constexpr uint32_t kSize = 0x8000u;
  uint8_t mem[kSize]{};
  auto valid = [&](uint32_t a, size_t n) {
    return a >= kBase && n > 0u && a + n <= kBase + kSize;
  };
  auto wrf32 = [&](uint32_t a, float v) {
    uint32_t bits = 0u;
    std::memcpy(&bits, &v, sizeof(bits));
    const uint32_t o = a - kBase;
    mem[o + 0] = uint8_t(bits >> 24);
    mem[o + 1] = uint8_t(bits >> 16);
    mem[o + 2] = uint8_t(bits >> 8);
    mem[o + 3] = uint8_t(bits);
  };
  auto rdf32 = [&](uint32_t a) {
    const uint32_t o = a - kBase;
    const uint32_t bits = (uint32_t(mem[o + 0]) << 24) | (uint32_t(mem[o + 1]) << 16) |
                          (uint32_t(mem[o + 2]) << 8) | uint32_t(mem[o + 3]);
    float v = 0.0f;
    std::memcpy(&v, &bits, sizeof(v));
    return v;
  };

  constexpr uint32_t kCar = kBase + 0x100u;
  constexpr uint32_t kPres = kBase + 0x5000u;
  Fh2RaceSteerWheelSource src = Fh2RaceSteerWheelSource::kZero;

  // Positive: kCarField with zero offset returns car+15728 directly.
  wrf32(kCar + Fh2CarL4Layout::kCarSteerWheelRadOfs, -0.85f);
  wrf32(kCar + Fh2CarL4Layout::kCarSteerWheelOffsetOfs, 0.0f);
  wrf32(kPres + Fh2CarL4Layout::kPresSteerWheelRadOfs, 0.33f);
  assert(Near(ReadFh2RaceSteerWheelRad(kCar, kPres, 0.5f, valid, rdf32, &src), -0.85));
  assert(src == Fh2RaceSteerWheelSource::kCarField);

  // Positive: kCarField sums car+15728 + car+15736.
  wrf32(kCar + Fh2CarL4Layout::kCarSteerWheelOffsetOfs, 0.15f);
  assert(Near(ReadFh2RaceSteerWheelRad(kCar, kPres, 0.5f, valid, rdf32, &src), -0.70));
  assert(src == Fh2RaceSteerWheelSource::kCarField);

  // Negative control: NaN or out-of-range offset is ignored, angle preserved.
  wrf32(kCar + Fh2CarL4Layout::kCarSteerWheelOffsetOfs, std::numeric_limits<float>::quiet_NaN());
  assert(Near(ReadFh2RaceSteerWheelRad(kCar, kPres, 0.5f, valid, rdf32, &src), -0.85));
  assert(src == Fh2RaceSteerWheelSource::kCarField);
  wrf32(kCar + Fh2CarL4Layout::kCarSteerWheelOffsetOfs, 4.0f);
  assert(Near(ReadFh2RaceSteerWheelRad(kCar, kPres, 0.5f, valid, rdf32, &src), -0.85));
  assert(src == Fh2RaceSteerWheelSource::kCarField);

  // Negative control: corrupt car+15728 (NaN / +-10.0 rad) falls back to pres+5212.
  wrf32(kCar + Fh2CarL4Layout::kCarSteerWheelRadOfs, std::numeric_limits<float>::quiet_NaN());
  assert(Near(ReadFh2RaceSteerWheelRad(kCar, kPres, 0.5f, valid, rdf32, &src), 0.33));
  assert(src == Fh2RaceSteerWheelSource::kPresentationField);
  wrf32(kCar + Fh2CarL4Layout::kCarSteerWheelRadOfs, 10.0f);
  assert(Near(ReadFh2RaceSteerWheelRad(kCar, kPres, 0.5f, valid, rdf32, &src), 0.33));
  assert(src == Fh2RaceSteerWheelSource::kPresentationField);
  wrf32(kCar + Fh2CarL4Layout::kCarSteerWheelRadOfs, -10.0f);
  assert(Near(ReadFh2RaceSteerWheelRad(kCar, kPres, 0.5f, valid, rdf32, &src), 0.33));
  assert(src == Fh2RaceSteerWheelSource::kPresentationField);

  // Fallback: corrupt pres+5212 falls back to clamped steer_in * pi/2.
  wrf32(kPres + Fh2CarL4Layout::kPresSteerWheelRadOfs, -10.0f);
  assert(Near(ReadFh2RaceSteerWheelRad(kCar, kPres, 0.5f, valid, rdf32, &src), 0.78539818));
  assert(src == Fh2RaceSteerWheelSource::kControlFallback);
  assert(Near(ReadFh2RaceSteerWheelRad(0u, 0u, -2.0f, valid, rdf32, &src), -1.57079637));
  assert(src == Fh2RaceSteerWheelSource::kControlFallback);

  // Negative control: steer_in = NaN with no valid guest fields returns 0.0 (kZero).
  assert(Near(ReadFh2RaceSteerWheelRad(0u, 0u, std::numeric_limits<float>::quiet_NaN(), valid,
                                       rdf32, &src),
              0.0));
  assert(src == Fh2RaceSteerWheelSource::kZero);
}

void TestWheelLocalCentreSuspensionAndNegativeControls() {
  // Positive: rotated chassis (90 deg yaw around +Y) projects world visual hub (wb+224)
  // accurately into chassis-local (lx, ly, lz).
  const double chassis[3] = {-3074.99, 76.8125, -2505.32};
  const float rx[3] = {0.0f, 0.0f, -1.0f};
  const float ry[3] = {0.0f, 1.0f, 0.0f};
  const float rz[3] = {1.0f, 0.0f, 0.0f};
  // Desired local hub: lx = -0.82 m (left), ly = -0.0503 m (compressed 8 cm above static -0.1303 m),
  // lz = +1.32 m (front axle).
  const double hub_world[3] = {
      chassis[0] + (-0.82) * rx[0] + (-0.0503) * ry[0] + 1.32 * rz[0],
      chassis[1] + (-0.82) * rx[1] + (-0.0503) * ry[1] + 1.32 * rz[1],
      chassis[2] + (-0.82) * rx[2] + (-0.0503) * ry[2] + 1.32 * rz[2],
  };
  float local_c[3]{};
  assert(ComputeFh2WheelLocalCentre(chassis, hub_world, rx, ry, rz, local_c));
  assert(Near(local_c[0], -0.82, 1e-4));
  assert(Near(local_c[1], -0.0503, 1e-4));
  assert(Near(local_c[2], 1.32, 1e-4));

  // BUG-10 regression check (AUD_R8Plus_13 Data_CarBody lift=0.4601 m, R_outer=0.3298 m, pitch=0):
  // Static rest hub is by_rest=0.3298 (my_rest=-0.1303 m). Under 8 cm suspension compression,
  // chassis drops 0.08 m so live wb+224 sits at my=-0.0503 m; mapping through body_to_model_^-1
  // yields by = my + lift = 0.4098 m (+0.08 m upward relative to chassis), keeping tire bottom
  // flush with asphalt instead of clipping 8 cm below the road surface.
  constexpr float kR8Lift = 0.4601f;
  constexpr float kR8StaticBodyY = 0.3298f;
  const float live_body_y = local_c[1] + kR8Lift;
  assert(Near(live_body_y - kR8StaticBodyY, 0.08, 1e-3));

  // NC-L4-14a: NaN wheel hub world position MUST fail loudly and zero output.
  const double nan_d = std::numeric_limits<double>::quiet_NaN();
  const double bad_hub_nan[3] = {chassis[0], nan_d, chassis[2]};
  assert(!ComputeFh2WheelLocalCentre(chassis, bad_hub_nan, rx, ry, rz, local_c));
  assert(local_c[0] == 0.0f && local_c[1] == 0.0f && local_c[2] == 0.0f);

  // NC-L4-14b: NaN chassis origin MUST fail loudly and zero output.
  const double bad_chassis_nan[3] = {nan_d, chassis[1], chassis[2]};
  assert(!ComputeFh2WheelLocalCentre(bad_chassis_nan, hub_world, rx, ry, rz, local_c));
  assert(local_c[0] == 0.0f && local_c[1] == 0.0f && local_c[2] == 0.0f);

  // NC-L4-14c: Uninitialized/stale hub far from car (>= 4.0 m, e.g. world origin) MUST fail loudly.
  const double stale_origin_hub[3] = {0.0, 0.0, 0.0};
  assert(!ComputeFh2WheelLocalCentre(chassis, stale_origin_hub, rx, ry, rz, local_c));
  const double far_hub[3] = {chassis[0], chassis[1] + 4.1, chassis[2]};
  assert(!ComputeFh2WheelLocalCentre(chassis, far_hub, rx, ry, rz, local_c));

  // NC-L4-14d: Non-orthonormal or left-handed rotation basis MUST fail loudly.
  const float bad_rx_lh[3] = {0.0f, 0.0f, 1.0f};  // det = -1
  assert(!ComputeFh2WheelLocalCentre(chassis, hub_world, bad_rx_lh, ry, rz, local_c));
  const float bad_rx_scaled[3] = {0.0f, 0.0f, -2.0f};
  assert(!ComputeFh2WheelLocalCentre(chassis, hub_world, bad_rx_scaled, ry, rz, local_c));
}

}  // namespace

int main() {
  TestExactChassisOriginAndNegativeControls();
  TestWheelSteerPreferenceAndFallback();
  TestDriverHandsModeAndStaleCarIdNegativeControl();
  TestLiveryValidationRebakeHashAndNegativeControls();
  TestCarDamageFlagsAndNegativeControls();
  TestRearviewMirrorFrustumAndNegativeControls();
  TestPrimeSpawnGatingAndNegativeControls();
  TestGuestBackfireAndCameraNearPlane();
  TestAsyncLiveryWorkerNonBlockingAndCancellation();
  TestActiveAeroDeployAndNegativeControls();
  TestDiscreteWingDeployAndNegativeControls();
  TestRaceSteerWheelRadAndNegativeControls();
  TestWheelLocalCentreSuspensionAndNegativeControls();
  std::cout << "fh2_car_l4_tests: all positive + negative control assertions passed.\n";
  return 0;
}
