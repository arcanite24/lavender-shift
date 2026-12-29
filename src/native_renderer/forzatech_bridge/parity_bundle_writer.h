#pragma once

#include <cstdint>
#include <filesystem>
#include <string>

#if defined(LAVENDER_SHIFT_HAS_FORZATECH_RENDER) && LAVENDER_SHIFT_HAS_FORZATECH_RENDER
#include "native_renderer/forzatech_bridge/fh2_world_markers.h"
#include <shift/forzatech_render_api.h>
#endif

namespace lavender_shift::native_renderer::forzatech_bridge {

#if defined(LAVENDER_SHIFT_HAS_FORZATECH_RENDER) && LAVENDER_SHIFT_HAS_FORZATECH_RENDER

struct GuestParityBundleInput {
  uint64_t frame_seq = 0u;
  uint32_t track_id = 0u;
  uint32_t game_mode = 0u;
  uint32_t camera_mode = 0u;
  uint32_t frame_flags = 0u;
  uint32_t compare_mode = 0u;
  uint32_t render_w = 0u;
  uint32_t render_h = 0u;
  bool valid_3d = false;
  bool is_paused = false;
  bool is_rewinding = false;
  bool is_showroom = false;
  bool race_started = false;
  bool pure_driving_stage4 = false;
  float time_of_day_sec = 0.0f;
  float real_time_sec = 0.0f;
  float tunnel_blend = 0.0f;
  float near_plane = 0.25f;
  float far_plane = 20000.0f;
  float fov_y = 1.0f;
  float proj00 = 1.0f;
  float proj11 = -1.0f;
  double view_proj_d[16]{};
  double eye_d[3]{};
  uint32_t car_count = 0u;
  const ShiftCarState* cars = nullptr;
  uint32_t animated_object_count = 0u;
  const ShiftAnimatedObjectState* animated_objects = nullptr;
  uint32_t anim_bone_count = 0u;
  uint32_t crowd_spectator_count = 0u;
  uint64_t crowd_layout_hash = 0u;
  uint32_t skid_quad_count = 0u;
  uint64_t skid_layout_hash = 0u;
  uint32_t particle_emitter_count = 0u;
  const ShiftParticleEmitterState* particle_emitters = nullptr;
  uint32_t particle_count = 0u;
  const ShiftParticleState* particles = nullptr;
  uint64_t particle_layout_hash = 0u;
  uint32_t smashable_body_count = 0u;
  uint32_t hidden_world_object_count = 0u;
  uint32_t hidden_world_oid_count = 0u;
  uint64_t hidden_world_oids_hash = 0u;
  const uint32_t* hidden_world_oids = nullptr;
  uint32_t pvs_oid_total = 0u;
  uint32_t pvs_visible_count = 0u;
  uint32_t pvs_route_tag_count = 0u;
  uint32_t raceline_vertex_count = 0u;
  uint32_t raceline_total_nodes = 0u;
  bool guest_smashables_authoritative = false;
  ShiftAuthLightingState auth_lighting{};
  float auth_c216[4]{};
  float auth_c222[4]{};
  float auth_c223[4]{};
  float auth_c247[4]{};
  bool has_auth_constant_bank = false;
  ShiftDrivingHudState hud{};
  ShiftHorizonHudExt horizon_hud_ext{};
  uint32_t hud_blip_count = 0u;
  const ShiftMinimapBlip* hud_blips = nullptr;
  uint32_t hud_gps_route_count = 0u;
  uint32_t world_marker_count = 0u;
  const Fh2WorldMarker* world_markers = nullptr;
  uint8_t wristband_tier = 0u;
};

void ApplyStrictRetailGraphics(ShiftNativeGraphicsDesc& desc);
bool WriteGuestParityBundleFiles(const std::filesystem::path& bundle_dir,
                                 const std::string& label,
                                 const GuestParityBundleInput& in,
                                 bool native_manifest_ok,
                                 const std::string& native_err);
void AppendTemporalTraceRow(const GuestParityBundleInput& in,
                            const ShiftParityManifestSummary& summary);

#endif  // LAVENDER_SHIFT_HAS_FORZATECH_RENDER

bool IsParityStrictRetailEnabled();
bool IsParityBundleConfigured();
bool IsParityTraceEnabled();
void RequestNamedParityBundle(std::string name);
bool ShouldForceLockstepForParity(uint64_t seq);
void OnVdSwapParity(uint64_t seq, bool valid_3d, bool already_lockstep);
bool ConsumePendingBundleDir(uint64_t seq, std::filesystem::path& out_dir, std::string& out_label);

}  // namespace lavender_shift::native_renderer::forzatech_bridge
