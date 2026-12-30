#pragma once

#include <shift/forzatech_render_api.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string_view>

namespace lavender_shift::native_renderer::forzatech_bridge {

// Verified Xbox 360 Forza Horizon 2 TU2 (4D530AA4) dynamic world actor & VFX layouts.
// Every address and offset below is traced directly from TU2 PPC codegen (lavender_shift_recomp).
struct Fh2VfxL5Layout {
  // CSceneManager -> view list -> CTrackPresentation (scene_ctx)
  // Verified in sub_82EF40C0, sub_82EF5F98, sub_82EF2168, sub_82EE9D08, sub_82FAC280.
  static constexpr uint32_t kSceneManagerGlobal = 0x83422218u;  // game.object (0x83422224) - 12
  static constexpr uint32_t kSceneMgrViewHeadOfs = 416u;
  static constexpr uint32_t kViewNodeNextOfs = 0u;
  static constexpr uint32_t kViewNodeSceneCtxOfs = 16u;
  // CTrackPresentation +2956/+2960 (static .pgeo tile vector, 20 B stride; +80 vs FH1 2876/2880)
  static constexpr uint32_t kSceneCtxPgeoTilesBeginOfs = 2956u;
  static constexpr uint32_t kSceneCtxPgeoTilesEndOfs = 2960u;
  static constexpr uint32_t kSceneCtxPgeoTileStride = 20u;
  // CTrackPresentation +2996 (dynamic animated-object handle std::list sentinel; +80 vs FH1 2916)
  static constexpr uint32_t kSceneCtxDynAnimHeadOfs = 2996u;
  static constexpr uint32_t kSceneCtxMinReadSize = 3016u;

  // OEGP header & CProceduralModels kind-3/4/5 (sub_82F95758, sub_82F95518, sub_82FA4270, sub_82FAA2D8)
  static constexpr uint32_t kPgeoHdrOfs = 4u;
  static constexpr uint32_t kPgeoDepsOfs = 28u;
  static constexpr uint32_t kPgeoStateOfs = 48u;
  static constexpr uint32_t kPgeoEnabledOfs = 52u;
  static constexpr uint32_t kPgeoVisibleOfs = 53u;
  static constexpr uint32_t kPgeoHiddenOfs = 55u;
  static constexpr uint32_t kPgeoForceHiddenOfs = 56u;
  static constexpr uint32_t kPgeoActiveOfs = 64u;
  static constexpr uint32_t kPgeoRefCountOfs = 108u;
  static constexpr uint32_t kPgeoRouteVisibleOfs = 112u;
  static constexpr uint32_t kCrowdDataOfs = 124u;
  static constexpr uint32_t kCrowdRtArrOfs = 148u;
  static constexpr uint32_t kCrowdWalkersOfs = 152u;
  static constexpr uint32_t kKind5InstTblOfs = 132u;
  static constexpr uint32_t kKind5RtArrOfs = 136u;
  static constexpr uint32_t kKind5RtArrStride = 80u;
  static constexpr uint32_t kKind5RtArr2Ofs = 140u;
  static constexpr uint32_t kKind5RtArr2Stride = 336u;
  static constexpr uint32_t kKind4RtObjOfs = 144u;
  static constexpr uint32_t kOegpMagicBe = 0x4F454750u;
  static constexpr uint32_t kOegpMagicSwapped = 0x5047454Fu;
  static constexpr uint32_t kOegpKindOfs = 48u;
  static constexpr uint32_t kOegpNameFieldOfs = 0x3Cu;
  static constexpr uint32_t kOegpRouteTaggedOfs = 88u;

  // CSkidMarks static global (sub_823FB970 / sub_82626570 / sub_826256D8 / sub_82625A40)
  // Shifted -928 B vs FH1 TU4 (0x833D5D50 -> 0x8342D760).
  static constexpr uint32_t kSkidMarksGlobal = 0x8342D760u;
  static constexpr uint32_t kSkidVbPtrOfs = 10264u;      // 9000 verts x 28 B
  static constexpr uint32_t kSkidIbPtrOfs = 10284u;      // 16000 uint16 indices (D3DPT_QUADLIST)
  static constexpr uint32_t kSkidUsedQuadsOfs = 74328u;  // 65536 + 8792 (active list count)
  static constexpr uint32_t kSkidIbReadOfs = 86556u;     // 65536 + 21020
  static constexpr uint32_t kSkidIbWriteOfs = 86560u;    // 65536 + 21024
  static constexpr uint32_t kSkidMinReadSize = 86564u;
  static constexpr uint32_t kSkidMaxVbVerts = 9000u;
  static constexpr uint32_t kSkidMaxIbIndices = 16000u;
  static constexpr uint32_t kSkidVbStride = 28u;

  // CParticleManagerComponent -> embedded CParticleSystemManagerNew
  // Verified in sub_82F77000, sub_82F76C00, sub_82F76AD8, sub_82F76958, sub_82F768E8, sub_82E97368,
  // sub_82E8C0F0 (608 B CParticleEmitter ctor), sub_82E8ED98 (spawn), sub_823F72B8 (tick),
  // sub_82E8FD70 (cull/sort), sub_82E922C8 (render), sub_82E95778 (Backfire0..21 clone).
  static constexpr uint32_t kParticleCompSize = 8848u;
  static constexpr uint32_t kParticleCompVtableDerived = 0x82001C8Cu;
  static constexpr uint32_t kParticleCompVtableBase = 0x82252334u;
  static constexpr uint32_t kParticleUpdateJobHookAddr = 0x82E97368u;
  static constexpr uint32_t kParticleCtorReadyHookAddr = 0x82F76C50u;
  static constexpr uint32_t kParticleDtorHookAddr = 0x82F768E8u;
  static constexpr uint32_t kParticleMgrEmbeddedOfs = 16u;
  static constexpr uint32_t kParticleEmitterMapHeadOfs = 8036u;
  static constexpr uint32_t kParticleEmitterDefOfs = 36u;
  static constexpr uint32_t kParticleEmitterDataOfs = 40u;
  static constexpr uint32_t kParticleEmitterHeadOfs = 48u;
  static constexpr uint32_t kParticleEmitterCapOfs = 52u;
  static constexpr uint32_t kParticleEmitterCountOfs = 56u;
  // Post-cull visible count written by sub_82E8FD70 (may be 0 on Frame-0 Backfire bursts).
  static constexpr uint32_t kParticleEmitterActiveOfs = 104u;
  static constexpr uint32_t kParticleEmitterNameOfs = 180u;
  static constexpr uint32_t kParticleEmitterSpinAxisTypeOfs = 216u;
  // em + 536 stays 0 on Backfire0..21; sub_82E8FD70 / sub_82E922C8 test em + 544 != Identity.
  static constexpr uint32_t kParticleEmitterLocalSpaceOfs = 536u;
  static constexpr uint32_t kParticleEmitterWorldMatOfs = 544u;
  static constexpr uint32_t kParticleStride = 64u;
  // Snapshot budgets matching FH1 so Anthem's 22 Backfires + 21 Balloons + tire/dust + 4-5
  // emitters per active checkpoint flare never truncate during RB-tree traversal.
  static constexpr uint32_t kMaxParticleEmitters = 128u;
  static constexpr uint32_t kMaxParticles = 2400u;

  // LoadGame singleton (verified TU2: [loader + 0] == 24 when save load is finished).
  static constexpr uint32_t kLoadGameSingleton = 0x8342BA58u;
  static constexpr uint32_t kLoadGameReadyState = 24u;
};

// Verified Xbox 360 FH2 TU2 CCheckpointTracker & SCheckpoint layouts.
// Traced in sub_8253E048, sub_8250CCC8, sub_825149A8, sub_82529188, sub_825291F0, sub_8251E338,
// sub_8251E3C8, and sub_8252E828.
// Note: FH2 tracker shifts +16 B after +100 compared to FH1 TU4:
//   FH1 TU4: +100 = indicator_mode, +108 = CAnimatedObjectHandle*
//   FH2 TU2: +112 = u8 visuals_active, +116 = u32 indicator_mode (1 or 2), +124 = CAnimatedObjectHandle*
struct Fh2CheckpointLayout {
  static constexpr uint32_t kCarCheckpointTrackerOfs = 11744u;
  static constexpr uint32_t kTrackerMinReadSize = 140u;
  static constexpr uint32_t kTrackerCarPtrOfs = 16u;
  static constexpr uint32_t kTrackerGatesBeginOfs = 20u;
  static constexpr uint32_t kTrackerGatesEndOfs = 24u;
  static constexpr uint32_t kTrackerNextGateOfs = 36u;
  static constexpr uint32_t kTrackerVisualsActiveOfs = 112u;
  static constexpr uint32_t kTrackerIndicatorModeOfs = 116u;
  static constexpr uint32_t kTrackerAnimHandleOfs = 124u;
  static constexpr uint32_t kGateStride = 144u;
  static constexpr uint32_t kGateCenterOfs = 0u;
  static constexpr uint32_t kGateLeftOfs = 16u;
  static constexpr uint32_t kGateRightOfs = 32u;
  static constexpr uint32_t kGateIndicatorAOfs = 48u;
  static constexpr uint32_t kGateIndicatorBOfs = 64u;
  static constexpr uint32_t kGateProgressOfs = 80u;
};

inline uint16_t Fh2ReadBeU16(const uint8_t* p) {
  return uint16_t((uint16_t(p[0]) << 8u) | uint16_t(p[1]));
}

inline uint32_t Fh2ReadBeU32(const uint8_t* p) {
  return (uint32_t(p[0]) << 24u) | (uint32_t(p[1]) << 16u) | (uint32_t(p[2]) << 8u) |
         uint32_t(p[3]);
}

inline float Fh2ReadBeF32(const uint8_t* p) {
  const uint32_t u = Fh2ReadBeU32(p);
  float f = 0.0f;
  std::memcpy(&f, &u, sizeof(f));
  return f;
}

inline float Fh2HalfToFloat(uint16_t h) {
  const uint32_t sign = uint32_t(h & 0x8000u) << 16u;
  const uint32_t exp = (h >> 10u) & 0x1Fu;
  const uint32_t mant = h & 0x03FFu;
  uint32_t bits = 0u;
  if (exp == 0u) {
    bits = sign;
  } else if (exp == 31u) {
    bits = sign | 0x7F800000u | (mant << 13u);
  } else {
    bits = sign | ((exp + 112u) << 23u) | (mant << 13u);
  }
  float f = 0.0f;
  std::memcpy(&f, &bits, sizeof(f));
  return f;
}

// Pre-teleport prime_spawn gate: NEVER prime Anthem chunks before LoadGame == 24 (load_ready)
// because FH2 places the player car at default spawn (5637,-5912) before save teleport!
inline bool ShouldStartFh2SpawnPrime(bool load_game_ready, double fx, double fz) {
  if (!load_game_ready) return false;
  if (!std::isfinite(fx) || !std::isfinite(fz)) return false;
  return std::hypot(fx, fz) > 2.0;
}

// Abort an in-flight prime_spawn thread immediately if live player focus teleports > 150 m away.
inline bool ShouldAbortFh2InFlightPrime(bool prime_running, bool has_priming_focus,
                                        double priming_x, double priming_z, double live_x,
                                        double live_z) {
  if (!prime_running || !has_priming_focus) return false;
  if (!std::isfinite(priming_x) || !std::isfinite(priming_z) || !std::isfinite(live_x) ||
      !std::isfinite(live_z)) {
    return false;
  }
  return std::hypot(live_x - priming_x, live_z - priming_z) > 150.0;
}

// Exact TU2 kind-3 crowd tile visibility predicate (zero fabricated/hidden crowds).
inline bool IsFh2CrowdTileVisible(uint32_t state, uint8_t active, uint32_t ref_count,
                                  uint8_t visible, uint8_t enabled, uint8_t hidden,
                                  uint8_t force_hidden, uint32_t route_tagged,
                                  uint8_t route_visible) {
  if (state != 1u || active == 0u) return false;
  if (ref_count == 0u && visible == 0u) return false;
  if (enabled == 0u) return false;
  if (hidden != 0u || force_hidden != 0u) return false;
  if (route_tagged != 0u && route_visible == 0u) return false;
  return true;
}

// Decode a single 12-byte quantized FH2 TU2 crowd spectator + 12-byte runtime entry.
inline bool DecodeFh2CrowdSpectator(const float bmin[3], const float bmax[3],
                                    const uint8_t rec12[12], const uint8_t rt12[12], double focus_x,
                                    double focus_z, bool show_extra_crowds, double max_dist2,
                                    ShiftCrowdSpectatorState& out) {
  out = {};
  if (!rec12 || !rt12) return false;
  for (int i = 0; i < 3; ++i) {
    if (!std::isfinite(bmin[i]) || !std::isfinite(bmax[i])) return false;
  }
  if (rec12[8] != 0u && !show_extra_crowds) return false;
  const float sx = (bmax[0] - bmin[0]) * (1.0f / 65535.0f);
  const float sy = (bmax[1] - bmin[1]) * (1.0f / 65535.0f);
  const float sz = (bmax[2] - bmin[2]) * (1.0f / 65535.0f);
  const float px = bmin[0] + float(Fh2ReadBeU16(rec12 + 0u)) * sx;
  const float py = bmin[1] + float(Fh2ReadBeU16(rec12 + 2u)) * sy;
  const float pz = bmin[2] + float(Fh2ReadBeU16(rec12 + 4u)) * sz;
  if (!std::isfinite(px) || !std::isfinite(py) || !std::isfinite(pz)) return false;
  const double dx = double(px) - focus_x;
  const double dz = double(pz) - focus_z;
  if (dx * dx + dz * dz > max_dist2) return false;

  out.pos[0] = px;
  out.pos[1] = py;
  out.pos[2] = pz;
  out.yaw_rad = float(rec12[6]) * (6.28318530717958647692f / 255.0f);
  out.crowd_class = rec12[7];
  out.lm_rgb[0] = rec12[9];
  out.lm_rgb[1] = rec12[10];
  out.lm_rgb[2] = rec12[11];
  out.scale = 1.0f;
  const float sc = Fh2HalfToFloat(Fh2ReadBeU16(rt12 + 0u));
  if (std::isfinite(sc) && sc > 0.5f && sc < 1.6f) {
    out.scale = sc;
    out.flags |= SHIFT_CROWD_FLAG_HAS_SCALE;
  }
  out.model_seed = rt12[4];
  return true;
}

// Classify FH2 Air Display Team / Fighter Jet / Showcase .pgeo stems purely for kind metadata
// (ONLY ever invoked for real guest-authored CProceduralModels instances with nonzero rt_obj).
inline uint8_t ClassifyFh2AnimPgeoKind(std::string_view pgeo_name) {
  auto contains_ci = [&](std::string_view needle) -> bool {
    if (needle.empty() || pgeo_name.size() < needle.size()) return false;
    for (size_t i = 0u; i + needle.size() <= pgeo_name.size(); ++i) {
      bool ok = true;
      for (size_t j = 0u; j < needle.size(); ++j) {
        unsigned char a = static_cast<unsigned char>(pgeo_name[i + j]);
        unsigned char b = static_cast<unsigned char>(needle[j]);
        if (a >= 'A' && a <= 'Z') a = static_cast<unsigned char>(a - 'A' + 'a');
        if (b >= 'A' && b <= 'Z') b = static_cast<unsigned char>(b - 'A' + 'a');
        if (a != b) {
          ok = false;
          break;
        }
      }
      if (ok) return true;
    }
    return false;
  };
  if (contains_ci("heli") || contains_ci("chopper")) return 1u;
  if (contains_ci("biplane")) return 2u;
  if (contains_ci("jet") || contains_ci("fighter") || contains_ci("air_display") ||
      contains_ci("plane") || contains_ci("c130") || contains_ci("cargo")) {
    return 3u;
  }
  if (contains_ci("balloon")) return 4u;
  return 0u;
}

// Validate & build a ShiftAnimatedObjectState from a real guest runtime .pgeo transform.
// Rejects fabricated actors (guest_rt_obj == 0 or empty name), NaN matrices, hidden scale (<0.01),
// or corrupted translations loudly (returns false).
inline bool BuildFh2AnimObjectState(uint32_t guest_rt_obj, const float m_world[16],
                                    std::string_view pgeo_name, uint16_t mesh_group,
                                    float anim_time_s, bool is_skinned, uint32_t bone_offset,
                                    uint16_t bone_count, ShiftAnimatedObjectState& out) {
  out = {};
  if (guest_rt_obj < 0x10000u || pgeo_name.empty()) return false;
  if (is_skinned && bone_count == 0u) return false;
  for (int i = 0; i < 16; ++i) {
    if (!std::isfinite(m_world[i])) return false;
  }
  const float raw_rx[3] = {m_world[0], m_world[1], m_world[2]};
  const float raw_ry[3] = {m_world[4], m_world[5], m_world[6]};
  const float raw_rz[3] = {m_world[8], m_world[9], m_world[10]};
  const float sx = std::sqrt(raw_rx[0] * raw_rx[0] + raw_rx[1] * raw_rx[1] + raw_rx[2] * raw_rx[2]);
  const float sy = std::sqrt(raw_ry[0] * raw_ry[0] + raw_ry[1] * raw_ry[1] + raw_ry[2] * raw_ry[2]);
  const float sz = std::sqrt(raw_rz[0] * raw_rz[0] + raw_rz[1] * raw_rz[1] + raw_rz[2] * raw_rz[2]);
  const float max_s = std::max(sx, std::max(sy, sz));
  if (!std::isfinite(max_s) || max_s < 0.01f || max_s > 100.0f) return false;
  const double px = double(m_world[12]);
  const double py = double(m_world[13]);
  const double pz = double(m_world[14]);
  const double pos_len2 = px * px + py * py + pz * pz;
  if ((!is_skinned && pos_len2 < 1.0) || pos_len2 > 1.0e11) return false;

  out.kind = ClassifyFh2AnimPgeoKind(pgeo_name);
  out.flags = SHIFT_ANIM_OBJ_FLAG_MESH_GROUP | SHIFT_ANIM_OBJ_FLAG_EXACT_XFORM |
              SHIFT_ANIM_OBJ_FLAG_AFFINE_3X4 | (is_skinned ? SHIFT_ANIM_OBJ_FLAG_SKINNED : 0u);
  out.mesh_group = mesh_group;
  out.instance_id = (uint64_t(guest_rt_obj) << 16u) | uint64_t(mesh_group);
  if (is_skinned) {
    out.bone_offset = bone_offset;
    out.bone_count = bone_count;
  }
  out.scale = (sx + sy + sz) / 3.0f;
  out.anim_time_s = std::isfinite(anim_time_s) ? anim_time_s : 0.0f;
  const size_t copy_n = std::min(pgeo_name.size(), sizeof(out.pgeo_name) - 1u);
  std::memcpy(out.pgeo_name, pgeo_name.data(), copy_n);
  out.pgeo_name[copy_n] = '\0';
  out.pos[0] = px;
  out.pos[1] = py;
  out.pos[2] = pz;
  out.basis_3x3[0] = raw_rx[0];
  out.basis_3x3[1] = raw_rx[1];
  out.basis_3x3[2] = raw_rx[2];
  out.basis_3x3[3] = raw_ry[0];
  out.basis_3x3[4] = raw_ry[1];
  out.basis_3x3[5] = raw_ry[2];
  out.basis_3x3[6] = raw_rz[0];
  out.basis_3x3[7] = raw_rz[1];
  out.basis_3x3[8] = raw_rz[2];
  // Quaternion populated by caller via BasisRowsToQuat (or identity fallback here).
  out.quat[3] = 1.0f;
  return true;
}

// Validate TU2 CSkidMarks ring-buffer pointers & indices.
inline bool ValidateFh2SkidmarkRingHeader(uint32_t vb_ptr, uint32_t ib_ptr, uint32_t used_quads,
                                          uint32_t ib_read, uint32_t ib_write) {
  if (vb_ptr < 0x10000u || ib_ptr < 0x10000u) return false;
  if (used_quads == 0u || used_quads > Fh2VfxL5Layout::kSkidMaxIbIndices / 4u) return false;
  if (ib_read > Fh2VfxL5Layout::kSkidMaxIbIndices || ib_write > Fh2VfxL5Layout::kSkidMaxIbIndices) {
    return false;
  }
  if ((ib_read & 3u) != 0u || (ib_write & 3u) != 0u) return false;
  return true;
}

// Decode one guest TU2 CSkidMarks quad (4 big-endian 28-byte vertices: pos[3], u, v, tc_z, argb).
// Uses single-read IEEE-754 exponent bit-mask checks (zero per-vertex std::isfinite calls) and
// optionally returns vertex-0 (x_bits ^ z_bits) for fast float-bit XOR ring hashing.
inline bool DecodeFh2SkidQuad(const uint8_t* vb_host, const uint16_t vi[4],
                              ShiftSkidQuadState& out, uint32_t* out_pos0_xor_bits = nullptr) {
  if (!vb_host) return false;
  if (vi[0] >= Fh2VfxL5Layout::kSkidMaxVbVerts || vi[1] >= Fh2VfxL5Layout::kSkidMaxVbVerts ||
      vi[2] >= Fh2VfxL5Layout::kSkidMaxVbVerts || vi[3] >= Fh2VfxL5Layout::kSkidMaxVbVerts) {
    return false;
  }
  uint32_t px0_bits = 0u;
  uint32_t pz0_bits = 0u;
  for (int k = 0; k < 4; ++k) {
    const uint8_t* vp = vb_host + size_t(vi[k]) * Fh2VfxL5Layout::kSkidVbStride;
    const uint32_t bx = Fh2ReadBeU32(vp + 0u);
    const uint32_t by = Fh2ReadBeU32(vp + 4u);
    const uint32_t bz = Fh2ReadBeU32(vp + 8u);
    const uint32_t bu = Fh2ReadBeU32(vp + 12u);
    const uint32_t bv = Fh2ReadBeU32(vp + 16u);
    if (((bx & 0x7F800000u) == 0x7F800000u) || ((by & 0x7F800000u) == 0x7F800000u) ||
        ((bz & 0x7F800000u) == 0x7F800000u) || ((bu & 0x7F800000u) == 0x7F800000u) ||
        ((bv & 0x7F800000u) == 0x7F800000u)) {
      return false;
    }
    std::memcpy(&out.v[k].pos[0], &bx, 4u);
    std::memcpy(&out.v[k].pos[1], &by, 4u);
    std::memcpy(&out.v[k].pos[2], &bz, 4u);
    std::memcpy(&out.v[k].u, &bu, 4u);
    std::memcpy(&out.v[k].v, &bv, 4u);
    out.v[k].argb = Fh2ReadBeU32(vp + 24u);
    if (k == 0) {
      px0_bits = bx;
      pz0_bits = bz;
    }
  }
  if (out_pos0_xor_bits) *out_pos0_xor_bits = px0_bits ^ pz0_bits;
  return true;
}

inline bool IsFh2ParticleManagerVtable(uint32_t vt) {
  return vt == Fh2VfxL5Layout::kParticleCompVtableDerived ||
         vt == Fh2VfxL5Layout::kParticleCompVtableBase;
}

// Validate live observed CParticleSystemManagerNew* (comp + 16) against verified TU2 vtables.
// Rejects null/low/unaligned/stale pointers or FH1 vtables loudly.
inline bool ValidateFh2ObservedParticleMgr(uint32_t observed_pmgr, uint32_t cand_vt,
                                           uint32_t& out_comp) {
  out_comp = 0u;
  if (observed_pmgr < 0x10010u || (observed_pmgr & 3u) != 0u) return false;
  if (!IsFh2ParticleManagerVtable(cand_vt)) return false;
  out_comp = observed_pmgr - Fh2VfxL5Layout::kParticleMgrEmbeddedOfs;
  return true;
}

// Validate whether a CParticleEmitter ring buffer should be probed.
// Intentionally does NOT require em + 104 (post-cull visible count from sub_82E8FD70) to be
// nonzero so Frame-0 Backfire bursts (0.10 s lifetime) with rb_count > 0 are never skipped;
// per-slot liveness is enforced by DecodeFh2Particle via `(p64[60] & 1u) != 0u`.
inline bool ShouldProbeFh2ParticleEmitter(uint32_t def_ptr, uint32_t data_ptr, uint32_t rb_cap,
                                          uint32_t rb_count) {
  if (def_ptr < 0x10000u || data_ptr < 0x10000u) return false;
  if (rb_cap == 0u || rb_cap > 4096u || rb_count == 0u) return false;
  return true;
}

// TU2 CParticleEmitter::CullAndSort (sub_82E8FD70) and CStandardParticleRenderer::Render
// (sub_82E922C8) test `em + 544 != Identity` (NOT `em + 536`, which remains 0 on Backfire0..21).
inline bool IsFh2EmitterLocalSpaceMat4(const float m[16]) {
  if (!m) return false;
  bool is_identity = true;
  for (int i = 0; i < 16; ++i) {
    if (!std::isfinite(m[i])) return false;
    const float expected = (i == 0 || i == 5 || i == 10 || i == 15) ? 1.0f : 0.0f;
    if (std::fabs(m[i] - expected) > 1e-5f) {
      is_identity = false;
    }
  }
  return !is_identity;
}

// TU2 CParticleSystemManagerNew::InitTrack (sub_82E96030) clones "Backfire" 22 times via
// sub_82E95778 into "Backfire0".."Backfire21" (the sole numbered-clone pattern in TU2).
// Normalize ONLY case-insensitive "Backfire<digits>" -> "Backfire", preserving all distinct
// retail effect XML names ("Dust1", "SmokeRim0", "Sparks1", "Glass1", "AMB_Ground_Flare_1").
inline bool NormalizeFh2ParticleEffectName(std::string_view raw, char* out, size_t out_cap) {
  if (!out || out_cap == 0u) return false;
  out[0] = '\0';
  if (raw.empty()) return false;
  constexpr std::string_view kBackfire = "backfire";
  if (raw.size() > kBackfire.size()) {
    bool prefix_match = true;
    for (size_t i = 0u; i < kBackfire.size(); ++i) {
      unsigned char c = static_cast<unsigned char>(raw[i]);
      if (c >= 'A' && c <= 'Z') c = static_cast<unsigned char>(c - 'A' + 'a');
      if (c != static_cast<unsigned char>(kBackfire[i])) {
        prefix_match = false;
        break;
      }
    }
    if (prefix_match) {
      bool all_digits = true;
      for (size_t i = kBackfire.size(); i < raw.size(); ++i) {
        if (raw[i] < '0' || raw[i] > '9') {
          all_digits = false;
          break;
        }
      }
      if (all_digits) {
        constexpr std::string_view kCanonical = "Backfire";
        const size_t n = std::min(kCanonical.size(), out_cap - 1u);
        std::memcpy(out, kCanonical.data(), n);
        out[n] = '\0';
        return true;
      }
    }
  }
  const size_t n = std::min(raw.size(), out_cap - 1u);
  std::memcpy(out, raw.data(), n);
  out[n] = '\0';
  return true;
}

// Decode a single 64-byte TU2 CParticle ring slot (sub_82E8ED98 / sub_823F72B8 / sub_82E8FD70).
// - p64[60] bit 0 is cleared by sub_823F72B8 on expiry (`age_u >= 1.0`) and tested by sub_82E8FD70.
// - p64 + 36 stores normalized `age_u` in [0.0, 1.0), NOT seconds; convert `age_sec = age_u * life`
//   for ABI v25 so `age_sec / lifetime_sec == age_u`.
// - p64 + 32/+34 store raw half-extent radius in meters (shift-engine applies uniform 2.0x width).
inline bool DecodeFh2Particle(const uint8_t p64[64], ShiftParticleState& out) {
  out = {};
  if (!p64) return false;
  if ((p64[60] & 1u) == 0u) return false;
  out.pos[0] = Fh2ReadBeF32(p64 + 0u);
  out.pos[1] = Fh2ReadBeF32(p64 + 4u);
  out.pos[2] = Fh2ReadBeF32(p64 + 8u);
  out.vel[0] = Fh2HalfToFloat(Fh2ReadBeU16(p64 + 16u));
  out.vel[1] = Fh2HalfToFloat(Fh2ReadBeU16(p64 + 18u));
  out.vel[2] = Fh2HalfToFloat(Fh2ReadBeU16(p64 + 20u));
  out.size_x = Fh2HalfToFloat(Fh2ReadBeU16(p64 + 32u));
  out.size_y = Fh2HalfToFloat(Fh2ReadBeU16(p64 + 34u));
  const float age_u = Fh2HalfToFloat(Fh2ReadBeU16(p64 + 36u));
  out.rand_seed = Fh2HalfToFloat(Fh2ReadBeU16(p64 + 38u));
  out.lifetime_sec = Fh2HalfToFloat(Fh2ReadBeU16(p64 + 40u));
  out.rotation_rad = Fh2HalfToFloat(Fh2ReadBeU16(p64 + 54u));
  if (!std::isfinite(out.pos[0]) || !std::isfinite(out.pos[1]) || !std::isfinite(out.pos[2]) ||
      !std::isfinite(out.vel[0]) || !std::isfinite(out.vel[1]) || !std::isfinite(out.vel[2]) ||
      !std::isfinite(out.size_x) || !std::isfinite(out.size_y) || !std::isfinite(age_u) ||
      !std::isfinite(out.lifetime_sec) || !std::isfinite(out.rotation_rad)) {
    return false;
  }
  if (out.lifetime_sec <= 1e-4f || age_u < 0.0f || age_u >= 1.0f) return false;
  if (std::fabs(out.size_x) > 500.0f || std::fabs(out.size_y) > 500.0f) return false;
  out.age_sec = age_u * out.lifetime_sec;
  return true;
}

// Decode a single 144-byte big-endian FH2 TU2 SCheckpoint record using tracker+116 indicator_mode.
inline bool DecodeFh2CheckpointGate(const uint8_t gate144[144], uint32_t raw_ind_mode,
                                    bool is_active, bool is_finish, ShiftCheckpointState& out) {
  out = {};
  if (!gate144) return false;
  const float cx = Fh2ReadBeF32(gate144 + Fh2CheckpointLayout::kGateCenterOfs + 0u);
  const float cy = Fh2ReadBeF32(gate144 + Fh2CheckpointLayout::kGateCenterOfs + 4u);
  const float cz = Fh2ReadBeF32(gate144 + Fh2CheckpointLayout::kGateCenterOfs + 8u);
  const float lx = Fh2ReadBeF32(gate144 + Fh2CheckpointLayout::kGateLeftOfs + 0u);
  const float lz = Fh2ReadBeF32(gate144 + Fh2CheckpointLayout::kGateLeftOfs + 8u);
  const float rx = Fh2ReadBeF32(gate144 + Fh2CheckpointLayout::kGateRightOfs + 0u);
  const float rz = Fh2ReadBeF32(gate144 + Fh2CheckpointLayout::kGateRightOfs + 8u);
  const float iax = Fh2ReadBeF32(gate144 + Fh2CheckpointLayout::kGateIndicatorAOfs + 0u);
  const float iay = Fh2ReadBeF32(gate144 + Fh2CheckpointLayout::kGateIndicatorAOfs + 4u);
  const float iaz = Fh2ReadBeF32(gate144 + Fh2CheckpointLayout::kGateIndicatorAOfs + 8u);
  const float ibx = Fh2ReadBeF32(gate144 + Fh2CheckpointLayout::kGateIndicatorBOfs + 0u);
  const float iby = Fh2ReadBeF32(gate144 + Fh2CheckpointLayout::kGateIndicatorBOfs + 4u);
  const float ibz = Fh2ReadBeF32(gate144 + Fh2CheckpointLayout::kGateIndicatorBOfs + 8u);
  if (!std::isfinite(cx) || !std::isfinite(cy) || !std::isfinite(cz)) return false;
  if (!std::isfinite(lx) || !std::isfinite(lz) || !std::isfinite(rx) || !std::isfinite(rz)) {
    return false;
  }
  const float dx = rx - lx;
  const float dz = rz - lz;
  const uint32_t ind_mode = std::clamp(raw_ind_mode, 1u, 2u);
  out.center[0] = cx;
  out.center[1] = cy;
  out.center[2] = cz;
  out.heading_rad = std::atan2(dx, -dz);
  out.width_m = std::clamp(std::sqrt(dx * dx + dz * dz), 6.0f, 40.0f);
  out.is_active = is_active ? 1u : 0u;
  out.is_finish = is_finish ? 1u : 0u;
  out.indicator_count = (is_finish || ind_mode >= 2u) ? 2u : 1u;
  const bool valid_a = std::isfinite(iax) && std::isfinite(iay) && std::isfinite(iaz) &&
                       (std::fabs(iax) > 0.01f || std::fabs(iaz) > 0.01f);
  const bool valid_b = std::isfinite(ibx) && std::isfinite(iby) && std::isfinite(ibz) &&
                       (std::fabs(ibx) > 0.01f || std::fabs(ibz) > 0.01f);
  out.indicator_a[0] = valid_a ? iax : lx;
  out.indicator_a[1] = valid_a ? iay : cy;
  out.indicator_a[2] = valid_a ? iaz : lz;
  out.indicator_b[0] = valid_b ? ibx : rx;
  out.indicator_b[1] = valid_b ? iby : cy;
  out.indicator_b[2] = valid_b ? ibz : rz;
  if (is_finish) {
    out.accent_rgb[0] = 0.95f;
    out.accent_rgb[1] = 0.18f;
    out.accent_rgb[2] = 0.15f;
  } else {
    out.accent_rgb[0] = 1.0f;
    out.accent_rgb[1] = 0.62f;
    out.accent_rgb[2] = 0.08f;
  }
  return true;
}

}  // namespace lavender_shift::native_renderer::forzatech_bridge
