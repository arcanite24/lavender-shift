#pragma once

#include <shift/forzatech_audio_api.h>
#include <shift/forzatech_render_api.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string_view>

namespace lavender_shift::native_audio {

// Verified Xbox 360 Forza Horizon 2 TU2 (4D530AA4) Audio, Mixer Dynamics (10x22),
// RadioSystem (3 player + Radio4_Silent + 5 3D PA feeds), and Category Isolation layouts.
// Every address, vtable, and offset is verified from TU2 PPC codegen + Ghidra RTTI.
struct Fh2AudioL7Layout {
  // Verified TU2 audio vtables and routines.
  static constexpr uint32_t kAudioManagerGlobal = 0x83427810u;     // *(u32*) -> CAudioManager* (sub_82A86D80)
  static constexpr uint32_t kAudioManagerVtable = 0x8200F7C4u;
  static constexpr uint32_t kAudioManagerDeferredVtable = 0x8200E728u;
  static constexpr uint32_t kAudioEngineVtable = 0x82149284u;
  static constexpr uint32_t kAudioDynamicsVtable = 0x82149674u;
  static constexpr uint32_t kCollisionAudioVtable = 0x8214B774u;
  static constexpr uint32_t kCollisionAudioSlot9Func = 0x82D5B560u;   // vehicle/world collision impact
  static constexpr uint32_t kCollisionAudioSlot16Func = 0x82D5BD68u;  // smashable/world impact
  static constexpr uint32_t kCarUpdateAudioFunc = 0x82505670u;        // CCar::UpdateAudio
  static constexpr uint32_t kCarDynamicsEngineTorqueFunc = 0x82EAEC40u;  // lfs f1, 396(r3)
  static constexpr uint32_t kRadioSystemVtable = 0x8214BA94u;
  static constexpr uint32_t kRadioSongVtable = 0x8214BA38u;          // CRadioSong (sub_82D5D0B8/sub_82D5D158)
  static constexpr uint32_t kRadioSet3dSourceFunc = 0x82D5C840u;      // slot 41 (+164) -> +608
  static constexpr uint32_t kRadioSet3dListenerFunc = 0x82D5C870u;    // slot 42 (+168) -> +640
  static constexpr uint32_t kRadioSetIs3dStationFunc = 0x82D5F8F8u;   // slot 43 (+172) -> +564

  static constexpr uint32_t kCarAudioPtrOfs = 11672u;                 // 0x2D98 CCar -> ICarAudio*
  static constexpr uint32_t kCarDynamicsEngineTorqueOfs = 396u;       // ICarDynamics + 396 f32 engine_torque

  static constexpr uint32_t kSwitchSnapshotFunc = 0x82D34400u;     // CAudioDynamics::SwitchSnapshot
  static constexpr uint32_t kSetCategoryVolumeFunc = 0x82D34798u;  // CAudioDynamics::SetCategoryVolume
  static constexpr uint32_t kAudioDynamicsResetFunc = 0x82D3BBB8u; // Resets 10x22 gain matrix
  static constexpr uint32_t kRadioSystemInitFunc = 0x82D64EF8u;    // Resolves Radio4_Silent -> +168/+176

  // Verified TU2 CAudioDynamics 10x22 matrix & snapshot table offsets.
  static constexpr uint32_t kCategoryCount = 22u;
  static constexpr uint32_t kGroupCount = 10u;
  static constexpr uint32_t kGroupStride = 88u;             // 22 * sizeof(float)
  static constexpr uint32_t kMatrixBaseOfs = 8u;            // mixer + 8 + group * 88 + cat * 4
  static constexpr uint32_t kSnapshotCount = 44u;
  static constexpr uint32_t kSnapshotStride = 0x214u;
  static constexpr uint32_t kTableInMixerOfs = 1548u;
  static constexpr uint32_t kCurrentByGroupOfs = 24968u;    // int32_t[10] active snapshot IDs

  // Verified TU2 CAudioManager -> CRadioSystem* offsets.
  static constexpr uint32_t kRadioSystemInAudioMgrOfs = 52u;
  static constexpr uint32_t kRadioStationMapHeadOfs = 8u;   // std::map<string, CRadioStation*> _Myhead
  static constexpr uint32_t kRadioStationMapSizeOfs = 12u;  // std::map _Mysize (9 stations)
  static constexpr uint32_t kRadioNodeLeftOfs = 0u;
  static constexpr uint32_t kRadioNodeParentOfs = 4u;
  static constexpr uint32_t kRadioNodeRightOfs = 8u;
  static constexpr uint32_t kRadioNodeStationPtrOfs = 40u;  // CRadioStation* (sub_82D64EF8 / sub_82D5DC18)
  static constexpr uint32_t kRadioNodeIsNilOfs = 45u;       // RB-tree sentinel flag (sub_82FC1270)
  static constexpr uint32_t kRadioSystemStartPosMsOfs = 100u;         // u32 start/seek ms (sub_82D5F288 -> sub_83072030)
  static constexpr uint32_t kRadioSystemPlayingSongPtrOfs = 104u;     // CRadioSong* on voice +52 (sub_82D5F288)
  static constexpr uint32_t kRadioCurStationPtrOfs = 160u;  // CRadioStation* (sub_82D64EF8 / sub_82D60240)
  static constexpr uint32_t kRadioCurStationOfs = 164u;
  static constexpr uint32_t kRadioOffIndexOfs = 168u;       // Radio4_Silent == 3
  static constexpr uint32_t kRadioFirst3dPaOfs = 176u;      // off_index + 1 == 4
  static constexpr uint32_t kRadioSystemActiveEventSongPtrOfs = 192u; // CRadioSong* active event (sub_82D5F288)
  static constexpr uint32_t kRadioSystemActiveMusicSongPtrOfs = 196u; // CRadioSong* player music (sub_82D5F288)
  static constexpr uint32_t kRadioActiveTrackPtrOfs = 296u; // Interstitial/DJ CRadioTrack* (sub_82D60240 / sub_82D60E18)
  static constexpr uint32_t kRadioTrackSelectorOfs = 360u;  // region/track selector (sub_82D60240)
  static constexpr uint32_t kRadioSystemClockSecOfs = 720u; // f32 running radio clock (s, sub_82D61A98 / sub_82D60F50)
  static constexpr uint32_t kRadioStationMusicPlaylistOfs = 84u;      // CRadioSong RB-tree (sub_82D5F218 / sub_82D5D7E0)
  static constexpr uint32_t kRadioStationStartOffsetSecOfs = 292u;    // f32 start_pos_ms*0.001f (sub_82D5F288)
  static constexpr uint32_t kRadioStationStartClockSecOfs = 296u;     // f32 clock_720 at start (sub_82D5F288)
  static constexpr uint32_t kRadioStationSelectedSongPtrOfs = 300u;   // CRadioSong* selected (sub_82D5D7E0)
  static constexpr uint32_t kRadioStationOffTrackPtrOfs = 304u;       // off-station track* (sub_82D5DDF8)
  static constexpr uint32_t kRadioStationActiveSongPtrOfs = 308u;     // CRadioSong* started (sub_82D5F288)
  static constexpr uint32_t kRadioSongKeyOfs = 60u;         // CRadioSong+60 BE std::string fmodname (sub_82D5F150)
  static constexpr uint32_t kRadioSongEndMsOfs = 104u;      // CRadioSong+104 f32 end/duration ms (sub_82D5F150)
  static constexpr uint32_t kRadioSongStartMsOfs = 108u;    // CRadioSong+108 f32 start ms (sub_82D5F150)
  static constexpr uint32_t kRadioSongLoopEndMsOfs = 112u;  // CRadioSong+112 f32 loop end ms (sub_82D5F150)
  static constexpr uint32_t kRadioSongSubsoundIdOfs = 120u; // CRadioSong+120 u32 FMOD index (sub_82D5F150)
  static constexpr uint32_t kRadioTrackKeyOfs = 8u;         // Interstitial CRadioTrack+8 BE std::string (sub_82D5FB30)
  static constexpr uint32_t kRadioTrackIdOfs = 36u;         // Interstitial CRadioTrack+36 track_id (sub_82D5D440)
  static constexpr uint32_t kRadioHudInfoGlobal = 0x8344C7F8u;  // g_radio_hud_info (sub_8295C438)
  static constexpr uint32_t kRadioHudInfoTrackOfs = 32u;        // BE MSVC std::string title
  static constexpr uint32_t kRadioHudInfoStationOfs = 88u;      // int32_t station_index
  static constexpr uint32_t kRadioIs3dStationOfs = 564u;    // u32 nonzero when 3D PA active (sub_82D5F8F8)
  static constexpr uint32_t kRadio3dSourcePosOfs = 608u;    // float[4] live PA speaker world pos (sub_82D5C840)
  static constexpr uint32_t kRadio3dSourceMinDistOfs = 624u;// f32 min attenuation dist (sub_8251C408)
  static constexpr uint32_t kRadio3dSourceMaxDistOfs = 628u;// f32 max attenuation dist (sub_8251C408)
  static constexpr uint32_t kRadio3dListenerPosOfs = 640u;  // float[4] live 3D listener pos (sub_82D5C870)

  // Verified TU2 RadioSystem.xml station indices (9 total: 0..2 player, 3 silent, 4..8 3D PA).
  static constexpr int32_t kRadioStationCount = 9;
  static constexpr int32_t kRadioOffIndex = 3;              // Radio4_Silent (NOT FH1's 7!)
  static constexpr int32_t kRadio3dPaFirst = 4;             // Radio5_3d_PreRace
  static constexpr int32_t kRadio3dPaLast = 8;              // Radio9_3d_Streetrace

  // Verified TU2 AudioMixerSnapshots.xml category indices (0..21).
  static constexpr uint32_t kCatFocusCar = 0u;
  static constexpr uint32_t kCatOppCar = 1u;
  static constexpr uint32_t kCatCarWind = 8u;
  static constexpr uint32_t kCatTire = 9u;
  static constexpr uint32_t kCatAmbience = 11u;
  static constexpr uint32_t kCatGameMusic = 13u;
  static constexpr uint32_t kCatHomespaceMusic = 15u;
  static constexpr uint32_t kCatGameUi = 17u;               // Retail FMOD owned
  static constexpr uint32_t kCatVoiceOver = 18u;            // Retail FMOD owned
  static constexpr uint32_t kCatSatNav = 19u;               // Retail FMOD owned
  static constexpr uint32_t kCatDjModifier = 20u;           // Native audio owned
  static constexpr uint32_t kCatRallyCoDriver = 21u;        // Retail FMOD owned
};

// Categories 0..16 + 20 are rendered by shift_forzatech_audio.dll and muted on guest FMOD
// during active driving; 17=GameUI, 18=VO, 19=SatNav, 21=RallyCoDriver stay on retail FMOD.
inline bool ShouldIsolateGuestAudioCategory(uint32_t category) {
  if (category >= Fh2AudioL7Layout::kCategoryCount) return false;
  return category != Fh2AudioL7Layout::kCatGameUi &&
         category != Fh2AudioL7Layout::kCatVoiceOver &&
         category != Fh2AudioL7Layout::kCatSatNav &&
         category != Fh2AudioL7Layout::kCatRallyCoDriver;
}

// Multiply the live 10x22 TU2 CAudioDynamics gain matrix into 22 effective category gains.
// Fails loudly on non-finite, negative, or out-of-range (> 4.0) matrix entries.
inline bool ComputeFh2AuthCategoryGains(const float matrix_10x22[220], float out_gains[22]) {
  if (!matrix_10x22 || !out_gains) return false;
  for (uint32_t c = 0u; c < Fh2AudioL7Layout::kCategoryCount; ++c) {
    float prod = 1.0f;
    for (uint32_t g = 0u; g < Fh2AudioL7Layout::kGroupCount; ++g) {
      const float v = matrix_10x22[g * Fh2AudioL7Layout::kCategoryCount + c];
      if (!std::isfinite(v) || v < 0.0f || v > 4.0f) return false;
      prod *= v;
    }
    if (!std::isfinite(prod) || prod < 0.0f) return false;
    out_gains[c] = std::min(prod, 1.0f);
  }
  return true;
}

// Build and strictly validate a ShiftAudioAuthMixDesc for Audio ABI v7 (22 cats x 10 groups).
inline bool BuildFh2AuthMixDesc(const float gains_22[22], const int32_t snaps_10[10],
                                uint32_t car_dsp_mode, ShiftAudioAuthMixDesc& out) {
  out = {};
  if (!gains_22 || !snaps_10 || car_dsp_mode > 3u) return false;
  for (uint32_t c = 0u; c < Fh2AudioL7Layout::kCategoryCount; ++c) {
    const float g = gains_22[c];
    if (!std::isfinite(g) || g < 0.0f || g > 4.0f) return false;
    out.category_gains[c] = std::min(g, 1.0f);
  }
  for (uint32_t g = 0u; g < Fh2AudioL7Layout::kGroupCount; ++g) {
    const int32_t sid = snaps_10[g];
    if (sid < -1 || sid >= 64) return false;
    out.group_snapshot_ids[g] = sid;
  }
  out.valid = 1u;
  out.category_count = SHIFT_AUDIO_CATEGORY_COUNT;  // 22
  out.group_count = SHIFT_AUDIO_GROUP_COUNT;        // 10
  out.car_dsp_mode = car_dsp_mode;
  return true;
}

// Enforce verified FH2 TU2 RadioSystem station semantics:
//   - off_idx MUST equal 3 (Radio4_Silent; rejects FH1's 7 or corrupt values)
//   - 0 = Radio1 (Horizon Pulse -> HUD 0), 1 = Radio2 (Bass Arena -> HUD 1), 2 = Radio3 (XS -> HUD 2)
//     (Wave 4 forzatech_hud_fh2.cpp maps 0=rs_pulse, 1=rs_bassarena, 2=rs_2eleven directly!)
//   - 3 = Radio4_Silent (is_off = true, is_3d_pa = false)
//   - 4..8 = Radio5_3d_PreRace..Radio9_3d_Streetrace (ACTIVE 3D PA feeds: is_off = false, is_3d_pa = true!)
inline bool ResolveFh2RadioStationPolicy(int32_t guest_st, int32_t off_idx,
                                         uint8_t& out_hud_station_id, bool& out_is_off,
                                         bool& out_is_3d_pa) {
  out_hud_station_id = 7u;
  out_is_off = true;
  out_is_3d_pa = false;
  if (off_idx != Fh2AudioL7Layout::kRadioOffIndex) return false;
  if (guest_st < 0 || guest_st >= Fh2AudioL7Layout::kRadioStationCount) return false;
  if (guest_st == off_idx) {
    out_hud_station_id = 7u;
    out_is_off = true;
    out_is_3d_pa = false;
    return true;
  }
  if (guest_st >= Fh2AudioL7Layout::kRadio3dPaFirst &&
      guest_st <= Fh2AudioL7Layout::kRadio3dPaLast) {
    out_hud_station_id = uint8_t(guest_st);
    out_is_off = false;
    out_is_3d_pa = true;
    return true;
  }
  out_hud_station_id = uint8_t(guest_st);
  out_is_off = false;
  out_is_3d_pa = false;
  return true;
}

// Map FH2 TU2 track IDs to retail audio world keys for shift_audio_set_world.
// Returns empty string for thumbnail/non-world tracks (302/303).
inline std::string_view ResolveFh2AudioWorldName(uint32_t track_id) {
  switch (track_id) {
    case 300u:
      return "uiautoshow";
    case 301u:
      return "uipaintshop";
    case 304u:
      return "uiworkshop";
    case 302u:
    case 303u:
      return {};
    default:
      return "anthem";
  }
}

// Single-authority guest-first radio HUD merger:
// When TU2 CHudInterfaceComponent (`hud_iface_valid == true`, AUTH_HUD) is live, retail Xenos
// creates CHudStatusRadio (0x82022680) after `delay_sec` (sub_8295C588) and keeps it in the
// status vector for the entire on-screen duration until Anark finishes hiding (sub_827A4528 ->
// sub_825C02E0). Therefore under AUTH_HUD:
//   - `hud.radio_popup_visible` is driven 100% strictly by `has_guest_radio_status` (NEVER OR'd
//     with `native_popup_visible`, which fired spurious boot `RADIO OFF` & early `HORIZON PULSE`
//     ghost toasts before TU2's `delay_sec` elapsed!).
//   - Live TU2 CHudStatusRadio track/artist/station ALWAYS take priority over native audio's
//     independent playlist clock.
// Only when `!hud_iface_valid` does native audio's popup timer act as a fallback.
inline bool MergeFh2RadioHudState(bool hud_iface_valid, bool has_guest_radio_status,
                                  int32_t guest_status_station, const char* guest_track,
                                  const char* guest_artist, int32_t guest_radio_st,
                                  int32_t guest_off_idx, bool has_native_snap, int32_t native_st,
                                  bool native_off, bool native_popup_visible,
                                  float native_popup_alpha, const char* native_track,
                                  const char* native_artist, ShiftDrivingHudState& hud) {
  const bool have_guest_str =
      has_guest_radio_status &&
      ((guest_track && guest_track[0] != '\0') || (guest_artist && guest_artist[0] != '\0'));

  uint8_t hud_st = 7u;
  bool is_off = true;
  bool is_3d_pa = false;
  bool have_station = false;

  if (has_guest_radio_status &&
      ResolveFh2RadioStationPolicy(guest_status_station, Fh2AudioL7Layout::kRadioOffIndex, hud_st,
                                   is_off, is_3d_pa)) {
    have_station = true;
  } else if (ResolveFh2RadioStationPolicy(guest_radio_st, guest_off_idx, hud_st, is_off,
                                          is_3d_pa)) {
    have_station = true;
  } else if (has_native_snap &&
             ResolveFh2RadioStationPolicy(native_st, Fh2AudioL7Layout::kRadioOffIndex, hud_st,
                                          is_off, is_3d_pa)) {
    is_off = is_off || native_off;
    have_station = true;
  }

  if (!have_station) return false;

  hud.radio_station_id = is_off ? 7u : hud_st;
  hud.radio_off = is_off ? 1u : 0u;
  hud.radio_popup_visible = 0u;
  hud.radio_popup_alpha = 0.0f;
  if (hud_iface_valid) {
    if (has_guest_radio_status) {
      hud.radio_popup_visible = 1u;
      hud.radio_popup_alpha = 1.0f;
    }
  } else if (has_guest_radio_status) {
    hud.radio_popup_visible = 1u;
    hud.radio_popup_alpha = 1.0f;
  } else if (has_native_snap && native_popup_visible) {
    hud.radio_popup_visible = 1u;
    hud.radio_popup_alpha = std::clamp(native_popup_alpha, 0.0f, 1.0f);
  }

  if (have_guest_str && !is_off) {
    std::snprintf(hud.radio_track, sizeof(hud.radio_track), "%s", guest_track ? guest_track : "");
    std::snprintf(hud.radio_artist, sizeof(hud.radio_artist), "%s",
                  guest_artist ? guest_artist : "");
  } else if (!hud_iface_valid && has_native_snap && !is_off) {
    std::snprintf(hud.radio_track, sizeof(hud.radio_track), "%s",
                  native_track ? native_track : "");
    std::snprintf(hud.radio_artist, sizeof(hud.radio_artist), "%s",
                  native_artist ? native_artist : "");
  } else {
    hud.radio_track[0] = '\0';
    hud.radio_artist[0] = '\0';
  }
  return true;
}

// Verified TU2 live 3D PA speaker source params from CRadioSystem + 564/+608/+624/+628.
struct Fh2Radio3dSourceParams {
  float pos[3]{};
  float min_dist = 0.0f;
  float max_dist = 0.0f;
  uint8_t active = 0u;
  uint8_t pad[3]{};
};

inline bool DecodeFh2Radio3dSourceParams(uint32_t is_3d_station, const float pos_xyz[3],
                                         float min_dist, float max_dist,
                                         Fh2Radio3dSourceParams& out) {
  out = {};
  if (!pos_xyz) return false;
  if (!std::isfinite(pos_xyz[0]) || !std::isfinite(pos_xyz[1]) || !std::isfinite(pos_xyz[2])) {
    return false;
  }
  if (std::fabs(pos_xyz[0]) > 50000.0f || std::fabs(pos_xyz[1]) > 5000.0f ||
      std::fabs(pos_xyz[2]) > 50000.0f) {
    return false;
  }
  if (std::fabs(pos_xyz[0]) < 1e-3f && std::fabs(pos_xyz[2]) < 1e-3f) return false;
  if (!std::isfinite(min_dist) || !std::isfinite(max_dist)) return false;
  if (min_dist < 0.0f || max_dist <= 0.0f || max_dist < min_dist || max_dist > 5000.0f) {
    return false;
  }
  out.pos[0] = pos_xyz[0];
  out.pos[1] = pos_xyz[1];
  out.pos[2] = pos_xyz[2];
  out.min_dist = min_dist;
  out.max_dist = max_dist;
  out.active = (is_3d_station != 0u) ? 1u : 0u;
  return true;
}

// Decode verified TU2 CCollisionAudio (sub_82D5BD68 / sub_82D5B560) impact telemetry.
// sub_82D5BD68 computes impact speed as sqrt(dot3(rel_vel, rel_vel)) (m/s).
inline bool DecodeFh2CollisionAudioImpact(const float pos_xyz[3], const float rel_vel_xyz[3],
                                          float& out_speed_mps, float out_pos[3]) {
  out_speed_mps = 0.0f;
  if (!pos_xyz || !rel_vel_xyz || !out_pos) return false;
  if (!std::isfinite(pos_xyz[0]) || !std::isfinite(pos_xyz[1]) || !std::isfinite(pos_xyz[2])) {
    return false;
  }
  if (!std::isfinite(rel_vel_xyz[0]) || !std::isfinite(rel_vel_xyz[1]) ||
      !std::isfinite(rel_vel_xyz[2])) {
    return false;
  }
  const float spd2 = rel_vel_xyz[0] * rel_vel_xyz[0] + rel_vel_xyz[1] * rel_vel_xyz[1] +
                     rel_vel_xyz[2] * rel_vel_xyz[2];
  if (!std::isfinite(spd2) || spd2 < 0.04f) return false;  // < 0.2 m/s noise floor
  const float spd = std::sqrt(spd2);
  if (spd > 200.0f) return false;
  out_speed_mps = spd;
  out_pos[0] = pos_xyz[0];
  out_pos[1] = pos_xyz[1];
  out_pos[2] = pos_xyz[2];
  return true;
}

// Decode verified TU2 ICarDynamics + 396 engine_torque (sub_82EAEC40 / sub_82505670).
// CCar::UpdateAudio splits raw normalized torque into positive/negative load in [-1, 1] or
// raw Nm; reject NaN/Inf/absurd spikes (> 10000).
inline bool DecodeFh2EngineTorque(float raw_torque, float& out_torque) {
  out_torque = 0.0f;
  if (!std::isfinite(raw_torque) || std::fabs(raw_torque) > 10000.0f) return false;
  out_torque = raw_torque;
  return true;
}

// Compute audio track-skip timestamp relative to the armed `audiocapture` row index so
// `diff-audio.py` never indexes past EOF when WAV recording starts mid-scenario.
inline bool ComputeRelativeSkipTimeS(int32_t skip_row_idx, int32_t armed_row_idx, double hz,
                                     double& out_skip_time_s) {
  out_skip_time_s = 0.0;
  if (skip_row_idx < 0 || !std::isfinite(hz) || hz <= 0.0) return false;
  const int32_t base = (armed_row_idx >= 0) ? armed_row_idx : 0;
  if (skip_row_idx < base) return false;
  out_skip_time_s = double(skip_row_idx - base) / hz;
  return true;
}

// Decode a 28-byte Xbox 360 big-endian MSVC std::string (SSO inline when cap < 16).
// Rejects unmapped pointers, corrupt len/cap, and non-printable bytes.
template <typename AddrValidFn, typename ReadU32Fn, typename ReadBytesFn>
inline bool DecodeFh2BeMsvcString(AddrValidFn&& addr_valid, ReadU32Fn&& read_u32,
                                  ReadBytesFn&& read_bytes, uint32_t addr, char* out,
                                  size_t out_size) {
  if (!out || out_size == 0u) return false;
  out[0] = '\0';
  if (!addr_valid(addr, 28u)) return false;
  const uint32_t len = read_u32(addr + 16u);
  const uint32_t cap = read_u32(addr + 20u);
  if (len == 0u || len > 128u || cap < len || cap > 4096u) return false;
  const uint32_t data_addr = (cap < 16u) ? addr : read_u32(addr);
  if (!addr_valid(data_addr, len)) return false;
  const size_t n = std::min<size_t>(size_t(len), out_size - 1u);
  if (!read_bytes(data_addr, out, n)) {
    out[0] = '\0';
    return false;
  }
  for (size_t i = 0u; i < n; ++i) {
    const unsigned char c = static_cast<unsigned char>(out[i]);
    if (c < 0x20u || c > 0x7Eu) {
      out[0] = '\0';
      return false;
    }
  }
  out[n] = '\0';
  return true;
}

// Walk TU2 CRadioSystem + 8 std::map<std::string, CRadioStation*> RB-tree in order
// (mirroring sub_82FC1270 exactly: node+0 Left, +4 Parent, +8 Right, +40 CRadioStation*, +45 IsNil).
template <typename AddrValidFn, typename ReadU32Fn, typename ReadU8Fn>
inline bool WalkFh2RadioStationMapNode(AddrValidFn&& addr_valid, ReadU32Fn&& read_u32,
                                       ReadU8Fn&& read_u8, uint32_t radio_sys,
                                       int32_t target_idx, uint32_t& out_station_ptr) {
  out_station_ptr = 0u;
  if (target_idx < 0 || target_idx >= Fh2AudioL7Layout::kRadioStationCount) return false;
  if (!addr_valid(radio_sys, Fh2AudioL7Layout::kRadioStationMapSizeOfs + 4u)) return false;
  const uint32_t head = read_u32(radio_sys + Fh2AudioL7Layout::kRadioStationMapHeadOfs);
  const uint32_t count = read_u32(radio_sys + Fh2AudioL7Layout::kRadioStationMapSizeOfs);
  if (count == 0u || count > 32u || uint32_t(target_idx) >= count) return false;
  if (!addr_valid(head, 48u) || read_u8(head + Fh2AudioL7Layout::kRadioNodeIsNilOfs) == 0u) {
    return false;
  }
  uint32_t node = read_u32(head + Fh2AudioL7Layout::kRadioNodeLeftOfs);
  if (node == 0u || node == head) return false;
  for (int32_t idx = 0; idx < target_idx; ++idx) {
    if (!addr_valid(node, 48u) || read_u8(node + Fh2AudioL7Layout::kRadioNodeIsNilOfs) != 0u) {
      return false;
    }
    const uint32_t right = read_u32(node + Fh2AudioL7Layout::kRadioNodeRightOfs);
    if (!addr_valid(right, 48u)) return false;
    if (read_u8(right + Fh2AudioL7Layout::kRadioNodeIsNilOfs) == 0u) {
      node = right;
      for (uint32_t g = 0u; g < 32u; ++g) {
        const uint32_t left = read_u32(node + Fh2AudioL7Layout::kRadioNodeLeftOfs);
        if (!addr_valid(left, 48u)) return false;
        if (read_u8(left + Fh2AudioL7Layout::kRadioNodeIsNilOfs) != 0u) break;
        node = left;
        if (g == 31u) return false;
      }
    } else {
      uint32_t parent = read_u32(node + Fh2AudioL7Layout::kRadioNodeParentOfs);
      if (parent == node) return false;
      for (uint32_t g = 0u; g < 32u; ++g) {
        if (!addr_valid(parent, 48u)) return false;
        if (read_u8(parent + Fh2AudioL7Layout::kRadioNodeIsNilOfs) != 0u) break;
        if (node != read_u32(parent + Fh2AudioL7Layout::kRadioNodeRightOfs)) break;
        node = parent;
        parent = read_u32(parent + Fh2AudioL7Layout::kRadioNodeParentOfs);
        if (parent == node) return false;
        if (g == 31u) return false;
      }
      node = parent;
    }
    if (node == 0u || node == head) return false;
  }
  if (!addr_valid(node, 48u) || read_u8(node + Fh2AudioL7Layout::kRadioNodeIsNilOfs) != 0u) {
    return false;
  }
  const uint32_t st_ptr = read_u32(node + Fh2AudioL7Layout::kRadioNodeStationPtrOfs);
  if (!addr_valid(st_ptr, 4u)) return false;
  out_station_ptr = st_ptr;
  return true;
}

// Exact TU2 sub_82D60F50 live song playback position:
//   elapsed_s = (CRadioSystem+720 - CRadioStation+296) + CRadioStation+292
//   position_ms = clamp(elapsed_s * 1000.0f, 0, song_end_ms)
// Fails loudly (returns false, out_pos_ms=0) on non-finite or negative elapsed times.
inline bool ComputeFh2RadioSongPositionMs(float radio_clock_s, float station_start_clock_s,
                                         float station_start_offset_s, float song_end_ms,
                                         uint32_t& out_pos_ms) {
  out_pos_ms = 0u;
  if (!std::isfinite(radio_clock_s) || !std::isfinite(station_start_clock_s) ||
      !std::isfinite(station_start_offset_s)) {
    return false;
  }
  if (radio_clock_s < 0.0f || station_start_clock_s < 0.0f || station_start_offset_s < 0.0f) {
    return false;
  }
  const float elapsed_s = (radio_clock_s - station_start_clock_s) + station_start_offset_s;
  if (!std::isfinite(elapsed_s) || elapsed_s < 0.0f) return false;
  const float max_ms =
      (std::isfinite(song_end_ms) && song_end_ms > 0.0f && song_end_ms <= 3600000.0f)
          ? song_end_ms
          : 600000.0f;
  const float pos_ms = elapsed_s * 1000.0f;
  if (!std::isfinite(pos_ms)) return false;
  out_pos_ms = static_cast<uint32_t>(std::clamp(pos_ms, 0.0f, max_ms));
  return true;
}

// Decode the authoritative TU2 music CRadioSong* (vtable 0x8214BA38) from the target station
// FIRST (CRadioStation+308 started -> CRadioStation+300 selected) before falling back to
// CRadioSystem+104 (voice playing) and CRadioSystem+196 (player music), preventing a 1-tick
// stale silent-station track ("R4_Blank*") from leaking across a station switch.
inline bool IsFh2BlankRadioKey(std::string_view key) {
  if (key.size() < 8u) return false;
  auto eq_ci = [](char a, char b) {
    if (a >= 'A' && a <= 'Z') a = char(a - 'A' + 'a');
    if (b >= 'A' && b <= 'Z') b = char(b - 'A' + 'a');
    return a == b;
  };
  constexpr std::string_view kPrefix = "r4_blank";
  for (size_t i = 0u; i < kPrefix.size(); ++i) {
    if (!eq_ci(key[i], kPrefix[i])) return false;
  }
  return true;
}

template <typename AddrValidFn, typename ReadU32Fn, typename ReadF32Fn, typename ReadBytesFn>
inline bool DecodeFh2RadioSongKeyAndPos(AddrValidFn&& addr_valid, ReadU32Fn&& read_u32,
                                        ReadF32Fn&& read_f32, ReadBytesFn&& read_bytes,
                                        uint32_t radio_sys, uint32_t station_ptr, char* out_key,
                                        size_t out_key_size, uint32_t& out_pos_ms,
                                        const char** out_src, bool reject_blank = false) {
  out_pos_ms = 0u;
  if (out_src) *out_src = "";
  if (out_key && out_key_size > 0u) out_key[0] = '\0';
  if (!out_key || out_key_size == 0u) return false;
  if (!addr_valid(radio_sys, Fh2AudioL7Layout::kRadioSystemClockSecOfs + 4u)) return false;

  struct Candidate {
    uint32_t ptr = 0u;
    const char* src = "";
  };
  const uint32_t st_ok = addr_valid(station_ptr, Fh2AudioL7Layout::kRadioStationActiveSongPtrOfs + 4u);
  const Candidate cands[4] = {
      {st_ok ? read_u32(station_ptr + Fh2AudioL7Layout::kRadioStationActiveSongPtrOfs) : 0u,
       "st+308"},
      {st_ok ? read_u32(station_ptr + Fh2AudioL7Layout::kRadioStationSelectedSongPtrOfs) : 0u,
       "st+300"},
      {read_u32(radio_sys + Fh2AudioL7Layout::kRadioSystemPlayingSongPtrOfs), "rs+104"},
      {read_u32(radio_sys + Fh2AudioL7Layout::kRadioSystemActiveMusicSongPtrOfs), "rs+196"},
  };

  uint32_t song_ptr = 0u;
  const char* matched_src = "";
  for (const auto& c : cands) {
    if (c.ptr == 0u || (c.ptr & 3u) != 0u) continue;
    if (!addr_valid(c.ptr, 128u)) continue;
    if (read_u32(c.ptr) != Fh2AudioL7Layout::kRadioSongVtable) continue;
    if (DecodeFh2BeMsvcString(addr_valid, read_u32, read_bytes,
                              c.ptr + Fh2AudioL7Layout::kRadioSongKeyOfs, out_key, out_key_size)) {
      if (reject_blank && IsFh2BlankRadioKey(out_key)) {
        out_key[0] = '\0';
        continue;
      }
      song_ptr = c.ptr;
      matched_src = c.src;
      break;
    }
  }
  if (song_ptr == 0u) return false;

  const float end_ms = read_f32(song_ptr + Fh2AudioL7Layout::kRadioSongEndMsOfs);
  bool have_pos = false;
  if (st_ok) {
    const float clock_s = read_f32(radio_sys + Fh2AudioL7Layout::kRadioSystemClockSecOfs);
    const float start_clock_s =
        read_f32(station_ptr + Fh2AudioL7Layout::kRadioStationStartClockSecOfs);
    const float start_ofs_s =
        read_f32(station_ptr + Fh2AudioL7Layout::kRadioStationStartOffsetSecOfs);
    have_pos = ComputeFh2RadioSongPositionMs(clock_s, start_clock_s, start_ofs_s, end_ms,
                                             out_pos_ms);
  }
  if (!have_pos && song_ptr == read_u32(radio_sys + Fh2AudioL7Layout::kRadioSystemPlayingSongPtrOfs)) {
    const uint32_t start_ms = read_u32(radio_sys + Fh2AudioL7Layout::kRadioSystemStartPosMsOfs);
    if (start_ms <= 600000u) out_pos_ms = start_ms;
  }
  if (out_src) *out_src = matched_src;
  return true;
}

// Guest-authoritative Audio ABI v9 track sync selection with verified TU2 position_ms.
struct Fh2GuestRadioTrackSelection {
  int32_t station = -1;
  int32_t track_index = -1;
  uint32_t position_ms = 0u;
  uint8_t is_off = 1u;
  uint8_t is_3d_pa = 0u;
  uint8_t pad[2]{};
  char track_key[96]{};
};

inline bool ResolveFh2RadioTrackSyncDecision(int32_t guest_st, int32_t off_idx,
                                             const char* active_track_key,
                                             int32_t active_track_index,
                                             const char* hud_track_title, int32_t hud_station,
                                             int32_t last_station, const char* last_track_key,
                                             int32_t last_track_index, bool& out_should_send,
                                             bool& out_user_change,
                                             Fh2GuestRadioTrackSelection& out_sel,
                                             uint32_t position_ms = 0u) {
  out_should_send = false;
  out_user_change = false;
  out_sel = {};
  uint8_t hud_st = 7u;
  bool is_off = true;
  bool is_3d_pa = false;
  if (!ResolveFh2RadioStationPolicy(guest_st, off_idx, hud_st, is_off, is_3d_pa)) return false;
  out_sel.station = guest_st;
  out_sel.is_off = is_off ? 1u : 0u;
  out_sel.is_3d_pa = is_3d_pa ? 1u : 0u;
  if (!is_off) {
    if (active_track_key && active_track_key[0] != '\0') {
      std::snprintf(out_sel.track_key, sizeof(out_sel.track_key), "%s", active_track_key);
    } else if (hud_station == guest_st && hud_track_title && hud_track_title[0] != '\0') {
      std::snprintf(out_sel.track_key, sizeof(out_sel.track_key), "%s", hud_track_title);
    }
    out_sel.track_index = (active_track_index >= 0) ? active_track_index : -1;
    out_sel.position_ms = (position_ms <= 600000u) ? position_ms : 0u;
  }
  const bool st_changed = (guest_st != last_station);
  const char* prev_key = last_track_key ? last_track_key : "";
  const bool key_changed = !is_off && (std::strcmp(out_sel.track_key, prev_key) != 0);
  const bool idx_changed = !is_off && (out_sel.track_key[0] == '\0') &&
                           (out_sel.track_index >= 0) &&
                           (out_sel.track_index != last_track_index);
  out_should_send = st_changed || key_changed || idx_changed;
  out_user_change = (last_station >= 0) && st_changed && !is_3d_pa;
  return true;
}

}  // namespace lavender_shift::native_audio
