#include "native_renderer/forzatech_bridge/fh2_vfx_l5.h"

#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <vector>

namespace {

using namespace lavender_shift::native_renderer::forzatech_bridge;

void WriteBeU16(uint8_t* dst, uint16_t v) {
  dst[0] = uint8_t((v >> 8u) & 0xFFu);
  dst[1] = uint8_t(v & 0xFFu);
}

void WriteBeU32(uint8_t* dst, uint32_t v) {
  dst[0] = uint8_t((v >> 24u) & 0xFFu);
  dst[1] = uint8_t((v >> 16u) & 0xFFu);
  dst[2] = uint8_t((v >> 8u) & 0xFFu);
  dst[3] = uint8_t(v & 0xFFu);
}

void WriteBeF32(uint8_t* dst, float f) {
  uint32_t u = 0u;
  std::memcpy(&u, &f, sizeof(u));
  WriteBeU32(dst, u);
}

bool Near(float a, float b, float eps = 1e-3f) { return std::fabs(a - b) <= eps; }

void TestPreTeleportPrimeSpawnGateAndAbort() {
  // Positive: load_ready=true at real save position (-4152, -1740) -> start priming.
  assert(ShouldStartFh2SpawnPrime(true, -4152.0, -1740.0));
  // Positive: live car moving 45 m within priming focus -> do NOT abort.
  assert(!ShouldAbortFh2InFlightPrime(true, true, -4152.0, -1740.0, -4120.0, -1710.0));

  // NC-L5-1: Pre-teleport race guard — load_ready=false at default spawn (5637, -5912) MUST fail!
  assert(!ShouldStartFh2SpawnPrime(false, 5637.0, -5912.0));
  // Near-origin and NaN positions MUST fail!
  assert(!ShouldStartFh2SpawnPrime(true, 0.5, 0.5));
  assert(!ShouldStartFh2SpawnPrime(true, std::numeric_limits<double>::quiet_NaN(), -1740.0));
  // Stale in-flight prime MUST abort loudly when focus teleports > 150 m (5637,-5912 -> -4152,-1740).
  assert(ShouldAbortFh2InFlightPrime(true, true, 5637.0, -5912.0, -4152.0, -1740.0));
  // Idle or missing priming focus does not spuriously abort.
  assert(!ShouldAbortFh2InFlightPrime(false, true, 5637.0, -5912.0, -4152.0, -1740.0));
  assert(!ShouldAbortFh2InFlightPrime(true, false, 5637.0, -5912.0, -4152.0, -1740.0));
}

void TestCrowdVisibilityAndDecoding() {
  // Positive tile visibility.
  assert(IsFh2CrowdTileVisible(1u, 1u, 1u, 1u, 1u, 0u, 0u, 0u, 0u));
  assert(IsFh2CrowdTileVisible(1u, 1u, 1u, 0u, 1u, 0u, 0u, 1u, 1u));

  // NC-L5-2: Hidden / disabled / route-culled crowd tiles MUST be rejected.
  assert(!IsFh2CrowdTileVisible(0u, 1u, 1u, 1u, 1u, 0u, 0u, 0u, 0u));  // bad state
  assert(!IsFh2CrowdTileVisible(1u, 0u, 1u, 1u, 1u, 0u, 0u, 0u, 0u));  // inactive
  assert(!IsFh2CrowdTileVisible(1u, 1u, 0u, 0u, 1u, 0u, 0u, 0u, 0u));  // ref=0 && visible=0
  assert(!IsFh2CrowdTileVisible(1u, 1u, 1u, 1u, 0u, 0u, 0u, 0u, 0u));  // disabled
  assert(!IsFh2CrowdTileVisible(1u, 1u, 1u, 1u, 1u, 1u, 0u, 0u, 0u));  // hidden (+55)
  assert(!IsFh2CrowdTileVisible(1u, 1u, 1u, 1u, 1u, 0u, 1u, 0u, 0u));  // force_hidden (+56)
  assert(!IsFh2CrowdTileVisible(1u, 1u, 1u, 1u, 1u, 0u, 0u, 1u, 0u));  // route_tagged & !route_vis

  const float bmin[3] = {-100.0f, 10.0f, -200.0f};
  const float bmax[3] = {100.0f, 30.0f, 200.0f};
  uint8_t rec12[12] = {};
  WriteBeU16(rec12 + 0u, 32768u);  // ~0.0f
  WriteBeU16(rec12 + 2u, 65535u);  // 30.0f
  WriteBeU16(rec12 + 4u, 0u);      // -200.0f
  rec12[6] = 128u;                 // ~pi rad
  rec12[7] = 5u;                   // crowd_class
  rec12[8] = 0u;                   // standard spectator
  rec12[9] = 180u;
  rec12[10] = 160u;
  rec12[11] = 140u;

  uint8_t rt12[12] = {};
  WriteBeU16(rt12 + 0u, 0x3D00u);  // IEEE f16 = 1.25f
  rt12[4] = 42u;                   // model_seed

  ShiftCrowdSpectatorState spec{};
  assert(DecodeFh2CrowdSpectator(bmin, bmax, rec12, rt12, 0.0, -190.0, false, 420.0 * 420.0, spec));
  assert(Near(spec.pos[0], 0.0f, 0.02f));
  assert(Near(spec.pos[1], 30.0f, 0.01f));
  assert(Near(spec.pos[2], -200.0f, 0.01f));
  assert(spec.crowd_class == 5u);
  assert(spec.lm_rgb[0] == 180u && spec.lm_rgb[1] == 160u && spec.lm_rgb[2] == 140u);
  assert((spec.flags & SHIFT_CROWD_FLAG_HAS_SCALE) != 0u);
  assert(Near(spec.scale, 1.25f, 1e-3f));
  assert(spec.model_seed == 42u);

  // NC-L5-2b: Extra crowd rejected when show_extra_crowds == false.
  uint8_t extra_rec[12];
  std::memcpy(extra_rec, rec12, sizeof(extra_rec));
  extra_rec[8] = 1u;
  assert(!DecodeFh2CrowdSpectator(bmin, bmax, extra_rec, rt12, 0.0, -190.0, false, 420.0 * 420.0,
                                  spec));
  assert(DecodeFh2CrowdSpectator(bmin, bmax, extra_rec, rt12, 0.0, -190.0, true, 420.0 * 420.0,
                                 spec));

  // NC-L5-2c: Out-of-range spectator (> 420 m) and NaN bbox MUST be rejected.
  assert(!DecodeFh2CrowdSpectator(bmin, bmax, rec12, rt12, 1000.0, 1000.0, true, 420.0 * 420.0,
                                  spec));
  const float nan_bmin[3] = {std::numeric_limits<float>::quiet_NaN(), 10.0f, -200.0f};
  assert(!DecodeFh2CrowdSpectator(nan_bmin, bmax, rec12, rt12, 0.0, -190.0, true, 420.0 * 420.0,
                                  spec));
}

void TestAnimPgeoAndAirDisplayShowcase() {
  // Kind classification for real FH2 Air Display Team / showcase .pgeo stems.
  assert(ClassifyFh2AnimPgeoKind("Anim_AirDisplay_FighterJet_01") == 3u);
  assert(ClassifyFh2AnimPgeoKind("FH2_C130_CargoPlane_Showcase") == 3u);
  assert(ClassifyFh2AnimPgeoKind("Festival_Helicopter_02") == 1u);
  assert(ClassifyFh2AnimPgeoKind("Showcase_Biplane_Red") == 2u);
  assert(ClassifyFh2AnimPgeoKind("Horizon_HotAir_Balloon") == 4u);
  assert(ClassifyFh2AnimPgeoKind("Festival_FerrisWheel_Main") == 0u);

  // Positive: real guest Air Display Fighter Jet with valid transform.
  const float m_jet[16] = {
      1.0f, 0.0f, 0.0f, 0.0f,  // row 0
      0.0f, 1.0f, 0.0f, 0.0f,  // row 1
      0.0f, 0.0f, 1.0f, 0.0f,  // row 2
      -1200.0f, 185.5f, 440.0f, 1.0f,
  };
  ShiftAnimatedObjectState obj{};
  assert(BuildFh2AnimObjectState(0x41200000u, m_jet, "Anim_AirDisplay_FighterJet_01", 2u, 12.5f,
                                 false, 0u, 0u, obj));
  assert(obj.kind == 3u);
  assert(obj.mesh_group == 2u);
  assert(obj.instance_id == ((uint64_t(0x41200000u) << 16u) | 2u));
  assert((obj.flags & SHIFT_ANIM_OBJ_FLAG_SKINNED) == 0u);
  assert(Near(float(obj.pos[0]), -1200.0f));
  assert(Near(float(obj.pos[1]), 185.5f));
  assert(Near(float(obj.pos[2]), 440.0f));

  // Positive: skinned anim .pgeo with bones.
  ShiftAnimatedObjectState skinned{};
  assert(BuildFh2AnimObjectState(0x41300000u, m_jet, "Festival_Flag_Skinned", 0u, 3.0f, true, 16u,
                                 12u, skinned));
  assert((skinned.flags & SHIFT_ANIM_OBJ_FLAG_SKINNED) != 0u);
  assert(skinned.bone_offset == 16u && skinned.bone_count == 12u);

  // NC-L5-3: Fabricated showcase actor (guest_rt_obj == 0 or low ptr or empty name) MUST fail!
  assert(!BuildFh2AnimObjectState(0u, m_jet, "Anim_AirDisplay_FighterJet_01", 0u, 0.0f, false, 0u,
                                  0u, obj));
  assert(!BuildFh2AnimObjectState(0x1000u, m_jet, "Anim_AirDisplay_FighterJet_01", 0u, 0.0f, false,
                                  0u, 0u, obj));
  assert(!BuildFh2AnimObjectState(0x41200000u, m_jet, "", 0u, 0.0f, false, 0u, 0u, obj));

  // NC-L5-3b: Skinned mesh with bone_count == 0 MUST fail!
  assert(!BuildFh2AnimObjectState(0x41200000u, m_jet, "Festival_Flag_Skinned", 0u, 0.0f, true, 0u,
                                  0u, obj));

  // NC-L5-3c: NaN matrix, hidden zero-scale, huge scale, and origin/corrupt pos MUST fail!
  float m_bad[16];
  std::memcpy(m_bad, m_jet, sizeof(m_bad));
  m_bad[12] = std::numeric_limits<float>::quiet_NaN();
  assert(!BuildFh2AnimObjectState(0x41200000u, m_bad, "Anim_AirDisplay_FighterJet_01", 0u, 0.0f,
                                  false, 0u, 0u, obj));

  std::memcpy(m_bad, m_jet, sizeof(m_bad));
  m_bad[0] = m_bad[5] = m_bad[10] = 0.0f;  // hidden zero scale
  assert(!BuildFh2AnimObjectState(0x41200000u, m_bad, "Anim_AirDisplay_FighterJet_01", 0u, 0.0f,
                                  false, 0u, 0u, obj));

  std::memcpy(m_bad, m_jet, sizeof(m_bad));
  m_bad[0] = m_bad[5] = m_bad[10] = 200.0f;  // bogus scale > 100
  assert(!BuildFh2AnimObjectState(0x41200000u, m_bad, "Anim_AirDisplay_FighterJet_01", 0u, 0.0f,
                                  false, 0u, 0u, obj));

  std::memcpy(m_bad, m_jet, sizeof(m_bad));
  m_bad[12] = m_bad[13] = m_bad[14] = 0.0f;  // non-skinned at origin
  assert(!BuildFh2AnimObjectState(0x41200000u, m_bad, "Anim_AirDisplay_FighterJet_01", 0u, 0.0f,
                                  false, 0u, 0u, obj));
}

void TestSkidmarksRingAndDecoding() {
  // Positive header validation.
  assert(ValidateFh2SkidmarkRingHeader(0x42000000u, 0x42100000u, 32u, 0u, 128u));

  // NC-L5-4: Invalid pointers, zero quads, misaligned ring indices MUST fail!
  assert(!ValidateFh2SkidmarkRingHeader(0u, 0x42100000u, 32u, 0u, 128u));
  assert(!ValidateFh2SkidmarkRingHeader(0x42000000u, 0x2000u, 32u, 0u, 128u));
  assert(!ValidateFh2SkidmarkRingHeader(0x42000000u, 0x42100000u, 0u, 0u, 0u));
  assert(!ValidateFh2SkidmarkRingHeader(0x42000000u, 0x42100000u, 5000u, 0u, 128u));
  assert(!ValidateFh2SkidmarkRingHeader(0x42000000u, 0x42100000u, 32u, 2u, 128u));
  assert(!ValidateFh2SkidmarkRingHeader(0x42000000u, 0x42100000u, 32u, 0u, 130u));

  // Positive quad decode (4 x 28-byte big-endian vertices).
  std::vector<uint8_t> vb(Fh2VfxL5Layout::kSkidMaxVbVerts * Fh2VfxL5Layout::kSkidVbStride, 0u);
  const uint16_t vi[4] = {10u, 11u, 12u, 13u};
  for (int k = 0; k < 4; ++k) {
    uint8_t* vp = vb.data() + size_t(vi[k]) * Fh2VfxL5Layout::kSkidVbStride;
    WriteBeF32(vp + 0u, -100.0f + float(k));
    WriteBeF32(vp + 4u, 12.5f);
    WriteBeF32(vp + 8u, 250.0f + float(k) * 0.5f);
    WriteBeF32(vp + 12u, float(k & 1));
    WriteBeF32(vp + 16u, float((k >> 1) & 1));
    WriteBeF32(vp + 20u, 0.0f);
    WriteBeU32(vp + 24u, 0xC0202020u);
  }
  ShiftSkidQuadState quad{};
  assert(DecodeFh2SkidQuad(vb.data(), vi, quad));
  assert(Near(quad.v[2].pos[0], -98.0f));
  assert(Near(quad.v[2].pos[1], 12.5f));
  assert(Near(quad.v[2].pos[2], 251.0f));
  assert(quad.v[2].argb == 0xC0202020u);

  // NC-L5-4b: Out-of-range vertex index (>= 9000) and NaN vertex MUST fail!
  const uint16_t bad_vi[4] = {10u, 9000u, 12u, 13u};
  assert(!DecodeFh2SkidQuad(vb.data(), bad_vi, quad));
  WriteBeF32(vb.data() + size_t(vi[1]) * Fh2VfxL5Layout::kSkidVbStride,
             std::numeric_limits<float>::quiet_NaN());
  assert(!DecodeFh2SkidQuad(vb.data(), vi, quad));
}

void TestParticlesVtableAndDecoding() {
  // Positive: verified TU2 CParticleManagerComponent vtables.
  assert(IsFh2ParticleManagerVtable(0x82001C8Cu));
  assert(IsFh2ParticleManagerVtable(0x82252334u));

  // NC-L5-5a: Reject FH1 vtable and bogus vtables loudly!
  assert(!IsFh2ParticleManagerVtable(0x82001E8Cu));
  assert(!IsFh2ParticleManagerVtable(0u));
  assert(!IsFh2ParticleManagerVtable(0xDEADBEEFu));

  // Positive + NC-L5-5c: Validate live observed CParticleSystemManagerNew* (comp + 16).
  uint32_t out_comp = 0u;
  assert(ValidateFh2ObservedParticleMgr(0x41234510u, 0x82001C8Cu, out_comp));
  assert(out_comp == 0x41234500u);
  assert(ValidateFh2ObservedParticleMgr(0x41234510u, 0x82252334u, out_comp));
  assert(out_comp == 0x41234500u);
  assert(!ValidateFh2ObservedParticleMgr(0u, 0x82001C8Cu, out_comp));
  assert(!ValidateFh2ObservedParticleMgr(0x10004u, 0x82001C8Cu, out_comp));
  assert(!ValidateFh2ObservedParticleMgr(0x41234512u, 0x82001C8Cu, out_comp));  // unaligned
  assert(!ValidateFh2ObservedParticleMgr(0x41234510u, 0x82001E8Cu, out_comp));  // FH1 vtable!
  assert(!ValidateFh2ObservedParticleMgr(0x41234510u, 0xDEADBEEFu, out_comp));  // stale freed!

  // Positive: live 64-byte CParticle decode (TU2 p64 + 36 is normalized age_u in [0, 1)!).
  uint8_t p64[64] = {};
  WriteBeF32(p64 + 0u, -4150.0f);
  WriteBeF32(p64 + 4u, 22.0f);
  WriteBeF32(p64 + 8u, -1738.0f);
  WriteBeU16(p64 + 16u, 0x3C00u);  // vel.x = 1.0f
  WriteBeU16(p64 + 18u, 0x4000u);  // vel.y = 2.0f
  WriteBeU16(p64 + 20u, 0xBC00u);  // vel.z = -1.0f
  WriteBeU16(p64 + 32u, 0x3800u);  // size_x = 0.5f (raw half-extent radius)
  WriteBeU16(p64 + 34u, 0x3C00u);  // size_y = 1.0f (raw half-extent radius)
  WriteBeU16(p64 + 36u, 0x3400u);  // age_u = 0.25f (normalized [0, 1))
  WriteBeU16(p64 + 38u, 0x3800u);  // rand_seed = 0.5f
  WriteBeU16(p64 + 40u, 0x4000u);  // lifetime_sec = 2.0f
  WriteBeU16(p64 + 54u, 0x3C00u);  // rot = 1.0f
  p64[60] = 3u;                    // live flag bits 0 & 1 set (sub_82E8ED98)

  ShiftParticleState part{};
  assert(DecodeFh2Particle(p64, part));
  assert(Near(part.pos[0], -4150.0f));
  assert(Near(part.pos[1], 22.0f));
  assert(Near(part.pos[2], -1738.0f));
  assert(Near(part.vel[0], 1.0f));
  assert(Near(part.vel[1], 2.0f));
  assert(Near(part.vel[2], -1.0f));
  assert(Near(part.size_x, 0.5f));
  assert(Near(part.size_y, 1.0f));
  assert(Near(part.age_sec, 0.50f));  // age_u(0.25) * lifetime(2.0) == 0.50 s!
  assert(Near(part.lifetime_sec, 2.0f));

  // Positive (Backfire 0.10 s burst): age_u=0.50 -> age_sec=0.05 s (NOT raw 0.50 s -> u=5.0!).
  uint8_t bf[64];
  std::memcpy(bf, p64, sizeof(bf));
  WriteBeU16(bf + 36u, 0x3800u);  // age_u = 0.50f
  WriteBeU16(bf + 40u, 0x2E66u);  // lifetime_sec ~= 0.10f (0.099975586f)
  assert(DecodeFh2Particle(bf, part));
  assert(Near(part.lifetime_sec, 0.10f, 1e-3f));
  assert(Near(part.age_sec, 0.05f, 1e-3f));
  assert(Near(part.age_sec / part.lifetime_sec, 0.50f, 1e-3f));

  // Positive (Dust1 3.0 s plume): age_u=0.75 -> age_sec=2.25 s (NOT raw 0.75 s -> u=0.25!).
  uint8_t dust[64];
  std::memcpy(dust, p64, sizeof(dust));
  WriteBeU16(dust + 36u, 0x3A00u);  // age_u = 0.75f
  WriteBeU16(dust + 40u, 0x4200u);  // lifetime_sec = 3.0f
  assert(DecodeFh2Particle(dust, part));
  assert(Near(part.age_sec, 2.25f, 1e-3f));
  assert(Near(part.age_sec / part.lifetime_sec, 0.75f, 1e-3f));

  // Positive (Frame-0 newly spawned particle): age_u=0.0 -> age_sec=0.0 s accepted!
  uint8_t f0[64];
  std::memcpy(f0, p64, sizeof(f0));
  WriteBeU16(f0 + 36u, 0x0000u);  // age_u = 0.0f
  assert(DecodeFh2Particle(f0, part));
  assert(Near(part.age_sec, 0.0f));

  // NC-L5-5b: Expired (p[60]=2 bit 0 cleared by sub_823F72B8), uninit (0), age_u>=1.0,
  // zero lifetime, negative age_u, oversized, or NaN MUST fail!
  uint8_t bad[64];
  std::memcpy(bad, p64, sizeof(bad));
  bad[60] = 2u;  // expired: sub_823F72B8 cleared bit 0, leaving bit 1 set
  assert(!DecodeFh2Particle(bad, part));

  std::memcpy(bad, p64, sizeof(bad));
  bad[60] = 0u;  // uninitialized
  assert(!DecodeFh2Particle(bad, part));

  std::memcpy(bad, p64, sizeof(bad));
  WriteBeU16(bad + 36u, 0x3C00u);  // age_u = 1.0f (expired boundary)
  assert(!DecodeFh2Particle(bad, part));

  std::memcpy(bad, p64, sizeof(bad));
  WriteBeU16(bad + 36u, 0x3E00u);  // age_u = 1.5f (> 1.0)
  assert(!DecodeFh2Particle(bad, part));

  std::memcpy(bad, p64, sizeof(bad));
  WriteBeU16(bad + 40u, 0x0000u);  // lifetime = 0
  assert(!DecodeFh2Particle(bad, part));

  std::memcpy(bad, p64, sizeof(bad));
  WriteBeU16(bad + 36u, 0xBC00u);  // negative age_u = -1.0f
  assert(!DecodeFh2Particle(bad, part));

  std::memcpy(bad, p64, sizeof(bad));
  WriteBeU16(bad + 32u, 0x6200u);  // size_x = 768.0f (> 500)
  assert(!DecodeFh2Particle(bad, part));

  std::memcpy(bad, p64, sizeof(bad));
  WriteBeU16(bad + 16u, 0x7E00u);  // NaN f16 velocity
  assert(!DecodeFh2Particle(bad, part));
}

void TestParticleLocalSpaceFrame0AndBackfireName() {
  // em + 544 != Identity local-space detection (matches sub_82E8FD70 / sub_82E922C8).
  const float m_ident[16] = {
      1.0f, 0.0f, 0.0f, 0.0f,  // row 0
      0.0f, 1.0f, 0.0f, 0.0f,  // row 1
      0.0f, 0.0f, 1.0f, 0.0f,  // row 2
      0.0f, 0.0f, 0.0f, 1.0f,  // row 3
  };
  assert(!IsFh2EmitterLocalSpaceMat4(m_ident));

  // Positive: Backfire0..21 writes car world matrix to em+544 while leaving em+536 == 0.
  const float m_car[16] = {
      0.866025f, 0.0f, 0.5f, 0.0f,      // row 0
      0.0f,      1.0f, 0.0f, 0.0f,      // row 1
      -0.5f,     0.0f, 0.866025f, 0.0f, // row 2
      -4152.0f,  21.5f, -1740.0f, 1.0f, // row 3 (car world translation)
  };
  assert(IsFh2EmitterLocalSpaceMat4(m_car));

  // Negative control: corrupt NaN world_mat rejected cleanly.
  float m_nan[16];
  std::memcpy(m_nan, m_car, sizeof(m_nan));
  m_nan[12] = std::numeric_limits<float>::quiet_NaN();
  assert(!IsFh2EmitterLocalSpaceMat4(m_nan));
  assert(!IsFh2EmitterLocalSpaceMat4(nullptr));

  // Frame-0 Backfire burst probe gate: rb_count > 0 probed even when em+104 (visible_count) == 0!
  assert(ShouldProbeFh2ParticleEmitter(0x41000000u, 0x42000000u, 64u, 4u));
  // Negative controls: invalid def/data pointers, zero count, or bogus cap rejected.
  assert(!ShouldProbeFh2ParticleEmitter(0u, 0x42000000u, 64u, 4u));
  assert(!ShouldProbeFh2ParticleEmitter(0x41000000u, 0x1000u, 64u, 4u));
  assert(!ShouldProbeFh2ParticleEmitter(0x41000000u, 0x42000000u, 0u, 4u));
  assert(!ShouldProbeFh2ParticleEmitter(0x41000000u, 0x42000000u, 4097u, 4u));
  assert(!ShouldProbeFh2ParticleEmitter(0x41000000u, 0x42000000u, 64u, 0u));

  // Backfire0..21 normalization (sub_82E95778) without corrupting other numbered XML names!
  char norm[48]{};
  assert(NormalizeFh2ParticleEffectName("Backfire0", norm, sizeof(norm)));
  assert(std::strcmp(norm, "Backfire") == 0);
  assert(NormalizeFh2ParticleEffectName("Backfire21", norm, sizeof(norm)));
  assert(std::strcmp(norm, "Backfire") == 0);
  assert(NormalizeFh2ParticleEffectName("backfire7", norm, sizeof(norm)));
  assert(std::strcmp(norm, "Backfire") == 0);
  assert(NormalizeFh2ParticleEffectName("Backfire", norm, sizeof(norm)));
  assert(std::strcmp(norm, "Backfire") == 0);

  // Negative controls: distinct numbered retail XMLs MUST stay verbatim!
  const char* const kPreserve[] = {
      "Dust1", "SmokeRim0", "Sparks1", "Glass1", "AMB_Ground_Flare_1", "BackfireTest",
  };
  for (const char* name : kPreserve) {
    assert(NormalizeFh2ParticleEffectName(name, norm, sizeof(norm)));
    assert(std::strcmp(norm, name) == 0);
  }
  assert(!NormalizeFh2ParticleEffectName("", norm, sizeof(norm)));
  assert(!NormalizeFh2ParticleEffectName("Backfire0", nullptr, sizeof(norm)));
  assert(!NormalizeFh2ParticleEffectName("Backfire0", norm, 0u));
}

void TestCheckpointTrackerLayoutAndGateDecode() {
  // Verified TU2 CCheckpointTracker offsets (+116 indicator_mode, NOT FH1 +100) and particle cap.
  static_assert(Fh2CheckpointLayout::kTrackerMinReadSize >= 140u);
  static_assert(Fh2CheckpointLayout::kTrackerVisualsActiveOfs == 112u);
  static_assert(Fh2CheckpointLayout::kTrackerIndicatorModeOfs == 116u);
  static_assert(Fh2CheckpointLayout::kTrackerIndicatorModeOfs != 100u);
  static_assert(Fh2CheckpointLayout::kTrackerAnimHandleOfs == 124u);
  static_assert(Fh2CheckpointLayout::kGateStride == 144u);
  static_assert(Fh2VfxL5Layout::kMaxParticleEmitters == 128u);
  static_assert(Fh2VfxL5Layout::kMaxParticles == 2400u);

  // Build synthetic TU2 tracker buffer where FH1 +100 is 0 while TU2 +116 is 2 (dual beacons).
  uint8_t tracker[Fh2CheckpointLayout::kTrackerMinReadSize] = {};
  WriteBeU32(tracker + 100u, 0u);  // FH1 offset would wrongly clamp indicator_mode to 1!
  tracker[Fh2CheckpointLayout::kTrackerVisualsActiveOfs] = 1u;
  WriteBeU32(tracker + Fh2CheckpointLayout::kTrackerIndicatorModeOfs, 2u);
  WriteBeU32(tracker + Fh2CheckpointLayout::kTrackerAnimHandleOfs, 0x41800000u);
  const uint32_t tu2_mode = Fh2ReadBeU32(tracker + Fh2CheckpointLayout::kTrackerIndicatorModeOfs);
  const uint32_t stale_fh1_mode = Fh2ReadBeU32(tracker + 100u);
  assert(tu2_mode == 2u && stale_fh1_mode == 0u);

  uint8_t gate[Fh2CheckpointLayout::kGateStride] = {};
  WriteBeF32(gate + 0u, -1200.0f);
  WriteBeF32(gate + 4u, 32.0f);
  WriteBeF32(gate + 8u, 450.0f);
  WriteBeF32(gate + 16u, -1210.0f);
  WriteBeF32(gate + 24u, 450.0f);
  WriteBeF32(gate + 32u, -1190.0f);
  WriteBeF32(gate + 40u, 450.0f);
  WriteBeF32(gate + 48u, -1211.0f);
  WriteBeF32(gate + 52u, 32.5f);
  WriteBeF32(gate + 56u, 451.0f);
  WriteBeF32(gate + 64u, -1189.0f);
  WriteBeF32(gate + 68u, 32.5f);
  WriteBeF32(gate + 72u, 449.0f);

  // Positive: dual-beacon active checkpoint using TU2 +116 mode.
  ShiftCheckpointState cp{};
  assert(DecodeFh2CheckpointGate(gate, tu2_mode, true, false, cp));
  assert(cp.is_active == 1u && cp.is_finish == 0u && cp.indicator_count == 2u);
  assert(Near(cp.center[0], -1200.0f) && Near(cp.width_m, 20.0f));
  assert(Near(cp.indicator_a[0], -1211.0f) && Near(cp.indicator_b[0], -1189.0f));
  assert(Near(cp.accent_rgb[0], 1.0f) && Near(cp.accent_rgb[1], 0.62f));

  // Positive: finish gate always emits 2 red beacons even if raw_ind_mode == 1.
  ShiftCheckpointState fin{};
  assert(DecodeFh2CheckpointGate(gate, 1u, true, true, fin));
  assert(fin.is_finish == 1u && fin.indicator_count == 2u && Near(fin.accent_rgb[0], 0.95f));

  // Positive: zeroed indicator_a/b falls back to left/right gate posts.
  uint8_t zero_ind[Fh2CheckpointLayout::kGateStride];
  std::memcpy(zero_ind, gate, sizeof(zero_ind));
  std::memset(zero_ind + 48u, 0, 32u);
  ShiftCheckpointState fb{};
  assert(DecodeFh2CheckpointGate(zero_ind, 2u, true, false, fb));
  assert(Near(fb.indicator_a[0], -1210.0f) && Near(fb.indicator_b[0], -1190.0f));

  // Negative control: stale FH1 +100 mode (0) wrongly drops indicator_count from 2 to 1.
  ShiftCheckpointState bad_mode{};
  assert(DecodeFh2CheckpointGate(gate, stale_fh1_mode, true, false, bad_mode));
  assert(bad_mode.indicator_count == 1u && bad_mode.indicator_count != cp.indicator_count);

  // Negative control: null or NaN center/posts MUST fail loudly.
  assert(!DecodeFh2CheckpointGate(nullptr, 2u, true, false, cp));
  uint8_t nan_gate[Fh2CheckpointLayout::kGateStride];
  std::memcpy(nan_gate, gate, sizeof(nan_gate));
  WriteBeF32(nan_gate + 0u, std::numeric_limits<float>::quiet_NaN());
  assert(!DecodeFh2CheckpointGate(nan_gate, 2u, true, false, cp));
}

}  // namespace

int main() {
  TestPreTeleportPrimeSpawnGateAndAbort();
  TestCrowdVisibilityAndDecoding();
  TestAnimPgeoAndAirDisplayShowcase();
  TestSkidmarksRingAndDecoding();
  TestParticlesVtableAndDecoding();
  TestParticleLocalSpaceFrame0AndBackfireName();
  TestCheckpointTrackerLayoutAndGateDecode();
  return 0;
}
