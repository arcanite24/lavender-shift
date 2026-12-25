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
  static constexpr uint32_t kAudioManagerVtable = 0x8200F7C4u;
  static constexpr uint32_t kAudioManagerDeferredVtable = 0x8200E728u;
  static constexpr uint32_t kAudioEngineVtable = 0x82149284u;
  static constexpr uint32_t kAudioDynamicsVtable = 0x82149674u;
  static constexpr uint32_t kCollisionAudioVtable = 0x8214B774u;
  static constexpr uint32_t kRadioSystemVtable = 0x8214BA94u;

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
  static constexpr uint32_t kRadioCurStationOfs = 164u;
  static constexpr uint32_t kRadioOffIndexOfs = 168u;       // Radio4_Silent == 3
  static constexpr uint32_t kRadioFirst3dPaOfs = 176u;      // off_index + 1 == 4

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

}  // namespace lavender_shift::native_audio
