#include "native_renderer/forzatech_bridge/fh2_world_oids.h"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <unordered_map>
#include <vector>

namespace {

using namespace lavender_shift::native_renderer::forzatech_bridge;

int g_failures = 0;

void Check(bool cond, const char* msg) {
  if (!cond) {
    std::fprintf(stderr, "FAIL: %s\n", msg);
    ++g_failures;
  }
}

void CheckNear(float a, float b, float tol, const char* msg) {
  if (!std::isfinite(a) || !std::isfinite(b) || std::fabs(a - b) > tol) {
    std::fprintf(stderr, "FAIL: %s (got %.6f expected %.6f tol %.6f)\n", msg, a, b, tol);
    ++g_failures;
  }
}

void WriteBeU16(std::vector<uint8_t>& buf, size_t ofs, uint16_t v) {
  buf[ofs + 0u] = uint8_t((v >> 8) & 0xFFu);
  buf[ofs + 1u] = uint8_t(v & 0xFFu);
}

void WriteBeU32(std::vector<uint8_t>& buf, size_t ofs, uint32_t v) {
  buf[ofs + 0u] = uint8_t((v >> 24) & 0xFFu);
  buf[ofs + 1u] = uint8_t((v >> 16) & 0xFFu);
  buf[ofs + 2u] = uint8_t((v >> 8) & 0xFFu);
  buf[ofs + 3u] = uint8_t(v & 0xFFu);
}

void WriteBeF32(std::vector<uint8_t>& buf, size_t ofs, float v) {
  uint32_t u = 0u;
  std::memcpy(&u, &v, sizeof(u));
  WriteBeU32(buf, ofs, u);
}

void TestPvsHeaderAndHiddenOids() {
  constexpr uint32_t kPvs = 0x42050000u;
  constexpr uint32_t kInstBeg = 0x43000000u;
  constexpr uint32_t kOidCount = 16u;
  uint32_t out_count = 0u;

  Check(ValidateScenePvsHeader(kPvs, kPvs, kInstBeg, kOidCount, 128u, out_count),
        "valid TU2 PVS header accepted");
  Check(out_count == kOidCount, "oid_count == 16");

  // Build 16 big-endian 28-byte OID records & 16 instance pointers.
  std::vector<uint8_t> oid_recs(kOidCount * Fh2WorldOidsLayout::kPvsOidRecordStride, 0u);
  std::vector<uint8_t> inst_ptrs(kOidCount * 4u, 0u);
  std::unordered_map<uint32_t, uint32_t> inst_flags;

  // OID 2: hidden via [oid_rec + 0] bit 0 (SetObjectHidden / route-tag / flyer / smashable).
  WriteBeU32(oid_recs, 2u * 28u + 0u, 1u);
  // OID 7: visible in oid_rec, but zone_refcount == 1 and [inst + 8] bit 0 == 1 -> hidden!
  WriteBeU16(oid_recs, 7u * 28u + Fh2WorldOidsLayout::kPvsOidZoneRefcountOfs, 1u);
  WriteBeU32(inst_ptrs, 7u * 4u, 0x44000070u);
  inst_flags[0x44000070u] = 1u;
  // OID 9: visible (zone_refcount == 1, [inst + 8] == 0).
  WriteBeU16(oid_recs, 9u * 28u + Fh2WorldOidsLayout::kPvsOidZoneRefcountOfs, 1u);
  WriteBeU32(inst_ptrs, 9u * 4u, 0x44000090u);
  inst_flags[0x44000090u] = 0u;

  // Broken smashable static OIDs: 12 (new) and 2 (duplicate of OID 2).
  std::vector<uint32_t> broken_oids = {12u, 2u};
  std::vector<uint32_t> hidden;
  uint64_t hash = 0u;
  auto reader = [&](uint32_t inst, uint32_t& out_f) -> bool {
    auto it = inst_flags.find(inst);
    if (it == inst_flags.end()) return false;
    out_f = it->second;
    return true;
  };
  Check(ExtractFh2PvsHiddenOids(oid_recs.data(), inst_ptrs.data(), kOidCount, broken_oids, 4096u,
                                reader, hidden, hash),
        "extract hidden OIDs succeeds");
  Check(hidden.size() == 3u && hidden[0] == 2u && hidden[1] == 7u && hidden[2] == 12u,
        "hidden OIDs sorted & deduplicated == {2, 7, 12}");
  Check(hash == ComputeHiddenOidsHash(hidden), "FNV-1a hash matches expected");

  // NC-L3-1: Dropping an active hidden OID (e.g., clearing [inst + 8] on OID 7) changes OID set & hash.
  inst_flags[0x44000070u] = 0u;
  std::vector<uint32_t> dropped_hidden;
  uint64_t dropped_hash = 0u;
  Check(ExtractFh2PvsHiddenOids(oid_recs.data(), inst_ptrs.data(), kOidCount, broken_oids, 4096u,
                                reader, dropped_hidden, dropped_hash),
        "re-extract after dropping OID 7");
  Check(dropped_hidden.size() == 2u && dropped_hash != hash,
        "NC-L3-1: dropping active hidden OID 7 caught by count & hash mismatch");

  // NC-L3-2: Corrupted route-tag count (> 9461 FH2 limit; e.g. FH1's 10000), bad back-ptr,
  // or FH1-style end pointer in +2640 count slot fails loudly.
  Check(!ValidateScenePvsHeader(kPvs, kPvs, kInstBeg, kOidCount, 10000u, out_count),
        "NC-L3-2a: route_tag_count=10000 (> FH2 9461 slots) rejected loudly");
  Check(!ValidateScenePvsHeader(kPvs, kPvs + 80u, kInstBeg, kOidCount, 10u,
                                out_count),
        "NC-L3-2b: wrong PVS back-ptr (FH1 +80 shift mismatch) rejected loudly");
  Check(!ValidateScenePvsHeader(kPvs, kPvs, kInstBeg, kInstBeg + kOidCount * 4u, 10u, out_count),
        "NC-L3-2c: FH1-style inst_end pointer in TU2 u32 count slot rejected loudly");

  // NC-L3-3: Stale scene / track switch / showroom rejected loudly.
  Fh2WorldOidsSnapshot snap{};
  snap.valid = true;
  snap.scene_addr = kPvs - Fh2WorldOidsLayout::kPvsManagerOfsInScene;
  snap.track_id = 0u;
  snap.game_mode = 17u;
  snap.oid_total = kOidCount;
  snap.route_tag_count = 128u;
  snap.hash = hash;
  snap.hidden_oids = hidden;
  Check(ValidateFh2WorldOidsForFrame(snap, snap.scene_addr, 0u, 17u, false),
        "matching scene/track/mode accepted");
  Check(!ValidateFh2WorldOidsForFrame(snap, snap.scene_addr + 4u, 0u, 17u, false),
        "NC-L3-3a: stale scene_addr rejected loudly");
  Check(!ValidateFh2WorldOidsForFrame(snap, snap.scene_addr, 1u, 17u, false),
        "NC-L3-3b: mismatched track_id rejected loudly");
  Check(!ValidateFh2WorldOidsForFrame(snap, snap.scene_addr, 0u, 17u, true),
        "NC-L3-3c: showroom frame rejected loudly");
}

void TestSmashablesAndRetiredHideSphere() {
  std::vector<uint8_t> obj(Fh2WorldOidsLayout::kCollObjStride, 0u);
  // Shattered child shard: render_inst != 0, parent_world_oid = 420, self = 999999,
  // render_slot_idx = 3, def_id = (global=14 << 16) | (child=2), identity basis, pos = (-4150, 73, -1740).
  WriteBeU32(obj, Fh2WorldOidsLayout::kCollObjRenderInstOfs, 0x45001200u);
  WriteBeF32(obj, Fh2WorldOidsLayout::kCollObjBasisXOfs + 0u, 1.0f);
  WriteBeF32(obj, Fh2WorldOidsLayout::kCollObjBasisYOfs + 4u, 1.0f);
  WriteBeF32(obj, Fh2WorldOidsLayout::kCollObjBasisZOfs + 8u, 1.0f);
  WriteBeF32(obj, Fh2WorldOidsLayout::kCollObjPosOfs + 0u, -4150.0f);
  WriteBeF32(obj, Fh2WorldOidsLayout::kCollObjPosOfs + 4u, 73.0f);
  WriteBeF32(obj, Fh2WorldOidsLayout::kCollObjPosOfs + 8u, -1740.0f);
  WriteBeU32(obj, Fh2WorldOidsLayout::kCollObjSelfWorldOidOfs, 999999u);
  WriteBeU32(obj, Fh2WorldOidsLayout::kCollObjParentWorldOidOfs, 420u);
  obj[Fh2WorldOidsLayout::kCollObjFlagsOfs] = 0x01u;
  obj[Fh2WorldOidsLayout::kCollObjRenderSlotIdxOfs] = 3u;
  WriteBeU32(obj, Fh2WorldOidsLayout::kCollObjDefIdOfs, (14u << 16) | 2u);

  Fh2SmashableSlotDecoded dec{};
  Check(ExtractFh2SmashableSlot(5u, obj.data(), dec), "shattered child shard decoded");
  Check(dec.is_child_shard && dec.global_index == 14u && dec.child_index == 2u,
        "child shard indices decoded");
  Check(dec.static_oid == 420u, "child shard resolves parent static_oid == 420");
  Check(dec.have_basis, "basis decoded");

  const float quat[4] = {0.0f, 0.0f, 0.0f, 1.0f};
  const float orig[3] = {-4150.0f, 73.0f, -1740.0f};
  ShiftSmashableBodyState sb{};
  BuildAuthoritativeSmashableBody(dec, quat, orig, sb);
  CheckNear(sb.hide_radius, 0.0f, 1e-6f,
            "NC-L3-5: retired spatial hide-sphere (hide_radius == 0.0 under AUTH_WORLD_OIDS)");

  // Negative controls on smashables: PENDING_DESTROY, intact prop (parent == 0xFFFFFFFF), NaN pos.
  auto bad_destroy = obj;
  bad_destroy[Fh2WorldOidsLayout::kCollObjFlagsOfs] = 0x02u;
  Check(!ExtractFh2SmashableSlot(5u, bad_destroy.data(), dec),
        "PENDING_DESTROY bit 1 rejected loudly");

  auto intact = obj;
  WriteBeU32(intact, Fh2WorldOidsLayout::kCollObjParentWorldOidOfs, 0xFFFFFFFFu);
  Check(!ExtractFh2SmashableSlot(5u, intact.data(), dec),
        "intact static prop (parent == 0xFFFFFFFF) rejected");

  auto bad_nan = obj;
  WriteBeF32(bad_nan, Fh2WorldOidsLayout::kCollObjPosOfs, std::numeric_limits<float>::quiet_NaN());
  Check(!ExtractFh2SmashableSlot(5u, bad_nan.data(), dec), "NaN smashable pos rejected loudly");
}

void TestRaceLineRenderer() {
  constexpr uint32_t kNodes = 4u;
  std::vector<uint8_t> buf(kNodes * Fh2WorldOidsLayout::kRaceLineNodeStride, 0u);
  for (uint32_t i = 0u; i < kNodes; ++i) {
    const size_t base = size_t(i) * Fh2WorldOidsLayout::kRaceLineNodeStride;
    WriteBeF32(buf, base + Fh2WorldOidsLayout::kRaceLineNodePosOfs + 0u, -4150.0f + float(i) * 5.0f);
    WriteBeF32(buf, base + Fh2WorldOidsLayout::kRaceLineNodePosOfs + 4u, 73.2f);
    WriteBeF32(buf, base + Fh2WorldOidsLayout::kRaceLineNodePosOfs + 8u, -1740.0f);
    WriteBeF32(buf, base + Fh2WorldOidsLayout::kRaceLineNodeHalfWidthOfs + 8u, 1.25f);
    WriteBeF32(buf, base + Fh2WorldOidsLayout::kRaceLineNodeNormalOfs + 4u, 1.0f);
    WriteBeU32(buf, base + Fh2WorldOidsLayout::kRaceLineNodeArgbOfs, 0xCCFF8000u);
  }
  const double player_pos[3] = {-4148.0, 73.2, -1740.0};
  Fh2RaceLineAnchorState anchor{};
  ShiftDrivingLineVertex verts[8]{};
  uint32_t count = 0u;
  Check(ExtractFh2RaceLineVertices(buf.data(), kNodes, player_pos, anchor, verts, 8u, count),
        "valid 4-node CRaceLineRenderer vector extracted");
  Check(count == kNodes, "4 vertices emitted");
  CheckNear(verts[0].position[0], -4150.0f, 1e-4f, "v0.x");
  CheckNear(verts[3].arc_length_m - verts[0].arc_length_m, 15.0f, 1e-3f, "arc length 3*5m = 15m");
  CheckNear(verts[0].half_width[2], 1.25f, 1e-4f, "half_width.z");
  CheckNear(verts[0].normal[1], 1.0f, 1e-4f, "normal.y");
  CheckNear(verts[0].color_rgba[0], 1.0f, 1e-3f, "ARGB R=0xFF");
  CheckNear(verts[0].color_rgba[1], 128.0f / 255.0f, 1e-3f, "ARGB G=0x80");
  CheckNear(verts[0].color_rgba[3], 204.0f / 255.0f, 1e-3f, "ARGB A=0xCC");

  // Sliding window shifts forward by 1 node (+5m): world-locked chevron arc_length at x=-4145 must stay constant!
  const float prev_s_at_4145 = verts[1].arc_length_m;
  std::vector<uint8_t> buf2(kNodes * Fh2WorldOidsLayout::kRaceLineNodeStride, 0u);
  for (uint32_t i = 0u; i < kNodes; ++i) {
    const size_t base = size_t(i) * Fh2WorldOidsLayout::kRaceLineNodeStride;
    WriteBeF32(buf2, base + 0u, -4145.0f + float(i) * 5.0f);
    WriteBeF32(buf2, base + 4u, 73.2f);
    WriteBeF32(buf2, base + 8u, -1740.0f);
    WriteBeF32(buf2, base + 40u, 1.25f);
    WriteBeF32(buf2, base + 52u, 1.0f);
    WriteBeU32(buf2, base + 64u, 0xCCFF8000u);
  }
  const double player_pos2[3] = {-4143.0, 73.2, -1740.0};
  ShiftDrivingLineVertex verts2[8]{};
  uint32_t count2 = 0u;
  Check(ExtractFh2RaceLineVertices(buf2.data(), kNodes, player_pos2, anchor, verts2, 8u, count2),
        "shifted sliding window extracted");
  CheckNear(verts2[0].arc_length_m, prev_s_at_4145, 1e-2f,
            "world-locked chevron arc-length preserved across sliding window step");

  // NC-L3-4: Broken CRaceLineRenderer cases (too few nodes, >150m away, NaN coord) rejected loudly.
  Check(!ExtractFh2RaceLineVertices(buf.data(), 1u, player_pos, anchor, verts, 8u, count),
        "NC-L3-4a: <2 raceline nodes rejected loudly");
  const double far_player[3] = {0.0, 0.0, 0.0};
  Check(!ExtractFh2RaceLineVertices(buf.data(), kNodes, far_player, anchor, verts, 8u, count),
        "NC-L3-4b: >150m distant raceline rejected loudly");
  auto bad_buf = buf;
  WriteBeF32(bad_buf, 80u, std::numeric_limits<float>::quiet_NaN());
  Check(!ExtractFh2RaceLineVertices(bad_buf.data(), kNodes, player_pos, anchor, verts, 8u, count),
        "NC-L3-4c: NaN raceline vertex rejected loudly");
}

}  // namespace

int main() {
  TestPvsHeaderAndHiddenOids();
  TestSmashablesAndRetiredHideSphere();
  TestRaceLineRenderer();
  if (g_failures != 0) {
    std::fprintf(stderr, "fh2_world_oids_tests: %d failure(s)\n", g_failures);
    return 1;
  }
  std::printf("fh2_world_oids_tests: PASS\n");
  return 0;
}
