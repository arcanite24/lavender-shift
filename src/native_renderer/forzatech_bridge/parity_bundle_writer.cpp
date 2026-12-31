#include "native_renderer/forzatech_bridge/parity_bundle_writer.h"

#include "native_renderer/forzatech_bridge/nextgen_graphics_policy.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include <rex/cvar.h>
#include <rex/logging/macros.h>

REXCVAR_DEFINE_STRING(
    lavender_parity_bundle_dir, "", "Diagnostics",
    "Directory where synchronized Paired Parity Bundles (xenos.fh1frame + guest_state.json + "
    "native_manifest.json + native_depth.f32 + bundle_meta.json) are written")
    .lifecycle(rex::cvar::Lifecycle::kHotReload);

REXCVAR_DEFINE_STRING(
    lavender_parity_bundle_frames, "", "Diagnostics",
    "Comma-separated VdSwap frame_seq numbers at which to dump Paired Parity Bundles "
    "(e.g. '180,450')")
    .lifecycle(rex::cvar::Lifecycle::kHotReload);

REXCVAR_DEFINE_STRING(
    lavender_parity_bundle_trigger, "", "Diagnostics",
    "Hot-reload one-shot trigger label for dumping a named Paired Parity Bundle on the next "
    "valid 3D frame (resets to empty once queued)")
    .lifecycle(rex::cvar::Lifecycle::kHotReload);

REXCVAR_DEFINE_BOOL(
    lavender_parity_strict_retail, false, "Diagnostics",
    "Enforce STRICT_RETAIL_PARITY lock (Retail Pure preset, MSAA 4x, VRS/SSAO/SSR/contact "
    "shadows/volumetric fog/hex tiling/max_lod/RT disabled, 100% render scale)")
    .lifecycle(rex::cvar::Lifecycle::kHotReload);

REXCVAR_DEFINE_STRING(
    lavender_parity_trace_path, "", "Diagnostics",
    "Optional JSONL output path for Layer 5 per-frame temporal parity telemetry "
    "(lifecycle leaks, untextured residency, ToD/exposure cliffs)")
    .lifecycle(rex::cvar::Lifecycle::kHotReload);

namespace lavender_shift::native_renderer::forzatech_bridge {
namespace {

struct ParityBundleState {
  std::mutex mutex;
  std::string parsed_frames_spec;
  std::set<uint64_t> requested_frames;
  std::set<uint64_t> consumed_frames;
  std::deque<std::string> pending_labels;

  enum class Stage { kIdle, kWarmup, kArmed };
  Stage stage = Stage::kIdle;
  uint32_t warmup_left = 0u;
  uint64_t target_seq = 0u;
  std::string active_label;
  std::filesystem::path active_dir;

  std::mutex trace_mutex;
  std::string open_trace_path;
  std::ofstream trace_ofs;
};

ParityBundleState& ParityState() {
  static ParityBundleState s;
  return s;
}

std::string SanitizeLabel(const std::string& raw) {
  std::string out;
  out.reserve(raw.size());
  for (unsigned char c : raw) {
    if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' ||
        c == '-') {
      out.push_back(static_cast<char>(c));
    } else if (c == ' ' || c == '/' || c == '\\' || c == '.') {
      out.push_back('_');
    }
  }
  if (out.empty()) out = "bundle";
  return out;
}

void RefreshRequestedFramesLocked(ParityBundleState& st) {
  const std::string spec = REXCVAR_GET(lavender_parity_bundle_frames);
  if (spec == st.parsed_frames_spec) return;
  st.parsed_frames_spec = spec;
  st.requested_frames.clear();
  std::stringstream ss(spec);
  std::string item;
  while (std::getline(ss, item, ',')) {
    const char* p = item.c_str();
    while (*p == ' ' || *p == '\t') ++p;
    if (!*p) continue;
    char* end = nullptr;
    const unsigned long long v = std::strtoull(p, &end, 10);
    if (end && end != p && v > 0ull) {
      st.requested_frames.insert(static_cast<uint64_t>(v));
    }
  }
}

void AppendEscapedJsonString(std::string& out, const char* s) {
  out.push_back('"');
  if (s) {
    for (; *s; ++s) {
      const unsigned char c = static_cast<unsigned char>(*s);
      if (c == '"') {
        out += "\\\"";
      } else if (c == '\\') {
        out += "\\\\";
      } else if (c == '\n') {
        out += "\\n";
      } else if (c == '\r') {
        out += "\\r";
      } else if (c == '\t') {
        out += "\\t";
      } else if (c >= 0x20u && c < 0x7fu) {
        out.push_back(static_cast<char>(c));
      }
    }
  }
  out.push_back('"');
}

void AppendFloatVal(std::string& out, double v) {
  char buf[48];
  if (!std::isfinite(v)) {
    out += "0.0";
    return;
  }
  std::snprintf(buf, sizeof(buf), "%.6g", v);
  out += buf;
}

void AppendFloatArray(std::string& out, const float* vals, size_t n) {
  out.push_back('[');
  for (size_t i = 0; i < n; ++i) {
    if (i) out.push_back(',');
    AppendFloatVal(out, vals[i]);
  }
  out.push_back(']');
}

void AppendDoubleArray(std::string& out, const double* vals, size_t n) {
  out.push_back('[');
  for (size_t i = 0; i < n; ++i) {
    if (i) out.push_back(',');
    AppendFloatVal(out, vals[i]);
  }
  out.push_back(']');
}

}  // namespace

bool IsParityStrictRetailEnabled() {
  return REXCVAR_GET(lavender_parity_strict_retail);
}

bool IsParityBundleConfigured() {
  return !REXCVAR_GET(lavender_parity_bundle_dir).empty();
}

bool IsParityTraceEnabled() {
  return !REXCVAR_GET(lavender_parity_trace_path).empty();
}

void RequestNamedParityBundle(std::string name) {
  if (!IsParityBundleConfigured()) return;
  auto& st = ParityState();
  std::lock_guard<std::mutex> lock(st.mutex);
  st.pending_labels.push_back(SanitizeLabel(name));
}

bool ShouldForceLockstepForParity(uint64_t seq) {
  if (!IsParityBundleConfigured()) return false;
  auto& st = ParityState();
  std::lock_guard<std::mutex> lock(st.mutex);
  RefreshRequestedFramesLocked(st);
  if (st.stage != ParityBundleState::Stage::kIdle || !st.pending_labels.empty()) {
    return true;
  }
  for (uint64_t rf : st.requested_frames) {
    if (st.consumed_frames.count(rf)) continue;
    if (seq + 4u >= rf && seq <= rf + 2u) return true;
  }
  return false;
}

void OnVdSwapParity(uint64_t seq, bool valid_3d, bool already_lockstep) {
  const std::string dir_str = REXCVAR_GET(lavender_parity_bundle_dir);
  if (dir_str.empty()) return;

  const std::string trig = REXCVAR_GET(lavender_parity_bundle_trigger);
  if (!trig.empty()) {
    REXCVAR_SET(lavender_parity_bundle_trigger, std::string());
    RequestNamedParityBundle(trig);
  }

  auto& st = ParityState();
  std::lock_guard<std::mutex> lock(st.mutex);
  RefreshRequestedFramesLocked(st);

  if (st.stage == ParityBundleState::Stage::kIdle) {
    std::string label;
    if (!st.pending_labels.empty() && valid_3d) {
      label = st.pending_labels.front();
      st.pending_labels.pop_front();
    } else if (valid_3d) {
      for (uint64_t rf : st.requested_frames) {
        if (st.consumed_frames.count(rf)) continue;
        const uint32_t lead = already_lockstep ? 1u : 3u;
        if (seq + lead >= rf) {
          st.consumed_frames.insert(rf);
          char lbuf[64];
          std::snprintf(lbuf, sizeof(lbuf), "frame_%llu", static_cast<unsigned long long>(rf));
          label = lbuf;
          break;
        }
      }
    }
    if (!label.empty()) {
      st.active_label = label;
      st.active_dir = std::filesystem::path(dir_str) / label;
      st.warmup_left = already_lockstep ? 0u : 2u;
      st.stage = ParityBundleState::Stage::kWarmup;
    }
  }

  if (st.stage == ParityBundleState::Stage::kWarmup) {
    if (st.warmup_left > 0u) {
      --st.warmup_left;
      return;
    }
    std::error_code ec;
    std::filesystem::create_directories(st.active_dir, ec);
    const std::filesystem::path xenos_path = st.active_dir / "xenos.fh1frame";
    rex::cvar::SetFlagByName("fh1_frame_dump_path", xenos_path.string());
    rex::cvar::SetFlagByName("fh1_frame_dump_frame", "-1");
    st.target_seq = seq + 1u;
    st.stage = ParityBundleState::Stage::kArmed;
    REXLOG_INFO("ParityBundle: armed '{}' for frame_seq={} -> {}", st.active_label, st.target_seq,
                st.active_dir.string());
  }
}

bool ConsumePendingBundleDir(uint64_t seq, std::filesystem::path& out_dir, std::string& out_label) {
  auto& st = ParityState();
  std::lock_guard<std::mutex> lock(st.mutex);
  if (st.stage != ParityBundleState::Stage::kArmed) return false;
  if (seq < st.target_seq) return false;
  out_dir = st.active_dir;
  out_label = st.active_label;
  st.stage = ParityBundleState::Stage::kIdle;
  st.target_seq = 0u;
  st.active_label.clear();
  st.active_dir.clear();
  return true;
}

#if defined(LAVENDER_SHIFT_HAS_FORZATECH_RENDER) && LAVENDER_SHIFT_HAS_FORZATECH_RENDER

void ApplyStrictRetailGraphics(ShiftNativeGraphicsDesc& d) {
  d.quality_preset = SHIFT_RENDER_QUALITY_RETAIL;
  d.apply_overrides = 1u;
  d.msaa = 4u;
  d.shadow_size = 2048u;
  d.shadow_cascades = 3u;
  d.anisotropy = 16.0f;
  d.mip_bias = 0.0f;
  d.texture_cap = 0u;
  d.ssao = 0u;
  d.contact_shadows = 0u;
  d.ssr = 0u;
  d.volumetric_fog = 0u;
  d.shadow_pcss = 0u;
  d.shadow_distance = 0u;
  d.velocity_blur = 3u;
  d.vrs = 0u;
  d.tonemapper = 0u;
  d.car_detail = 1u;
  d.hex_tiling = 0u;
  d.model_lod = 3u;
  d.draw_distance = 3u;
  d.max_lod = 0u;
  d.rt_mode = SHIFT_RENDER_RT_OFF;
  d.weather_quality = 0u;
  d.weather_preset = 0u;
  d.atmosphere_quality = 0u;
  d.cloud_shadows = 0u;
  d.pbr_ibl_quality = 0u;
  d.foliage_quality = 0u;
  d.hdr_aa_mode = 0u;
  d.bloom_grading_mode = 0u;
  d.headlight_shadows = 0u;
  d.water_quality = 0u;
  d.wetness_override = -1.0f;
  SetDescXb1AssetMask(d, 0u);
  SetDescTerrainCliffsQuality(d, 0u);
}

bool WriteGuestParityBundleFiles(const std::filesystem::path& bundle_dir,
                                 const std::string& label,
                                 const GuestParityBundleInput& in,
                                 bool native_manifest_ok,
                                 const std::string& native_err) {
  std::error_code ec;
  std::filesystem::create_directories(bundle_dir, ec);

  // 1. guest_state.json
  std::string js;
  js.reserve(16384u);
  char b[1024];
  std::snprintf(
      b, sizeof(b),
      "{\n"
      "  \"schema_version\": 1,\n"
      "  \"game\": \"fh2\",\n"
      "  \"frame_seq\": %llu,\n"
      "  \"track_id\": %u,\n"
      "  \"game_mode\": %u,\n"
      "  \"camera_mode\": %u,\n"
      "  \"frame_flags\": %u,\n"
      "  \"is_paused\": %s,\n"
      "  \"is_rewinding\": %s,\n"
      "  \"is_showroom\": %s,\n"
      "  \"race_started\": %s,\n"
      "  \"pure_driving_stage4\": %s,\n"
      "  \"time_of_day_sec\": %.6g,\n"
      "  \"tod_hours\": %.6g,\n"
      "  \"real_time_sec\": %.6g,\n"
      "  \"tunnel_blend\": %.6g,\n"
      "  \"wristband_tier\": %u,\n",
      static_cast<unsigned long long>(in.frame_seq), in.track_id, in.game_mode, in.camera_mode,
      in.frame_flags, in.is_paused ? "true" : "false", in.is_rewinding ? "true" : "false",
      in.is_showroom ? "true" : "false", in.race_started ? "true" : "false",
      in.pure_driving_stage4 ? "true" : "false", in.time_of_day_sec, in.time_of_day_sec / 3600.0,
      in.real_time_sec, in.tunnel_blend, unsigned(in.wristband_tier));
  js += b;

  js += "  \"camera\": {\n    \"eye_d\": ";
  AppendDoubleArray(js, in.eye_d, 3);
  js += ",\n    \"view_proj_d\": ";
  AppendDoubleArray(js, in.view_proj_d, 16);
  std::snprintf(b, sizeof(b),
                ",\n    \"near_plane\": %.6g,\n    \"far_plane\": %.6g,\n    \"fov_y\": %.6g,\n"
                "    \"proj00\": %.6g,\n    \"proj11\": %.6g\n  },\n",
                in.near_plane, in.far_plane, in.fov_y, in.proj00, in.proj11);
  js += b;

  js += "  \"auth_lighting\": {\n";
  std::snprintf(b, sizeof(b), "    \"valid\": %s,\n", in.auth_lighting.valid ? "true" : "false");
  js += b;
  js += "    \"sun_dir_c250\": ";
  AppendFloatArray(js, in.auth_lighting.sun_dir, 4);
  js += ",\n    \"sun_color_c251\": ";
  AppendFloatArray(js, in.auth_lighting.sun_color, 4);
  js += ",\n    \"amb_color_c221\": ";
  AppendFloatArray(js, in.auth_lighting.amb_color, 4);
  js += ",\n    \"sky_color_c196\": ";
  AppendFloatArray(js, in.auth_lighting.sky_color, 4);
  js += ",\n    \"ground_color_c197\": ";
  AppendFloatArray(js, in.auth_lighting.ground_color, 4);
  js += ",\n    \"fog_consts_c241\": ";
  AppendFloatArray(js, in.auth_lighting.fog_consts, 4);
  js += ",\n    \"fog_color_c242\": ";
  AppendFloatArray(js, in.auth_lighting.fog_color, 4);
  js += ",\n    \"fog_consts2_c214\": ";
  AppendFloatArray(js, in.auth_lighting.fog_consts2, 4);
  js += ",\n    \"fog_color2_c215\": ";
  AppendFloatArray(js, in.auth_lighting.fog_color2, 4);
  js += ",\n    \"emissive_switch_c213\": ";
  AppendFloatArray(js, in.auth_lighting.emissive_switch, 4);
  js += ",\n    \"v2_lightmap_col2_c248\": ";
  AppendFloatArray(js, in.auth_lighting.v2_lightmap_col2, 4);
  js += ",\n    \"road_spec_params2_c224\": ";
  AppendFloatArray(js, in.auth_lighting.road_spec_params2, 4);
  js += ",\n    \"time_gain_c249\": ";
  AppendFloatArray(js, in.auth_lighting.time_gain, 4);
  js += "\n  },\n";

  js += "  \"constant_bank\": {";
  if (in.auth_lighting.valid) {
    js += "\n    \"c196\": ";
    AppendFloatArray(js, in.auth_lighting.sky_color, 4);
    js += ",\n    \"c197\": ";
    AppendFloatArray(js, in.auth_lighting.ground_color, 4);
    js += ",\n    \"c213\": ";
    AppendFloatArray(js, in.auth_lighting.emissive_switch, 4);
    js += ",\n    \"c214\": ";
    AppendFloatArray(js, in.auth_lighting.fog_consts2, 4);
    js += ",\n    \"c215\": ";
    AppendFloatArray(js, in.auth_lighting.fog_color2, 4);
    if (in.has_auth_constant_bank) {
      js += ",\n    \"c216\": ";
      AppendFloatArray(js, in.auth_c216, 4);
    }
    js += ",\n    \"c221\": ";
    AppendFloatArray(js, in.auth_lighting.amb_color, 4);
    if (in.has_auth_constant_bank) {
      js += ",\n    \"c222\": ";
      AppendFloatArray(js, in.auth_c222, 4);
      js += ",\n    \"c223\": ";
      AppendFloatArray(js, in.auth_c223, 4);
    }
    js += ",\n    \"c224\": ";
    AppendFloatArray(js, in.auth_lighting.road_spec_params2, 4);
    js += ",\n    \"c241\": ";
    AppendFloatArray(js, in.auth_lighting.fog_consts, 4);
    js += ",\n    \"c242\": ";
    AppendFloatArray(js, in.auth_lighting.fog_color, 4);
    if (in.has_auth_constant_bank) {
      js += ",\n    \"c247\": ";
      AppendFloatArray(js, in.auth_c247, 4);
    }
    js += ",\n    \"c248\": ";
    AppendFloatArray(js, in.auth_lighting.v2_lightmap_col2, 4);
    js += ",\n    \"c249\": ";
    AppendFloatArray(js, in.auth_lighting.time_gain, 4);
    js += ",\n    \"c250\": ";
    AppendFloatArray(js, in.auth_lighting.sun_dir, 4);
    js += ",\n    \"c251\": ";
    AppendFloatArray(js, in.auth_lighting.sun_color, 4);
    js += "\n  ";
  }
  js += "},\n";

  std::snprintf(
      b, sizeof(b),
      "  \"entities\": {\n"
      "    \"car_count\": %u,\n"
      "    \"animated_object_count\": %u,\n"
      "    \"anim_pgeo_count\": %u,\n"
      "    \"anim_bone_count\": %u,\n"
      "    \"crowd_spectator_count\": %u,\n"
      "    \"crowd_count\": %u,\n"
      "    \"crowd_layout_hash\": %llu,\n"
      "    \"skid_quad_count\": %u,\n"
      "    \"skidmark_count\": %u,\n"
      "    \"skid_layout_hash\": %llu,\n"
      "    \"particle_emitter_count\": %u,\n"
      "    \"particle_count\": %u,\n"
      "    \"particle_layout_hash\": %llu,\n"
      "    \"smashable_body_count\": %u,\n"
      "    \"guest_smashables_authoritative\": %s,\n"
      "    \"hidden_world_object_count\": %u,\n"
      "    \"hidden_world_oid_count\": %u,\n"
      "    \"hidden_world_oids_hash\": %llu,\n"
      "    \"pvs_oid_total\": %u,\n"
      "    \"pvs_visible_count\": %u,\n"
      "    \"pvs_route_tag_count\": %u,\n"
      "    \"raceline_vertex_count\": %u,\n"
      "    \"raceline_total_nodes\": %u,\n"
      "    \"world_marker_count\": %u,\n"
      "    \"cars\": [",
      in.car_count, in.animated_object_count, in.animated_object_count, in.anim_bone_count,
      in.crowd_spectator_count, in.crowd_spectator_count,
      static_cast<unsigned long long>(in.crowd_layout_hash), in.skid_quad_count, in.skid_quad_count,
      static_cast<unsigned long long>(in.skid_layout_hash), in.particle_emitter_count,
      in.particle_count, static_cast<unsigned long long>(in.particle_layout_hash),
      in.smashable_body_count, in.guest_smashables_authoritative ? "true" : "false",
      in.hidden_world_object_count, in.hidden_world_oid_count,
      static_cast<unsigned long long>(in.hidden_world_oids_hash), in.pvs_oid_total,
      in.pvs_visible_count, in.pvs_route_tag_count, in.raceline_vertex_count,
      in.raceline_total_nodes, in.world_marker_count);
  js += b;
  if (in.cars) {
    for (uint32_t i = 0; i < in.car_count; ++i) {
      if (i) js += ",";
      const auto& c = in.cars[i];
      js += "\n      {\"stable_id\": ";
      js += std::to_string(c.stable_id);
      js += ", \"car_id\": ";
      js += std::to_string(c.car_id);
      js += ", \"media_name\": ";
      AppendEscapedJsonString(js, c.media_name);
      js += ", \"is_player\": ";
      js += c.is_player ? "true" : "false";
      js += ", \"pos\": ";
      AppendDoubleArray(js, c.position, 3);
      js += ", \"speed_mps\": ";
      AppendFloatVal(js, c.speed_mps);
      js += "}";
    }
  }
  js += "\n    ],\n    \"anim_objects_summary\": [";
  if (in.animated_objects && in.animated_object_count > 0u) {
    struct AnimSum {
      std::string name;
      uint32_t count = 0u;
      uint16_t min_grp = 0xFFFFu;
      uint16_t max_grp = 0u;
      double pos[3]{};
    };
    std::vector<AnimSum> sums;
    for (uint32_t i = 0u; i < in.animated_object_count; ++i) {
      const auto& ao = in.animated_objects[i];
      const std::string nm(ao.pgeo_name);
      auto it = std::find_if(sums.begin(), sums.end(), [&](const AnimSum& s) { return s.name == nm; });
      if (it == sums.end()) {
        AnimSum s{};
        s.name = nm;
        s.count = 1u;
        s.min_grp = s.max_grp = ao.mesh_group;
        std::memcpy(s.pos, ao.pos, sizeof(s.pos));
        sums.push_back(std::move(s));
      } else {
        ++it->count;
        it->min_grp = std::min(it->min_grp, ao.mesh_group);
        it->max_grp = std::max(it->max_grp, ao.mesh_group);
      }
    }
    for (size_t i = 0u; i < sums.size(); ++i) {
      if (i) js += ",";
      js += "\n      {\"name\": ";
      AppendEscapedJsonString(js, sums[i].name.c_str());
      js += ", \"count\": " + std::to_string(sums[i].count) +
            ", \"grp\": [" + std::to_string(sums[i].min_grp) + "," + std::to_string(sums[i].max_grp) +
            "], \"pos\": ";
      AppendDoubleArray(js, sums[i].pos, 3);
      js += "}";
    }
  }
  js += "\n    ],\n    \"particle_emitters\": [";
  if (in.particle_emitters && in.particle_emitter_count > 0u) {
    const uint32_t elim = std::min<uint32_t>(in.particle_emitter_count, 64u);
    for (uint32_t i = 0u; i < elim; ++i) {
      if (i) js += ",";
      const auto& em = in.particle_emitters[i];
      double pos[3] = {double(em.world_mat[12]), double(em.world_mat[13]), double(em.world_mat[14])};
      if ((em.flags & SHIFT_PARTICLE_EMITTER_LOCAL_SPACE) == 0u && in.particles &&
          em.particle_count > 0u && em.first_particle < in.particle_count) {
        const uint32_t pcount =
            std::min<uint32_t>(em.particle_count, in.particle_count - em.first_particle);
        double sx = 0.0, sy = 0.0, sz = 0.0;
        for (uint32_t k = 0u; k < pcount; ++k) {
          const auto& pt = in.particles[em.first_particle + k];
          sx += pt.pos[0];
          sy += pt.pos[1];
          sz += pt.pos[2];
        }
        if (pcount > 0u) {
          pos[0] = sx / double(pcount);
          pos[1] = sy / double(pcount);
          pos[2] = sz / double(pcount);
        }
      }
      js += "\n      {\"effect_name\": ";
      AppendEscapedJsonString(js, em.effect_name);
      js += ", \"particle_count\": " + std::to_string(em.particle_count) +
            ", \"local_space\": " +
            ((em.flags & SHIFT_PARTICLE_EMITTER_LOCAL_SPACE) ? "true" : "false") + ", \"pos\": ";
      AppendDoubleArray(js, pos, 3);
      js += "}";
    }
  }
  js += "\n    ],\n    \"world_markers\": [";
  if (in.world_markers && in.world_marker_count > 0u) {
    const uint32_t wm_lim = std::min<uint32_t>(in.world_marker_count, 64u);
    for (uint32_t i = 0u; i < wm_lim; ++i) {
      if (i) js += ",";
      const auto& wm = in.world_markers[i];
      char wmb[256];
      std::snprintf(
          wmb, sizeof(wmb),
          "\n      {\"kind\": %u, \"poi_icon_id\": %u, \"color_rgba\": %u, "
          "\"stem_height_m\": %.2f, \"state\": %u, \"is_active\": %s, \"is_completed\": %s, "
          "\"vtable\": \"0x%08X\", \"pos\": ",
          unsigned(wm.marker_kind), unsigned(wm.poi_icon_id), wm.color_rgba, wm.stem_height_m,
          wm.state, wm.is_active ? "true" : "false", wm.is_completed ? "true" : "false", wm.vtable);
      js += wmb;
      AppendDoubleArray(js, wm.world_pos, 3);
      js += "}";
    }
  }
  js += "\n    ],\n    \"hidden_world_oids_sample\": [";
  if (in.hidden_world_oids && in.hidden_world_oid_count > 0u) {
    const uint32_t lim = std::min<uint32_t>(in.hidden_world_oid_count, 256u);
    for (uint32_t i = 0; i < lim; ++i) {
      if (i) js += ",";
      js += std::to_string(in.hidden_world_oids[i]);
    }
  }
  js += "]\n  },\n";

  // In HUD-less 3D lockstep (compare_mode == 3), both Xenos and Native intentionally suppress
  // HUD/minimap submission (`fd.hud = nullptr`), so reflect the suppressed HUD state in
  // guest_state.json rather than comparing active guest blips against an intentionally empty HUD.
  // HUD-inclusive modes (`compare_mode == 4/5/0`) export the full live HUD & AI blip list.
  const bool hud_suppressed_3d_compare = (in.compare_mode == 3u);
  const bool eff_hud_enabled = (!hud_suppressed_3d_compare) && (in.hud.enabled != 0u);
  const uint32_t eff_hud_blip_count = hud_suppressed_3d_compare ? 0u : in.hud_blip_count;
  const uint32_t eff_hud_gps_route_count = hud_suppressed_3d_compare ? 0u : in.hud_gps_route_count;

  js += "  \"hud\": {\n";
  std::snprintf(
      b, sizeof(b),
      "    \"enabled\": %s,\n    \"auth_hud\": %s,\n    \"speed_kph\": %.6g,\n"
      "    \"rpm\": %.6g,\n    \"redline_rpm\": %.6g,\n    \"gear\": %d,\n"
      "    \"wrong_way\": %s,\n    \"countdown_digit\": %u,\n    \"autosave_active\": %s,\n"
      "    \"speed_trap_active\": %s,\n    \"notify_active\": %s,\n"
      "    \"skill_active\": %s,\n    \"skill_points\": %d,\n    \"skill_mult\": %.6g,\n"
      "    \"prompt_icon_id\": %u,\n    \"prompt_raw_icon_type\": %u,\n    \"prompt_locked\": %s,\n"
      "    \"popularity_points\": %u,\n    \"popularity_rank\": %d,\n"
      "    \"blip_count\": %u,\n    \"gps_route_count\": %u,\n"
      "    \"xp_total\": %u,\n    \"driver_level\": %u,\n    \"xp_next_level\": %u,\n"
      "    \"skill_bank\": %d,\n    \"bucket_list_active\": %s,\n    \"road_trip_dest\": ",
      eff_hud_enabled ? "true" : "false",
      (!hud_suppressed_3d_compare && (in.frame_flags & SHIFT_FRAME_FLAG_AUTH_HUD)) ? "true" : "false",
      in.hud.speed_mps * 3.6f, in.hud.rpm, in.hud.redline_rpm, int(in.hud.gear),
      in.hud.wrong_way ? "true" : "false", unsigned(in.hud.countdown_digit),
      in.hud.autosave_active ? "true" : "false", in.hud.speed_trap_active ? "true" : "false",
      in.hud.notify_active ? "true" : "false", in.hud.skill_active ? "true" : "false",
      in.hud.skill_points, in.hud.skill_mult, unsigned(in.hud.prompt_icon_id),
      in.hud.prompt_raw_icon_type, in.hud.prompt_locked ? "true" : "false",
      in.hud.popularity_points, in.hud.popularity_rank, eff_hud_blip_count, eff_hud_gps_route_count,
      in.horizon_hud_ext.xp_total, in.horizon_hud_ext.driver_level,
      in.horizon_hud_ext.xp_next_level, in.horizon_hud_ext.skill_bank,
      in.horizon_hud_ext.bucket_list_active ? "true" : "false");
  js += b;
  AppendEscapedJsonString(js, in.horizon_hud_ext.road_trip_dest);
  js += ",\n    \"satnav_prompt\": ";
  AppendEscapedJsonString(js, in.horizon_hud_ext.satnav_prompt);
  auto append_ai_blips = [&]() {
    js += "[";
    if (!hud_suppressed_3d_compare && in.hud_blips && in.hud_blip_count > 0u) {
      uint32_t emitted = 0u;
      for (uint32_t i = 0u; i < in.hud_blip_count && emitted < 32u; ++i) {
        const auto& bl = in.hud_blips[i];
        if (bl.kind > 2u) continue;  // 0=traffic/AI, 1=race opponent, 2=race leader
        if (emitted++) js += ",";
        js += "\n      {\"kind\": " + std::to_string(unsigned(bl.kind)) + ", \"world_x\": ";
        AppendFloatVal(js, bl.world_x);
        js += ", \"world_z\": ";
        AppendFloatVal(js, bl.world_z);
        js += ", \"label\": ";
        AppendEscapedJsonString(js, bl.label);
        js += "}";
      }
    }
    js += "\n    ]";
  };
  js += ",\n    \"minimap_ai_blips\": ";
  append_ai_blips();
  js += ",\n    \"ai_blips\": ";
  append_ai_blips();
  js += "\n  }\n}\n";

  bool ok = true;
  {
    std::ofstream ofs(bundle_dir / "guest_state.json", std::ios::binary | std::ios::trunc);
    ofs.write(js.data(), static_cast<std::streamsize>(js.size()));
    if (!ofs.good()) ok = false;
  }

  // 2. bundle_meta.json
  const bool xenos_exists = std::filesystem::exists(bundle_dir / "xenos.fh1frame", ec);
  const uint64_t xenos_bytes =
      xenos_exists ? std::filesystem::file_size(bundle_dir / "xenos.fh1frame", ec) : 0u;
  const bool depth_exists = std::filesystem::exists(bundle_dir / "native_depth.f32", ec);
  const bool gpu_rec_off = (rex::cvar::GetFlagByName("gpu_record_thread") == "false");

  std::string meta;
  meta.reserve(1024u);
  meta += "{\n  \"schema_version\": 1,\n  \"game\": \"fh2\",\n  \"bundle_label\": ";
  AppendEscapedJsonString(meta, label.c_str());
  std::snprintf(b, sizeof(b),
                ",\n  \"frame_seq\": %llu,\n  \"strict_retail_requested\": %s,\n"
                "  \"compare_mode\": %u,\n  \"render_w\": %u,\n  \"render_h\": %u,\n"
                "  \"gpu_record_thread_off\": %s,\n  \"xenos_dump_present\": %s,\n"
                "  \"xenos_dump_bytes\": %llu,\n  \"native_manifest_ok\": %s,\n"
                "  \"native_depth_present\": %s,\n  \"native_err\": ",
                static_cast<unsigned long long>(in.frame_seq),
                IsParityStrictRetailEnabled() ? "true" : "false", in.compare_mode, in.render_w,
                in.render_h, gpu_rec_off ? "true" : "false", xenos_exists ? "true" : "false",
                static_cast<unsigned long long>(xenos_bytes), native_manifest_ok ? "true" : "false",
                depth_exists ? "true" : "false");
  meta += b;
  AppendEscapedJsonString(meta, native_err.c_str());
  meta += "\n}\n";

  {
    std::ofstream ofs(bundle_dir / "bundle_meta.json", std::ios::binary | std::ios::trunc);
    ofs.write(meta.data(), static_cast<std::streamsize>(meta.size()));
    if (!ofs.good()) ok = false;
  }

  REXLOG_INFO(
      "ParityBundle: wrote '{}' frame_seq={} xenos_dump={} ({} bytes) native_manifest={} depth={}",
      label, in.frame_seq, xenos_exists, xenos_bytes, native_manifest_ok, depth_exists);
  return ok;
}

void AppendTemporalTraceRow(const GuestParityBundleInput& in,
                            const ShiftParityManifestSummary& s) {
  const std::string path_str = REXCVAR_GET(lavender_parity_trace_path);
  if (path_str.empty()) return;

  auto& st = ParityState();
  std::lock_guard<std::mutex> lock(st.trace_mutex);
  if (st.open_trace_path != path_str || !st.trace_ofs.is_open()) {
    st.trace_ofs.close();
    const std::filesystem::path p(path_str);
    std::error_code ec;
    if (p.has_parent_path()) std::filesystem::create_directories(p.parent_path(), ec);
    st.trace_ofs.open(p, std::ios::binary | std::ios::app);
    st.open_trace_path = path_str;
  }
  if (!st.trace_ofs.is_open()) return;

  double player_pos[3]{0.0, 0.0, 0.0};
  if (in.cars && in.car_count > 0u) {
    player_pos[0] = in.cars[0].position[0];
    player_pos[1] = in.cars[0].position[1];
    player_pos[2] = in.cars[0].position[2];
    for (uint32_t i = 0; i < in.car_count; ++i) {
      if (in.cars[i].is_player) {
        player_pos[0] = in.cars[i].position[0];
        player_pos[1] = in.cars[i].position[1];
        player_pos[2] = in.cars[i].position[2];
        break;
      }
    }
  }

  std::string line;
  line.reserve(1024u);
  char b[1024];
  std::snprintf(
      b, sizeof(b),
      "{\"frame_seq\":%llu,\"game_mode\":%u,\"track_id\":%u,\"camera_mode\":%u,"
      "\"paused\":%s,\"showroom\":%s,\"tod_sec\":%.3f,\"car_count\":%u,"
      "\"crowd_guest\":%u,\"crowd_native\":%u,\"anim_guest\":%u,"
      "\"particles_guest\":%u,\"particles_native\":%u,"
      "\"hidden_oids\":%u,\"hidden_oids_hash\":%llu,"
      "\"world_chunks\":%u,\"resident_draws\":%u,\"draws_drawn\":%u,\"trees_drawn\":%u,"
      "\"placeholder_white_draws\":%u,\"layer_fallback_draws\":%u,\"upload_queue_pending\":%u,"
      "\"streaming_active\":%u,\"adapted_luminance\":%.6g,\"auth_lighting\":%u,"
      "\"emissive_threshold\":%.6g,\"lightmap_gain\":%.6g,\"strict_retail_clean\":%u,"
      "\"eye\":",
      static_cast<unsigned long long>(in.frame_seq), in.game_mode, in.track_id, in.camera_mode,
      in.is_paused ? "true" : "false", in.is_showroom ? "true" : "false", in.time_of_day_sec,
      in.car_count, in.crowd_spectator_count, s.crowd_spectators, in.animated_object_count,
      in.particle_count, s.live_particles, in.hidden_world_oid_count,
      static_cast<unsigned long long>(in.hidden_world_oids_hash), s.world_chunks, s.resident_draws,
      s.draws_drawn, s.trees_drawn, s.placeholder_white_draws, s.layer_fallback_draws,
      s.upload_queue_pending, unsigned(s.streaming_active), s.adapted_luminance,
      unsigned(s.auth_lighting_active), s.emissive_threshold, s.lightmap_gain,
      unsigned(s.strict_retail_clean));
  line += b;
  AppendDoubleArray(line, in.eye_d, 3);
  line += ",\"player_pos\":";
  AppendDoubleArray(line, player_pos, 3);
  line += ",\"sun_color\":";
  AppendFloatArray(line, s.sun_color, 3);
  line += ",\"amb_color\":";
  AppendFloatArray(line, s.amb_color, 3);
  line += "}\n";

  st.trace_ofs.write(line.data(), static_cast<std::streamsize>(line.size()));
  st.trace_ofs.flush();
}

#endif  // LAVENDER_SHIFT_HAS_FORZATECH_RENDER

}  // namespace lavender_shift::native_renderer::forzatech_bridge
