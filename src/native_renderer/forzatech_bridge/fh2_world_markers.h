#pragma once

#include "native_renderer/forzatech_bridge/fh2_hud_l6.h"
#include <shift/forzatech_title_types.h>

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string_view>

namespace lavender_shift::native_renderer::forzatech_bridge {

// Verified Xbox 360 Forza Horizon 2 TU2 (4D530AA4) 3D World Event Marker & Balloon layout.
// Every vtable and offset below is traced directly from TU2 PPC codegen:
//   - CActivity::Show  (slot 19, 0x82A1AD68): sets act+8 = 1, calls act->vt[+84] -> sub_82A1C400(m, 1)
//   - CActivity::Hide  (slot 20, 0x82A1ADB8): sets act+8 = 0, calls act->vt[+84] -> sub_82A1C400(m, 0)
//   - ActivityDestination / CActivityPRStunt slot 21 (+84, 0x82FEB648): returns *(u32*)(act + 60)
//   - sub_82A1C400: stb r4, 40(r3) (marker visibility byte at marker_obj + 40)
//   - sub_82A4FD18: lbz r11, 44(r11) (marker completed/done flag at marker_obj + 44)
//   - CActivity world position: float[3] at act + 112 / 116 / 120
//   - Anthem retail shaders in tracks/Anthem/bin.zip:
//     shaders/track/Sumo_Marker.fxobj, Sumo_Marker_2.fxobj, Sumo_Marker_States.fxobj
//   - Anthem retail hot-air balloons: ParticleEmitters.xml AMB_Balloons_* emitters
//     (21 static/ambient low-emission instances in Ribbon_00/ParticleEmitters.xml).
struct Fh2WorldMarkerLayout {
  static constexpr uint32_t kActivityShowAddr = 0x82A1AD68u;
  static constexpr uint32_t kActivityHideAddr = 0x82A1ADB8u;
  static constexpr uint32_t kActivityGetMarkerObjAddr = 0x82FEB648u;
  static constexpr uint32_t kActivitySetMarkerVisibleAddr = 0x82A1C400u;

  static constexpr uint32_t kActivityVisibleOfs = 8u;         // u8 shown/visible
  static constexpr uint32_t kActivityActiveOfs = 9u;          // u8 active
  static constexpr uint32_t kActivityMapRegisteredOfs = 46u;  // u8 registered on map/HUD
  static constexpr uint32_t kActivityStateOfs = 56u;          // u32 mission state enum (0..7)
  static constexpr uint32_t kActivityMarkerObjOfs = 60u;      // marker state sub-object ptr
  static constexpr uint32_t kActivityPosXOfs = 112u;          // f32 world X
  static constexpr uint32_t kActivityPosYOfs = 116u;          // f32 world Y
  static constexpr uint32_t kActivityPosZOfs = 120u;          // f32 world Z

  static constexpr uint32_t kMarkerObjVisibleOfs = 40u;       // u8 marker visible (sub_82A1C400)
  static constexpr uint32_t kMarkerObjCompletedOfs = 44u;     // u8 marker completed (sub_82A4FD18)

  static constexpr double kDefaultMaxDistMeters = 1200.0;
};

enum Fh2WorldMarkerKind : uint8_t {
  FH2_WORLD_MARKER_NONE = 0u,
  FH2_WORLD_MARKER_HUB = 1u,          // Pink (H) Horizon Hub / Festival Destination
  FH2_WORLD_MARKER_RACE = 2u,         // Blue Road Trip / Career / Street Race event pin
  FH2_WORLD_MARKER_BUCKET_LIST = 3u,  // Bucket List challenge pin
  FH2_WORLD_MARKER_GARAGE = 4u,       // Autoshow / Paintshop / Workshop / Car Club
  FH2_WORLD_MARKER_SPEED = 5u,        // Yellow Speed Trap / Speed Zone / PR Stunt
  FH2_WORLD_MARKER_BARN_FIND = 6u,    // Barn Find / Bonus Board
};

struct Fh2WorldMarker {
  double world_pos[3]{};
  uint32_t vtable = 0u;
  uint32_t color_rgba = 0u;
  uint32_t state = 0u;
  float stem_height_m = 24.0f;
  uint8_t marker_kind = FH2_WORLD_MARKER_NONE;
  uint8_t poi_icon_id = 0xFFu;
  uint8_t is_visible = 0u;
  uint8_t is_active = 0u;
  uint8_t is_completed = 0u;
  uint8_t pad[3]{};
};

// Zero-heuristic TU2 CActivity* -> 3D World Marker classification & visibility filter.
// Strictly uses verified RTTI vtables and TU2 CActivity visibility flags (no substring matching!).
// Returns false if the activity has an unknown vtable, invalid/origin position, is hidden,
// or is outside max_dist_m of player_pos.
inline bool DecodeFh2WorldMarker(uint32_t vtable, const float raw_pos[3], uint8_t act_visible,
                                 uint8_t act_active, uint32_t act_state, bool has_marker_obj,
                                 uint8_t marker_visible, uint8_t marker_completed,
                                 const double player_pos[3], double max_dist_m,
                                 Fh2WorldMarker& out) {
  out = {};
  if (!raw_pos || !player_pos || !std::isfinite(max_dist_m) || max_dist_m <= 0.0) return false;
  if (!std::isfinite(raw_pos[0]) || !std::isfinite(raw_pos[1]) || !std::isfinite(raw_pos[2])) {
    return false;
  }
  if (std::fabs(raw_pos[0]) < 1e-2f && std::fabs(raw_pos[2]) < 1e-2f) return false;
  if (std::fabs(raw_pos[0]) > 50000.0f || std::fabs(raw_pos[1]) > 5000.0f ||
      std::fabs(raw_pos[2]) > 50000.0f) {
    return false;
  }

  // Enforce authoritative TU2 visibility: act+8==0 or marker_obj+40==0 means hidden!
  if (act_visible == 0u) return false;
  if (has_marker_obj && marker_visible == 0u) return false;

  uint8_t poi_icon = 0xFFu;
  uint32_t poi_col = 0u;
  bool skip_prompt = false;
  if (!ClassifyFh2ActivityVtable(vtable, poi_icon, poi_col, skip_prompt)) return false;

  // Map verified RTTI vtable to 3D Sumo_Marker kind and retail stem height.
  // Festival Hub stem height 27.7 m is verified from live Xenos tod_noon oracle projection
  // of sisteron_destination_hub (-4254.51, 67.834, -1727.37) at dist=108.46 m (head center
  // projects to y=74.9 px matching Xenos pin center y=74.5 px within 0.4 px; Sumo_Marker.fxobj
  // VS 07800d79da19 c255=(0.0002, 0, 2048, 19)).
  uint8_t kind = FH2_WORLD_MARKER_NONE;
  float stem_h = 20.0f;
  switch (vtable) {
    case Fh2HudL6Layout::kVtActDestination0:
    case Fh2HudL6Layout::kVtActDestination1:
    case Fh2HudL6Layout::kVtActDestinationArea:
    case Fh2HudL6Layout::kVtActFestivalLocation:
    case Fh2HudL6Layout::kVtActFestivalEntrance:
      kind = FH2_WORLD_MARKER_HUB;
      stem_h = 27.7f;
      break;
    case Fh2HudL6Layout::kVtActRaceActivation:
    case Fh2HudL6Layout::kVtActRaceCentral:
    case Fh2HudL6Layout::kVtActStreetRaceHub:
    case Fh2HudL6Layout::kVtActCareerEventActivation:
      kind = FH2_WORLD_MARKER_RACE;
      stem_h = 20.0f;
      break;
    case Fh2HudL6Layout::kVtActBucketlist0:
    case Fh2HudL6Layout::kVtActBucketlist1:
      kind = FH2_WORLD_MARKER_BUCKET_LIST;
      stem_h = 18.0f;
      break;
    case Fh2HudL6Layout::kVtActAutoshow:
    case Fh2HudL6Layout::kVtActPaintshop:
    case Fh2HudL6Layout::kVtActWorkshop:
    case Fh2HudL6Layout::kVtActCarClub:
      kind = FH2_WORLD_MARKER_GARAGE;
      stem_h = 22.0f;
      break;
    case Fh2HudL6Layout::kVtActSpeedCamera0:
    case Fh2HudL6Layout::kVtActSpeedCamera1:
    case Fh2HudL6Layout::kVtActSpeedStunt:
    case Fh2HudL6Layout::kVtActAverageSpeed:
    case Fh2HudL6Layout::kVtActSpeedZone:
    case Fh2HudL6Layout::kVtActRivalsAvgSpeedFest:
    case Fh2HudL6Layout::kVtActRivalsAvgSpeedFree:
    case Fh2HudL6Layout::kVtActPRStunt:
      kind = FH2_WORLD_MARKER_SPEED;
      stem_h = 16.0f;
      break;
    case Fh2HudL6Layout::kVtActBarnFind:
    case Fh2HudL6Layout::kVtActFlyers0:
    case Fh2HudL6Layout::kVtActFlyers1:
      kind = FH2_WORLD_MARKER_BARN_FIND;
      stem_h = 14.0f;
      break;
    default:
      return false;
  }

  const double dx = double(raw_pos[0]) - player_pos[0];
  const double dz = double(raw_pos[2]) - player_pos[2];
  if (dx * dx + dz * dz > max_dist_m * max_dist_m) return false;

  out.world_pos[0] = double(raw_pos[0]);
  out.world_pos[1] = double(raw_pos[1]);
  out.world_pos[2] = double(raw_pos[2]);
  out.vtable = vtable;
  out.color_rgba = poi_col;
  out.state = act_state;
  out.stem_height_m = stem_h;
  out.marker_kind = kind;
  out.poi_icon_id = poi_icon;
  out.is_visible = 1u;
  out.is_active = (act_active != 0u) ? 1u : 0u;
  out.is_completed = (has_marker_obj && marker_completed != 0u) ? 1u : 0u;
  return true;
}

// Identify Anthem's retail hot-air balloon particle emitters from Ribbon_00/ParticleEmitters.xml
// ("AMB_Balloons_Static_Low_Emission_*", 21 instances).
inline bool IsFh2AnthemBalloonEmitterName(std::string_view effect_name) {
  return effect_name.rfind("AMB_Balloons", 0) == 0 ||
         effect_name.find("_AMB_Balloons_") != std::string_view::npos;
}

// Convert decoded FH2 TU2 Fh2WorldMarker into Render ABI v27 ShiftWorldMarkerState.
// Uses retail Sumo_Marker default linear colors (color_rgba=0) for canonical kinds (1..4)
// and swaps 0xAARRGGBB -> 0xRRGGBBAA for generic/garage pins so channels never scramble.
inline ShiftWorldMarkerState ConvertFh2WorldMarkerToAbi(const Fh2WorldMarker& wm) {
  ShiftWorldMarkerState out{};
  out.pos[0] = wm.world_pos[0];
  out.pos[1] = wm.world_pos[1];
  out.pos[2] = wm.world_pos[2];
  out.stem_height_m = wm.stem_height_m;
  out.poi_icon_id = wm.poi_icon_id;
  out.is_completed = wm.is_completed;
  // ShiftWorldMarkerState::is_active gates 3D billboard visibility in append_world_marker_pins().
  // In FH2 TU2, act+8 / marker_obj+40 (wm.is_visible) is the authoritative 3D pin visibility flag,
  // whereas act+9 (wm.is_active) stays 0 until the player enters the activity trigger zone.
  out.is_active = wm.is_visible;
  switch (wm.marker_kind) {
    case FH2_WORLD_MARKER_HUB:
      out.kind = 1u;  // Festival Hub (H) -> exact retail c1=(0.898, 0.200, 0.4156)
      out.color_rgba = 0u;
      break;
    case FH2_WORLD_MARKER_RACE:
      out.kind = 2u;  // Race event pin
      out.color_rgba = 0u;
      break;
    case FH2_WORLD_MARKER_SPEED:
    case FH2_WORLD_MARKER_BARN_FIND:
      out.kind = 3u;  // Yellow XP / Speed / Bonus pin
      out.color_rgba = 0u;
      break;
    case FH2_WORLD_MARKER_BUCKET_LIST:
      out.kind = 4u;  // Bucket List pin
      out.color_rgba = 0u;
      break;
    default:
      out.kind = 0u;  // Generic / Garage pin: convert 0xAARRGGBB -> 0xRRGGBBAA
      out.color_rgba =
          ((wm.color_rgba & 0x00FFFFFFu) << 8u) | ((wm.color_rgba >> 24u) & 0xFFu);
      break;
  }
  return out;
}

}  // namespace lavender_shift::native_renderer::forzatech_bridge
