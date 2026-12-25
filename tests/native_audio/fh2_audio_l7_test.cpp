#include "native_audio/fh2_audio_l7.h"

#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <string_view>

namespace {

using namespace lavender_shift::native_audio;

bool Near(float a, float b, float eps = 1e-4f) { return std::fabs(a - b) <= eps; }

void TestCategoryIsolation() {
  // Positive: categories 0..16 + 20 are owned by native audio (muted on retail FMOD during driving).
  for (uint32_t c = 0u; c <= 16u; ++c) {
    assert(ShouldIsolateGuestAudioCategory(c));
  }
  assert(ShouldIsolateGuestAudioCategory(Fh2AudioL7Layout::kCatDjModifier));

  // NC-L7-1: Retail-owned categories 17=GameUI, 18=VO, 19=SatNav, 21=RallyCoDriver MUST NEVER be isolated!
  assert(!ShouldIsolateGuestAudioCategory(Fh2AudioL7Layout::kCatGameUi));
  assert(!ShouldIsolateGuestAudioCategory(Fh2AudioL7Layout::kCatVoiceOver));
  assert(!ShouldIsolateGuestAudioCategory(Fh2AudioL7Layout::kCatSatNav));
  assert(!ShouldIsolateGuestAudioCategory(Fh2AudioL7Layout::kCatRallyCoDriver));
  assert(!ShouldIsolateGuestAudioCategory(22u));
  assert(!ShouldIsolateGuestAudioCategory(99u));
}

void TestAuthMix10x22AndValidation() {
  float matrix[220]{};
  for (float& v : matrix) v = 1.0f;
  // Group 2 (Gameplay) sets FocusCar=0.35, GameMusic=0.80; Group 5 (VO duck) sets GameMusic=0.50.
  matrix[2u * 22u + Fh2AudioL7Layout::kCatFocusCar] = 0.35f;
  matrix[2u * 22u + Fh2AudioL7Layout::kCatGameMusic] = 0.80f;
  matrix[5u * 22u + Fh2AudioL7Layout::kCatGameMusic] = 0.50f;
  // Group 9 (10th FH2 group) scales Ambience=0.60.
  matrix[9u * 22u + Fh2AudioL7Layout::kCatAmbience] = 0.60f;

  float gains[22]{};
  assert(ComputeFh2AuthCategoryGains(matrix, gains));
  assert(Near(gains[Fh2AudioL7Layout::kCatFocusCar], 0.35f));
  assert(Near(gains[Fh2AudioL7Layout::kCatGameMusic], 0.40f));
  assert(Near(gains[Fh2AudioL7Layout::kCatAmbience], 0.60f));
  assert(Near(gains[Fh2AudioL7Layout::kCatGameUi], 1.0f));

  const int32_t snaps[10] = {0, -1, 0, -1, -1, 12, -1, -1, -1, 33};
  ShiftAudioAuthMixDesc desc{};
  assert(BuildFh2AuthMixDesc(gains, snaps, 3u, desc));
  assert(desc.valid == 1u);
  assert(desc.category_count == 22u);
  assert(desc.group_count == 10u);
  assert(desc.car_dsp_mode == 3u);
  assert(Near(desc.category_gains[Fh2AudioL7Layout::kCatGameMusic], 0.40f));
  assert(desc.group_snapshot_ids[9] == 33);

  // NC-L7-2: NaN, negative, > 4.0f mix weights, invalid DSP mode, or bad snapshot ID MUST fail loudly!
  float bad_matrix[220]{};
  std::memcpy(bad_matrix, matrix, sizeof(matrix));
  bad_matrix[3u * 22u + 5u] = std::numeric_limits<float>::quiet_NaN();
  assert(!ComputeFh2AuthCategoryGains(bad_matrix, gains));

  std::memcpy(bad_matrix, matrix, sizeof(matrix));
  bad_matrix[1u * 22u + 0u] = -0.1f;
  assert(!ComputeFh2AuthCategoryGains(bad_matrix, gains));

  std::memcpy(bad_matrix, matrix, sizeof(matrix));
  bad_matrix[9u * 22u + 21u] = 4.5f;
  assert(!ComputeFh2AuthCategoryGains(bad_matrix, gains));

  float bad_gains[22]{};
  std::memcpy(bad_gains, gains, sizeof(gains));
  bad_gains[0] = std::numeric_limits<float>::quiet_NaN();
  assert(!BuildFh2AuthMixDesc(bad_gains, snaps, 0u, desc));

  std::memcpy(bad_gains, gains, sizeof(gains));
  bad_gains[13] = 5.0f;
  assert(!BuildFh2AuthMixDesc(bad_gains, snaps, 0u, desc));

  assert(!BuildFh2AuthMixDesc(gains, snaps, 4u, desc));  // invalid car_dsp_mode

  int32_t bad_snaps[10]{};
  std::memcpy(bad_snaps, snaps, sizeof(snaps));
  bad_snaps[9] = 99;
  assert(!BuildFh2AuthMixDesc(gains, bad_snaps, 0u, desc));
}

void TestRadioPolicyAnd3dPaFeeds() {
  uint8_t hud_st = 0xFFu;
  bool is_off = false;
  bool is_3d_pa = false;

  // Player stations: 0=Pulse (HUD 0), 1=Bass Arena (HUD 1), 2=XS (HUD 2) — direct mapping
  // matching Wave 4 forzatech_hud_fh2.cpp (NO 0<->1 double-swap!).
  assert(ResolveFh2RadioStationPolicy(0, 3, hud_st, is_off, is_3d_pa));
  assert(hud_st == 0u && !is_off && !is_3d_pa);
  assert(ResolveFh2RadioStationPolicy(1, 3, hud_st, is_off, is_3d_pa));
  assert(hud_st == 1u && !is_off && !is_3d_pa);
  assert(ResolveFh2RadioStationPolicy(2, 3, hud_st, is_off, is_3d_pa));
  assert(hud_st == 2u && !is_off && !is_3d_pa);

  // Silent station: 3 = Radio4_Silent.
  assert(ResolveFh2RadioStationPolicy(3, 3, hud_st, is_off, is_3d_pa));
  assert(hud_st == 7u && is_off && !is_3d_pa);

  // 5 Active 3D PA feeds: 4..8 (Radio5_3d_PreRace .. Radio9_3d_Streetrace) MUST NEVER be silent!
  for (int32_t pa = 4; pa <= 8; ++pa) {
    assert(ResolveFh2RadioStationPolicy(pa, 3, hud_st, is_off, is_3d_pa));
    assert(hud_st == uint8_t(pa) && !is_off && is_3d_pa);
  }

  // NC-L7-3: Wrong off_index (e.g. FH1's 7) or out-of-range station MUST fail loudly!
  assert(!ResolveFh2RadioStationPolicy(0, 7, hud_st, is_off, is_3d_pa));
  assert(!ResolveFh2RadioStationPolicy(3, 7, hud_st, is_off, is_3d_pa));
  assert(!ResolveFh2RadioStationPolicy(-1, 3, hud_st, is_off, is_3d_pa));
  assert(!ResolveFh2RadioStationPolicy(9, 3, hud_st, is_off, is_3d_pa));
}

void TestAudioWorldResolution() {
  assert(ResolveFh2AudioWorldName(1u) == "anthem");
  assert(ResolveFh2AudioWorldName(300u) == "uiautoshow");
  assert(ResolveFh2AudioWorldName(301u) == "uipaintshop");
  assert(ResolveFh2AudioWorldName(304u) == "uiworkshop");

  // NC-L7-4: Thumbnail tracks (302/303) MUST NOT map to an audio world!
  assert(ResolveFh2AudioWorldName(302u).empty());
  assert(ResolveFh2AudioWorldName(303u).empty());
}

void TestGuestFirstRadioHudMerge() {
  ShiftDrivingHudState hud{};
  // Positive: under AUTH_HUD (hud_iface_valid=true), live TU2 CHudStatusRadio (0x82022680)
  // drives BOTH visibility AND exact track/artist/station ("Always (Classixx Remix) / Panama"),
  // overriding native audio's independent playlist clock ("Operators / Jetta").
  assert(MergeFh2RadioHudState(true, true, 0, "Always (Classixx Remix)", "Panama", 0, 3, true, 0,
                               false, true, 0.8f, "Operators", "Jetta", hud));
  assert(hud.radio_station_id == 0u);  // Pulse -> HUD 0 (direct mapping!)
  assert(hud.radio_off == 0u);
  assert(hud.radio_popup_visible == 1u);
  assert(Near(hud.radio_popup_alpha, 1.0f));
  assert(std::string_view(hud.radio_track) == "Always (Classixx Remix)");
  assert(std::string_view(hud.radio_artist) == "Panama");

  // NC-L7-6 (CRITICAL): under AUTH_HUD (hud_iface_valid=true), when CHudStatusRadio is NOT in
  // CHudInterfaceComponent (e.g. boot RADIO OFF or pre-delay_sec station switch), native audio's
  // `native_popup_visible == true` MUST NEVER trigger a spurious ghost radio toast!
  hud = {};
  assert(MergeFh2RadioHudState(true, false, -1, "", "", 3, 3, true, 3, true, true, 1.0f, "", "",
                               hud));
  assert(hud.radio_off == 1u);
  assert(hud.radio_popup_visible == 0u);
  assert(hud.radio_popup_alpha == 0.0f);

  hud = {};
  assert(MergeFh2RadioHudState(true, false, -1, "", "", 0, 3, true, 0, false, true, 1.0f,
                               "Operators", "Jetta", hud));
  assert(hud.radio_station_id == 0u);
  assert(hud.radio_off == 0u);
  assert(hud.radio_popup_visible == 0u);
  assert(hud.radio_popup_alpha == 0.0f);
  assert(hud.radio_track[0] == '\0');
  assert(hud.radio_artist[0] == '\0');

  // Positive: when CHudInterfaceComponent is NOT valid (!hud_iface_valid), fallback to native
  // popup + track while preserving guest CRadioSystem station authority (Bass Arena = 1 -> HUD 1).
  hud = {};
  assert(MergeFh2RadioHudState(false, false, -1, "", "", 1, 3, true, 1, false, true, 0.75f,
                               "Levels", "Avicii", hud));
  assert(hud.radio_station_id == 1u);
  assert(hud.radio_off == 0u);
  assert(hud.radio_popup_visible == 1u);
  assert(Near(hud.radio_popup_alpha, 0.75f));
  assert(std::string_view(hud.radio_track) == "Levels");
  assert(std::string_view(hud.radio_artist) == "Avicii");

  // Positive: guest station 3 (Radio4_Silent) marks HUD radio_off=1 and clears track/artist.
  hud = {};
  assert(MergeFh2RadioHudState(false, false, -1, "", "", 3, 3, true, 0, false, false, 0.0f,
                               "Operators", "Jetta", hud));
  assert(hud.radio_off == 1u);
  assert(hud.radio_popup_visible == 0u);
  assert(hud.radio_track[0] == '\0');
  assert(hud.radio_artist[0] == '\0');

  // NC-L7-5: Invalid FH1 off_index (7) with no guest status and invalid native station MUST fail!
  hud = {};
  assert(!MergeFh2RadioHudState(true, false, -1, "", "", 0, 7, false, -1, true, false, 0.0f, "",
                                "", hud));
}

}  // namespace

int main() {
  TestCategoryIsolation();
  TestAuthMix10x22AndValidation();
  TestRadioPolicyAnd3dPaFeeds();
  TestAudioWorldResolution();
  TestGuestFirstRadioHudMerge();
  return 0;
}
