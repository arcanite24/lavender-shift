#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

#include <shift/forzatech_render_hud_types.h>

namespace lavender_shift::native_renderer::forzatech_bridge {

// Verified Xbox 360 Forza Horizon 2 TU2 (4D530AA4) CPVSManager / CTrackPresentation /
// Route-Tag Filter / CWorldCollObjMan / CRaceLineRenderer layout.
// Every address & offset is verified against lavender_shift_recomp.*.cpp:
//   - sub_82DB9810 (g_pvs_manager = 0x83598610)
//   - sub_82EE36B8 / sub_82EE4CE0 / sub_82EE4DF0 (CTrackPresentation +55384, +2636/+2640, +55436)
//   - sub_82F0D1E8 / sub_82F09618 (route-tag filter scene+3088, 9461-slot OID table, +41036 back-ptr)
//   - sub_82B25848 / sub_82B25238 / sub_82B26768 (phys_root 0x83445714 -> +72 CWorldCollObjMan)
//   - sub_825F3C48 / sub_82616D50 / sub_8261AF70 / sub_8261D390 (CRaceLineRenderer 0x8342BF68)
struct Fh2WorldOidsLayout {
  // CPVSManager & CTrackPresentation (shifted +80 B vs FH1 55304 / 2556 / 3008 / 44044;
  // TU2 stores CTrackRenderModelInstance* array as ForzaTech Array<T>{data, count, cap}
  // at +2636/+2640/+2644, verified in recomp.36.cpp:108872-108900)
  static constexpr uint32_t kPvsManagerGlobal = 0x83598610u;
  static constexpr uint32_t kPvsManagerOfsInScene = 55384u;
  static constexpr uint32_t kSceneInstArrayData = 2636u;
  static constexpr uint32_t kSceneInstArrayCount = 2640u;
  static constexpr uint32_t kSceneLoadedZonesBegin = 2648u;
  static constexpr uint32_t kSceneLoadedZonesEnd = 2652u;
  static constexpr uint32_t kSceneRouteTagFilterOfs = 3088u;
  static constexpr uint32_t kRouteTagOidTableOfs = 36u;
  static constexpr uint32_t kRouteTagOidSlots = 9461u;       // FH1 was 10240
  static constexpr uint32_t kRouteTagOidCountOfs = 37880u;
  static constexpr uint32_t kRouteTagPvsBackPtrOfs = 41036u; // scene + 3088 + 41036 == scene + 44124
  static constexpr uint32_t kScenePvsBackPtrOfs = 44124u;
  static constexpr uint32_t kRouteTagSentinelGlobal = 0x833F5E6Cu;

  static constexpr uint32_t kPvsOidRecordsOfs = 52u;         // scene + 55436
  static constexpr uint32_t kPvsOidRecordStride = 28u;
  static constexpr uint32_t kPvsOidZoneRefcountOfs = 18u;    // s16 zone_refcount
  static constexpr uint32_t kPvsVisibleOidArrayOfs = 84u;    // scene + 55468
  static constexpr uint32_t kPvsVisibleOidCountOfs = 88u;    // u16, scene + 55472
  static constexpr uint32_t kRenderInstFlagsOfs = 8u;        // [inst + 8] bit 0 = hidden
  static constexpr uint32_t kMaxOids = 131072u;

  // CWorldCollObjMan (384-slot Havok smashable pool)
  static constexpr uint32_t kPhysRootGlobal = 0x83445714u;
  static constexpr uint32_t kCollObjManOfsInPhysRoot = 72u;
  static constexpr uint32_t kCollObjManMinSize = 49344u;
  static constexpr uint32_t kCollObjSlotsOfs = 32u;
  static constexpr uint32_t kCollObjStride = 128u;
  static constexpr uint32_t kCollObjMaxSlots = 384u;
  static constexpr uint32_t kCollObjActiveMaskOfs = 49184u;  // u32[12]
  static constexpr uint32_t kCollObjActiveCountOfs = 49232u;
  static constexpr uint32_t kCollObjDefsPtrOfs = 49304u;

  // CWorldCollObj (128 B)
  static constexpr uint32_t kCollObjRenderInstOfs = 4u;
  static constexpr uint32_t kCollObjBasisXOfs = 32u;
  static constexpr uint32_t kCollObjBasisYOfs = 48u;
  static constexpr uint32_t kCollObjBasisZOfs = 64u;
  static constexpr uint32_t kCollObjPosOfs = 80u;
  static constexpr uint32_t kCollObjSelfWorldOidOfs = 104u;
  static constexpr uint32_t kCollObjParentWorldOidOfs = 108u;
  static constexpr uint32_t kCollObjFlagsOfs = 120u;         // bit 1 (0x02) = PENDING_DESTROY
  static constexpr uint32_t kCollObjRenderSlotIdxOfs = 121u;
  static constexpr uint32_t kCollObjDefIdOfs = 122u;         // u16 global_index, u16 child_index

  // CRaceLineRenderer (60 B, std::vector<SRaceLineNode> 80 B stride)
  static constexpr uint32_t kRaceLineGlobal = 0x8342BF68u;
  static constexpr uint32_t kRaceLineStructSize = 60u;
  static constexpr uint32_t kRaceLineNodesBeginOfs = 36u;
  static constexpr uint32_t kRaceLineNodesEndOfs = 40u;
  static constexpr uint32_t kRaceLineSpeedFadeOfs = 56u;
  static constexpr uint32_t kRaceLineNodeStride = 80u;
  static constexpr uint32_t kRaceLineNodePosOfs = 0u;
  static constexpr uint32_t kRaceLineNodeHalfWidthOfs = 32u;
  static constexpr uint32_t kRaceLineNodeNormalOfs = 48u;
  static constexpr uint32_t kRaceLineNodeArgbOfs = 64u;
  static constexpr uint32_t kRaceLineMaxNodes = 16384u;
};

struct Fh2SmashableSlotDecoded {
  uint32_t slot = 0u;
  uint32_t def_id = 0u;
  uint16_t global_index = 0xFFFFu;
  uint16_t child_index = 0xFFFFu;
  bool is_child_shard = false;
  uint32_t self_world_oid = 0xFFFFFFFFu;
  uint32_t parent_world_oid = 0xFFFFFFFFu;
  uint32_t static_oid = 0xFFFFFFFFu;
  float pos[3]{};
  float rx[3]{1.0f, 0.0f, 0.0f};
  float ry[3]{0.0f, 1.0f, 0.0f};
  float rz[3]{0.0f, 0.0f, 1.0f};
  bool have_basis = false;
};

struct Fh2RaceLineAnchorState {
  bool has_anchor = false;
  double anchor_pos[3]{};
  double anchor_s = 0.0;
};

struct Fh2WorldOidsSnapshot {
  bool valid = false;
  uint32_t scene_addr = 0u;
  uint32_t track_id = 0u;
  uint32_t game_mode = 0u;
  uint32_t oid_total = 0u;
  uint32_t visible_count = 0u;
  uint32_t route_tag_count = 0u;
  uint64_t hash = 0u;
  std::vector<uint32_t> hidden_oids;
};

namespace world_oids_detail {

inline uint16_t ReadBeU16Bytes(const uint8_t* p) {
  return uint16_t((uint16_t(p[0]) << 8) | uint16_t(p[1]));
}

inline uint32_t ReadBeU32Bytes(const uint8_t* p) {
  return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) |
         (uint32_t(p[2]) << 8) | uint32_t(p[3]);
}

inline float ReadBeF32Bytes(const uint8_t* p) {
  const uint32_t be = ReadBeU32Bytes(p);
  float f = 0.0f;
  std::memcpy(&f, &be, sizeof(f));
  return f;
}

inline bool NormRow3(float v[3]) {
  if (!std::isfinite(v[0]) || !std::isfinite(v[1]) || !std::isfinite(v[2])) return false;
  const float len = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
  if (len < 0.05f || len > 10.0f) return false;
  v[0] /= len;
  v[1] /= len;
  v[2] /= len;
  return true;
}

}  // namespace world_oids_detail

// FNV-1a 64-bit hash over sorted unique hidden OIDs XOR (count << 32).
inline uint64_t ComputeHiddenOidsHash(const std::vector<uint32_t>& sorted_unique_oids) {
  uint64_t h = 14695981039346656037ull;
  for (uint32_t oid : sorted_unique_oids) {
    h ^= uint64_t(oid);
    h *= 1099511628211ull;
  }
  h ^= uint64_t(sorted_unique_oids.size()) << 32u;
  return h;
}

// Sorts, deduplicates, caps to max_count, and computes the authoritative hash.
inline void FinalizeHiddenWorldOids(std::vector<uint32_t>& oids,
                                    uint32_t max_count,
                                    uint64_t& out_hash) {
  if (!oids.empty()) {
    std::sort(oids.begin(), oids.end());
    oids.erase(std::unique(oids.begin(), oids.end()), oids.end());
    if (oids.size() > max_count) {
      oids.resize(max_count);
    }
  }
  out_hash = ComputeHiddenOidsHash(oids);
}

// Validates FH2 TU2 CTrackPresentation / CPVSManager / Route-Tag Filter header invariants.
// TU2 stores CTrackRenderModelInstance* as Array<T>{data@+2636, count@+2640, cap@+2644}.
// Fails loudly on bad back-ptr ([scene + 44124] != g_pvs_manager), misaligned/null data ptr,
// zero or >131072 OID count (also rejecting FH1 end-pointer confusion), or route_tag_count > 9461.
inline bool ValidateScenePvsHeader(uint32_t g_pvs_manager,
                                   uint32_t back_ptr_at_44124,
                                   uint32_t inst_data,
                                   uint32_t inst_count,
                                   uint32_t route_tag_count,
                                   uint32_t& out_oid_count) {
  out_oid_count = 0u;
  if (g_pvs_manager < 0x10000u + Fh2WorldOidsLayout::kPvsManagerOfsInScene) return false;
  if (back_ptr_at_44124 != g_pvs_manager) return false;
  if (inst_data < 0x10000u || (inst_data & 3u) != 0u) return false;
  if (inst_count == 0u || inst_count > Fh2WorldOidsLayout::kMaxOids) return false;
  if (route_tag_count > Fh2WorldOidsLayout::kRouteTagOidSlots) return false;
  out_oid_count = inst_count;
  return true;
}

// Scans big-endian CPVSManager OID records (28 B stride) and CTrackRenderModelInstance* table
// to collect every hidden OID (([oid_rec + 0] & 1) || (zone_refcount != 0 && ([inst + 8] & 1))),
// merged with live broken CWorldCollObjMan static OIDs.
template <typename ReadInstFlagsFn>
inline bool ExtractFh2PvsHiddenOids(const uint8_t* be_oid_records,
                                    const uint8_t* be_inst_ptrs,
                                    uint32_t oid_count,
                                    const std::vector<uint32_t>& broken_static_oids,
                                    uint32_t max_hidden_oids,
                                    ReadInstFlagsFn&& read_inst_flags,
                                    std::vector<uint32_t>& out_oids,
                                    uint64_t& out_hash) {
  out_oids.clear();
  out_hash = 0u;
  if (!be_oid_records || !be_inst_ptrs || oid_count == 0u ||
      oid_count > Fh2WorldOidsLayout::kMaxOids) {
    return false;
  }
  out_oids.reserve(512u);
  for (uint32_t oid = 0u; oid < oid_count && out_oids.size() < max_hidden_oids; ++oid) {
    const uint8_t* rec_p = be_oid_records + size_t(oid) * Fh2WorldOidsLayout::kPvsOidRecordStride;
    const uint32_t w0 = world_oids_detail::ReadBeU32Bytes(rec_p);
    bool hidden = (w0 & 1u) != 0u;
    if (!hidden) {
      const uint16_t refcount =
          world_oids_detail::ReadBeU16Bytes(rec_p + Fh2WorldOidsLayout::kPvsOidZoneRefcountOfs);
      if (refcount != 0u) {
        const uint32_t inst = world_oids_detail::ReadBeU32Bytes(be_inst_ptrs + size_t(oid) * 4u);
        if (inst >= 0x10000u) {
          uint32_t inst_flags = 0u;
          if (read_inst_flags(inst, inst_flags) && (inst_flags & 1u) != 0u) {
            hidden = true;
          }
        }
      }
    }
    if (hidden) {
      out_oids.push_back(oid);
    }
  }
  for (uint32_t boid : broken_static_oids) {
    if (boid < oid_count && out_oids.size() < max_hidden_oids) {
      out_oids.push_back(boid);
    }
  }
  FinalizeHiddenWorldOids(out_oids, max_hidden_oids, out_hash);
  return true;
}

// Decodes a single 128-byte big-endian CWorldCollObj slot from CWorldCollObjMan.
// Enforces TU2 intact-vs-shattered discrimination (flags & 2 PENDING_DESTROY skipped;
// intact static props with parent_world_oid == 0xFFFFFFFF or render_slot_idx >= 128 or
// render_inst == 0 skipped).
inline bool ExtractFh2SmashableSlot(uint32_t slot,
                                    const uint8_t* be_obj_128,
                                    Fh2SmashableSlotDecoded& out) {
  out = {};
  if (!be_obj_128 || slot >= Fh2WorldOidsLayout::kCollObjMaxSlots) return false;

  const uint8_t flags = be_obj_128[Fh2WorldOidsLayout::kCollObjFlagsOfs];
  if ((flags & 2u) != 0u) return false;  // bit 1 = PENDING_DESTROY

  const uint32_t render_inst =
      world_oids_detail::ReadBeU32Bytes(be_obj_128 + Fh2WorldOidsLayout::kCollObjRenderInstOfs);
  const uint32_t parent_world_id =
      world_oids_detail::ReadBeU32Bytes(be_obj_128 + Fh2WorldOidsLayout::kCollObjParentWorldOidOfs);
  const uint8_t render_slot_idx = be_obj_128[Fh2WorldOidsLayout::kCollObjRenderSlotIdxOfs];
  if (parent_world_id == 0xFFFFFFFFu || render_slot_idx >= 128u || render_inst == 0u) {
    return false;
  }

  const float px = world_oids_detail::ReadBeF32Bytes(be_obj_128 + Fh2WorldOidsLayout::kCollObjPosOfs);
  const float py =
      world_oids_detail::ReadBeF32Bytes(be_obj_128 + Fh2WorldOidsLayout::kCollObjPosOfs + 4u);
  const float pz =
      world_oids_detail::ReadBeF32Bytes(be_obj_128 + Fh2WorldOidsLayout::kCollObjPosOfs + 8u);
  if (!std::isfinite(px) || !std::isfinite(py) || !std::isfinite(pz)) return false;
  if (std::fabs(px) > 20000.0f || std::fabs(py) > 5000.0f || std::fabs(pz) > 20000.0f) {
    return false;
  }

  float rx[3] = {
      world_oids_detail::ReadBeF32Bytes(be_obj_128 + Fh2WorldOidsLayout::kCollObjBasisXOfs + 0u),
      world_oids_detail::ReadBeF32Bytes(be_obj_128 + Fh2WorldOidsLayout::kCollObjBasisXOfs + 4u),
      world_oids_detail::ReadBeF32Bytes(be_obj_128 + Fh2WorldOidsLayout::kCollObjBasisXOfs + 8u),
  };
  float ry[3] = {
      world_oids_detail::ReadBeF32Bytes(be_obj_128 + Fh2WorldOidsLayout::kCollObjBasisYOfs + 0u),
      world_oids_detail::ReadBeF32Bytes(be_obj_128 + Fh2WorldOidsLayout::kCollObjBasisYOfs + 4u),
      world_oids_detail::ReadBeF32Bytes(be_obj_128 + Fh2WorldOidsLayout::kCollObjBasisYOfs + 8u),
  };
  float rz[3] = {
      world_oids_detail::ReadBeF32Bytes(be_obj_128 + Fh2WorldOidsLayout::kCollObjBasisZOfs + 0u),
      world_oids_detail::ReadBeF32Bytes(be_obj_128 + Fh2WorldOidsLayout::kCollObjBasisZOfs + 4u),
      world_oids_detail::ReadBeF32Bytes(be_obj_128 + Fh2WorldOidsLayout::kCollObjBasisZOfs + 8u),
  };
  const bool have_basis = world_oids_detail::NormRow3(rx) &&
                          world_oids_detail::NormRow3(ry) &&
                          world_oids_detail::NormRow3(rz);

  const uint32_t def_id =
      world_oids_detail::ReadBeU32Bytes(be_obj_128 + Fh2WorldOidsLayout::kCollObjDefIdOfs);
  const uint16_t raw_global = uint16_t(def_id >> 16);
  const uint16_t raw_child = uint16_t(def_id & 0xFFFFu);
  const bool is_child_shard = (raw_child != 0xFFFFu && raw_child < 64u);
  const uint32_t self_world_oid =
      world_oids_detail::ReadBeU32Bytes(be_obj_128 + Fh2WorldOidsLayout::kCollObjSelfWorldOidOfs);
  const uint32_t static_oid =
      (is_child_shard && parent_world_id < Fh2WorldOidsLayout::kMaxOids)
          ? parent_world_id
          : ((self_world_oid < Fh2WorldOidsLayout::kMaxOids) ? self_world_oid : parent_world_id);

  out.slot = slot;
  out.def_id = def_id;
  out.global_index = raw_global;
  out.child_index = raw_child;
  out.is_child_shard = is_child_shard;
  out.self_world_oid = self_world_oid;
  out.parent_world_oid = parent_world_id;
  out.static_oid = static_oid;
  out.pos[0] = px;
  out.pos[1] = py;
  out.pos[2] = pz;
  if (have_basis) {
    std::memcpy(out.rx, rx, sizeof(out.rx));
    std::memcpy(out.ry, ry, sizeof(out.ry));
    std::memcpy(out.rz, rz, sizeof(out.rz));
    out.have_basis = true;
  }
  return true;
}

// Populates ShiftSmashableBodyState with hide_radius = 0.0f under AUTH_WORLD_OIDS
// (spatial hide-sphere retired in favor of exact CPVSManager / CTrackPresentation OIDs).
inline void BuildAuthoritativeSmashableBody(const Fh2SmashableSlotDecoded& dec,
                                            const float quat[4],
                                            const float origin_pos[3],
                                            ShiftSmashableBodyState& out_sb) {
  out_sb = {};
  out_sb.slot_id = dec.slot;
  out_sb.global_index = (dec.global_index < 512u) ? int32_t(dec.global_index) : -1;
  out_sb.child_index = dec.is_child_shard ? int32_t(dec.child_index) : -1;
  out_sb.render_model_member = -1;
  out_sb.pos[0] = dec.pos[0];
  out_sb.pos[1] = dec.pos[1];
  out_sb.pos[2] = dec.pos[2];
  out_sb.quat[0] = quat[0];
  out_sb.quat[1] = quat[1];
  out_sb.quat[2] = quat[2];
  out_sb.quat[3] = quat[3];
  out_sb.origin_pos[0] = origin_pos[0];
  out_sb.origin_pos[1] = origin_pos[1];
  out_sb.origin_pos[2] = origin_pos[2];
  out_sb.hide_radius = 0.0f;  // Retired: exact guest OIDs govern static prop hiding.
}

// Extracts live CRaceLineRenderer 80-byte big-endian SRaceLineNode vertices and computes
// world-locked chevron arc-length modulo 420.0 m. Fails loudly on NaN/Inf, <2 nodes,
// >16384 nodes, invalid stride, or >150m player distance.
inline bool ExtractFh2RaceLineVertices(const uint8_t* be_nodes,
                                       uint32_t total_nodes,
                                       const double player_pos[3],
                                       Fh2RaceLineAnchorState& anchor,
                                       ShiftDrivingLineVertex* out_verts,
                                       uint32_t max_verts,
                                       uint32_t& out_count) {
  out_count = 0u;
  if (!be_nodes || !player_pos || !out_verts || max_verts == 0u) return false;
  if (total_nodes < 2u || total_nodes > Fh2WorldOidsLayout::kRaceLineMaxNodes) return false;

  const uint32_t emit_count = std::min<uint32_t>(max_verts, total_nodes);
  std::vector<float> local_arc(emit_count, 0.0f);
  std::vector<float> pos_x(emit_count, 0.0f);
  std::vector<float> pos_y(emit_count, 0.0f);
  std::vector<float> pos_z(emit_count, 0.0f);

  float acc = 0.0f;
  double best_d2 = 1e30;
  uint32_t best = 0u;
  for (uint32_t i = 0u; i < emit_count; ++i) {
    const uint8_t* n = be_nodes + size_t(i) * Fh2WorldOidsLayout::kRaceLineNodeStride;
    pos_x[i] = world_oids_detail::ReadBeF32Bytes(n + Fh2WorldOidsLayout::kRaceLineNodePosOfs + 0u);
    pos_y[i] = world_oids_detail::ReadBeF32Bytes(n + Fh2WorldOidsLayout::kRaceLineNodePosOfs + 4u);
    pos_z[i] = world_oids_detail::ReadBeF32Bytes(n + Fh2WorldOidsLayout::kRaceLineNodePosOfs + 8u);
    if (!std::isfinite(pos_x[i]) || !std::isfinite(pos_y[i]) || !std::isfinite(pos_z[i])) {
      return false;
    }
    if (i > 0u) {
      const float dx = pos_x[i] - pos_x[i - 1u];
      const float dy = pos_y[i] - pos_y[i - 1u];
      const float dz = pos_z[i] - pos_z[i - 1u];
      const float d = std::sqrt(dx * dx + dy * dy + dz * dz);
      if (std::isfinite(d) && d < 50.0f) acc += d;
    }
    local_arc[i] = acc;
    const double cdx = double(pos_x[i]) - player_pos[0];
    const double cdz = double(pos_z[i]) - player_pos[2];
    const double cd2 = cdx * cdx + cdz * cdz;
    if (cd2 < best_d2) {
      best_d2 = cd2;
      best = i;
    }
  }
  if (best_d2 > 22500.0) return false;  // >150m away from active driving line

  double s_base = 0.0;
  if (anchor.has_anchor) {
    uint32_t nearest_anchor = 0u;
    double nearest_d2 = 1e30;
    for (uint32_t i = 0u; i < emit_count; ++i) {
      const double dx = double(pos_x[i]) - anchor.anchor_pos[0];
      const double dz = double(pos_z[i]) - anchor.anchor_pos[2];
      const double d2 = dx * dx + dz * dz;
      if (d2 < nearest_d2) {
        nearest_d2 = d2;
        nearest_anchor = i;
      }
    }
    if (nearest_d2 < 400.0) {
      const uint32_t j0 = (nearest_anchor > 0u) ? (nearest_anchor - 1u) : nearest_anchor;
      const uint32_t j1 =
          (nearest_anchor + 1u < emit_count) ? (nearest_anchor + 1u) : nearest_anchor;
      double tx = double(pos_x[j1]) - double(pos_x[j0]);
      double tz = double(pos_z[j1]) - double(pos_z[j0]);
      const double tlen = std::hypot(tx, tz);
      double proj = 0.0;
      if (tlen > 1e-4) {
        tx /= tlen;
        tz /= tlen;
        proj = (double(pos_x[nearest_anchor]) - anchor.anchor_pos[0]) * tx +
               (double(pos_z[nearest_anchor]) - anchor.anchor_pos[2]) * tz;
      }
      s_base = anchor.anchor_s + proj - double(local_arc[nearest_anchor]);
    }
  }
  constexpr double kWrapPeriodM = 420.0;
  double s_base_mod = std::fmod(s_base, kWrapPeriodM);
  if (s_base_mod < 0.0) s_base_mod += kWrapPeriodM;
  anchor.anchor_pos[0] = double(pos_x[best]);
  anchor.anchor_pos[1] = double(pos_y[best]);
  anchor.anchor_pos[2] = double(pos_z[best]);
  anchor.anchor_s = s_base_mod + double(local_arc[best]);
  anchor.has_anchor = true;

  for (uint32_t i = 0u; i < emit_count; ++i) {
    const uint8_t* n = be_nodes + size_t(i) * Fh2WorldOidsLayout::kRaceLineNodeStride;
    const float hw0 =
        world_oids_detail::ReadBeF32Bytes(n + Fh2WorldOidsLayout::kRaceLineNodeHalfWidthOfs + 0u);
    const float hw1 =
        world_oids_detail::ReadBeF32Bytes(n + Fh2WorldOidsLayout::kRaceLineNodeHalfWidthOfs + 4u);
    const float hw2 =
        world_oids_detail::ReadBeF32Bytes(n + Fh2WorldOidsLayout::kRaceLineNodeHalfWidthOfs + 8u);
    const float nm0 =
        world_oids_detail::ReadBeF32Bytes(n + Fh2WorldOidsLayout::kRaceLineNodeNormalOfs + 0u);
    const float nm1 =
        world_oids_detail::ReadBeF32Bytes(n + Fh2WorldOidsLayout::kRaceLineNodeNormalOfs + 4u);
    const float nm2 =
        world_oids_detail::ReadBeF32Bytes(n + Fh2WorldOidsLayout::kRaceLineNodeNormalOfs + 8u);
    if (!std::isfinite(hw0) || !std::isfinite(hw1) || !std::isfinite(hw2) ||
        !std::isfinite(nm0) || !std::isfinite(nm1) || !std::isfinite(nm2)) {
      out_count = 0u;
      return false;
    }
    const uint32_t argb =
        world_oids_detail::ReadBeU32Bytes(n + Fh2WorldOidsLayout::kRaceLineNodeArgbOfs);
    ShiftDrivingLineVertex& v = out_verts[i];
    v.position[0] = pos_x[i];
    v.position[1] = pos_y[i];
    v.position[2] = pos_z[i];
    v.half_width[0] = hw0;
    v.half_width[1] = hw1;
    v.half_width[2] = hw2;
    v.normal[0] = nm0;
    v.normal[1] = nm1;
    v.normal[2] = nm2;
    v.arc_length_m = float(s_base_mod + double(local_arc[i]));
    v.color_rgba[0] = float((argb >> 16) & 0xFFu) / 255.0f;
    v.color_rgba[1] = float((argb >> 8) & 0xFFu) / 255.0f;
    v.color_rgba[2] = float(argb & 0xFFu) / 255.0f;
    v.color_rgba[3] = float((argb >> 24) & 0xFFu) / 255.0f;
  }
  out_count = emit_count;
  return true;
}

// Stale-scene, track-switch, and showroom guard for FH2 cached world OID snapshots.
inline bool ValidateFh2WorldOidsForFrame(const Fh2WorldOidsSnapshot& snap,
                                         uint32_t current_scene_addr,
                                         uint32_t current_track_id,
                                         uint32_t current_game_mode,
                                         bool is_showroom) {
  if (is_showroom || !snap.valid) return false;
  if (snap.scene_addr == 0u || snap.scene_addr != current_scene_addr) return false;
  if (snap.track_id != current_track_id || snap.game_mode != current_game_mode) return false;
  if (snap.route_tag_count > Fh2WorldOidsLayout::kRouteTagOidSlots) return false;
  return true;
}

}  // namespace lavender_shift::native_renderer::forzatech_bridge
