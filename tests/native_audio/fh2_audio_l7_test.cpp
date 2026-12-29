#include "native_audio/fh2_audio_l7.h"

static_assert(SHIFT_FORZATECH_AUDIO_ABI_VERSION >= 9u,
              "fh2_audio_l7_tests requires ForzaTech Audio ABI v9+");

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

void TestRadio3dSourceCollisionAndEngineTorque() {
  // Positive: valid TU2 CRadioSystem 3D PA source params.
  const float pa_pos[3] = {-4278.5f, 64.2f, -1702.8f};
  Fh2Radio3dSourceParams r3d{};
  assert(DecodeFh2Radio3dSourceParams(1u, pa_pos, 15.0f, 350.0f, r3d));
  assert(r3d.active == 1u && Near(r3d.pos[0], -4278.5f) && Near(r3d.max_dist, 350.0f));
  // NC-L7-7: Origin [0,0,0], NaN, or inverted min/max dist MUST fail loudly!
  const float zero_pos[3] = {0.0f, 0.0f, 0.0f};
  assert(!DecodeFh2Radio3dSourceParams(1u, zero_pos, 15.0f, 350.0f, r3d));
  assert(!DecodeFh2Radio3dSourceParams(1u, pa_pos, 400.0f, 100.0f, r3d));

  // Positive: valid TU2 CCollisionAudio impact (sqrt(3^2 + 4^2) == 5.0 m/s).
  const float rel_v[3] = {3.0f, 0.0f, 4.0f};
  float spd = 0.0f;
  float out_pos[3]{};
  assert(DecodeFh2CollisionAudioImpact(pa_pos, rel_v, spd, out_pos));
  assert(Near(spd, 5.0f) && Near(out_pos[2], -1702.8f));
  // NC-L7-8: Sub-threshold micro-jitter (< 0.2 m/s) and NaN MUST be rejected!
  const float tiny_v[3] = {0.05f, 0.0f, 0.05f};
  assert(!DecodeFh2CollisionAudioImpact(pa_pos, tiny_v, spd, out_pos));
  const float nan_v[3] = {std::numeric_limits<float>::quiet_NaN(), 0.0f, 0.0f};
  assert(!DecodeFh2CollisionAudioImpact(pa_pos, nan_v, spd, out_pos));

  // Positive + Negative: ICarDynamics + 396 engine_torque.
  float tq = 0.0f;
  assert(DecodeFh2EngineTorque(0.75f, tq) && Near(tq, 0.75f));
  assert(DecodeFh2EngineTorque(-0.40f, tq) && Near(tq, -0.40f));
  assert(!DecodeFh2EngineTorque(std::numeric_limits<float>::quiet_NaN(), tq));
  assert(!DecodeFh2EngineTorque(50000.0f, tq));
}

void TestAudioCaptureRelativeSkipTime() {
  double skip_s = -1.0;
  // Positive: switch at row 1128 with `audiocapture` armed at row 840 -> (1128-840)/60 = 4.8s.
  assert(ComputeRelativeSkipTimeS(1128, 840, 60.0, skip_s) && Near(skip_s, 4.8));
  // Legacy fallback: armed_row_idx == -1 uses frame 0.
  assert(ComputeRelativeSkipTimeS(120, -1, 60.0, skip_s) && Near(skip_s, 2.0));
  // Negative controls: skip before armed frame, negative skip index, or bad hz MUST fail.
  assert(!ComputeRelativeSkipTimeS(500, 840, 60.0, skip_s));
  assert(!ComputeRelativeSkipTimeS(-1, 0, 60.0, skip_s));
  assert(!ComputeRelativeSkipTimeS(120, 0, 0.0, skip_s));
}

void TestRadioRbTreeWalkAndTrackSyncV9() {
  // Synthetic Xbox 360 big-endian memory backing a 9-station CRadioSystem+8 RB-tree and
  // both SSO (<16) and heap (>=16) MSVC std::string payloads.
  constexpr uint32_t kBase = 0x100000u;
  constexpr uint32_t kSize = 0x4000u;
  uint8_t mem[kSize]{};
  auto range_ok = [&](uint32_t a, size_t n) {
    return a >= kBase && n > 0u && a + n <= kBase + kSize;
  };
  auto wr32 = [&](uint32_t a, uint32_t v) {
    const uint32_t o = a - kBase;
    mem[o + 0] = uint8_t(v >> 24);
    mem[o + 1] = uint8_t(v >> 16);
    mem[o + 2] = uint8_t(v >> 8);
    mem[o + 3] = uint8_t(v);
  };
  auto rd32 = [&](uint32_t a) {
    const uint32_t o = a - kBase;
    return (uint32_t(mem[o + 0]) << 24) | (uint32_t(mem[o + 1]) << 16) |
           (uint32_t(mem[o + 2]) << 8) | uint32_t(mem[o + 3]);
  };
  auto wr8 = [&](uint32_t a, uint8_t v) { mem[a - kBase] = v; };
  auto rd8 = [&](uint32_t a) { return mem[a - kBase]; };
  auto rd_bytes = [&](uint32_t a, void* dst, size_t n) {
    if (!range_ok(a, n)) return false;
    std::memcpy(dst, mem + (a - kBase), n);
    return true;
  };
  auto wr_str = [&](uint32_t str_addr, const char* s, uint32_t heap_addr) {
    const uint32_t len = uint32_t(std::strlen(s));
    if (len < 16u) {
      std::memcpy(mem + (str_addr - kBase), s, len);
      wr32(str_addr + 16u, len);
      wr32(str_addr + 20u, 15u);
    } else {
      wr32(str_addr, heap_addr);
      std::memcpy(mem + (heap_addr - kBase), s, len);
      wr32(str_addr + 16u, len);
      wr32(str_addr + 20u, 63u);
    }
  };

  // Build balanced 9-node RB-tree matching TU2 sub_82FC1270 layout (node+40=station*, +45=is_nil).
  constexpr uint32_t kRadioSys = kBase + 0x100u;
  constexpr uint32_t kHead = kBase + 0x400u;
  constexpr uint32_t kNodes = kBase + 0x500u;
  constexpr uint32_t kStations = kBase + 0x900u;
  auto node_at = [&](int i) { return kNodes + uint32_t(i) * 48u; };
  auto station_at = [&](int i) { return kStations + uint32_t(i) * 16u; };

  wr32(kRadioSys + 8u, kHead);
  wr32(kRadioSys + 12u, 9u);
  wr32(kHead + 0u, node_at(0));   // _Left = min
  wr32(kHead + 4u, node_at(4));   // _Parent = root
  wr32(kHead + 8u, node_at(8));   // _Right = max
  wr8(kHead + 45u, 1u);           // sentinel

  auto link = [&](int i, int parent, int left, int right) {
    wr32(node_at(i) + 0u, left >= 0 ? node_at(left) : kHead);
    wr32(node_at(i) + 4u, parent >= 0 ? node_at(parent) : kHead);
    wr32(node_at(i) + 8u, right >= 0 ? node_at(right) : kHead);
    wr32(node_at(i) + 40u, station_at(i));
    wr8(node_at(i) + 45u, 0u);
  };
  link(4, -1, 2, 6);
  link(2, 4, 1, 3);
  link(1, 2, 0, -1);
  link(0, 1, -1, -1);
  link(3, 2, -1, -1);
  link(6, 4, 5, 7);
  link(5, 6, -1, -1);
  link(7, 6, -1, 8);
  link(8, 7, -1, -1);

  for (int i = 0; i < 9; ++i) {
    uint32_t st_ptr = 0u;
    assert(WalkFh2RadioStationMapNode(range_ok, rd32, rd8, kRadioSys, i, st_ptr));
    assert(st_ptr == station_at(i));
  }

  // NC-V9-1: out-of-range index and cyclic RB-tree MUST fail loudly.
  uint32_t bad_ptr = 0u;
  assert(!WalkFh2RadioStationMapNode(range_ok, rd32, rd8, kRadioSys, 9, bad_ptr));
  assert(!WalkFh2RadioStationMapNode(range_ok, rd32, rd8, kRadioSys, -1, bad_ptr));
  wr32(node_at(0) + 4u, node_at(0));  // self-parent cycle
  assert(!WalkFh2RadioStationMapNode(range_ok, rd32, rd8, kRadioSys, 1, bad_ptr));

  // Positive + negative controls for BE MSVC std::string decoding.
  char sbuf[96]{};
  constexpr uint32_t kSso = kBase + 0xB00u;
  constexpr uint32_t kHeapStr = kBase + 0xC00u;
  constexpr uint32_t kHeapBuf = kBase + 0xD00u;
  wr_str(kSso, "pulse_01", 0u);
  assert(DecodeFh2BeMsvcString(range_ok, rd32, rd_bytes, kSso, sbuf, sizeof(sbuf)));
  assert(std::string_view(sbuf) == "pulse_01");
  wr_str(kHeapStr, "always_classixx_remix", kHeapBuf);
  assert(DecodeFh2BeMsvcString(range_ok, rd32, rd_bytes, kHeapStr, sbuf, sizeof(sbuf)));
  assert(std::string_view(sbuf) == "always_classixx_remix");
  // NC-V9-2: corrupt cap < len and non-printable byte MUST fail.
  wr32(kSso + 20u, 2u);
  assert(!DecodeFh2BeMsvcString(range_ok, rd32, rd_bytes, kSso, sbuf, sizeof(sbuf)));
  wr32(kSso + 20u, 15u);
  wr8(kSso + 1u, 0x01u);
  assert(!DecodeFh2BeMsvcString(range_ok, rd32, rd_bytes, kSso, sbuf, sizeof(sbuf)));

  // Positive + negative controls for ABI v9 track sync decisions.
  bool should_send = false;
  bool user_change = false;
  Fh2GuestRadioTrackSelection sel{};

  // Boot lock on station 0 with CRadioTrack+8 key (user_change=false).
  assert(ResolveFh2RadioTrackSyncDecision(0, 3, "pulse_01", 0, "HUD Other", 1, -2, "", -2,
                                          should_send, user_change, sel));
  assert(should_send && !user_change && sel.station == 0 && sel.is_off == 0u &&
         std::string_view(sel.track_key) == "pulse_01" && sel.track_index == 0);

  // Same station & same track -> no duplicate dispatch.
  assert(ResolveFh2RadioTrackSyncDecision(0, 3, "pulse_01", 0, "", -1, 0, "pulse_01", 0,
                                          should_send, user_change, sel));
  assert(!should_send);

  // Same station, new track -> dispatch with user_change=false.
  assert(ResolveFh2RadioTrackSyncDecision(0, 3, "pulse_02", 1, "", -1, 0, "pulse_01", 0,
                                          should_send, user_change, sel));
  assert(should_send && !user_change && std::string_view(sel.track_key) == "pulse_02" &&
         sel.track_index == 1);

  // User station switch 0 -> 1 -> user_change=true, fallback to 0x8344C7F8 title when station matches.
  assert(ResolveFh2RadioTrackSyncDecision(1, 3, "", 2, "Levels", 1, 0, "pulse_02", 1,
                                          should_send, user_change, sel));
  assert(should_send && user_change && sel.station == 1 &&
         std::string_view(sel.track_key) == "Levels" && sel.track_index == 2);

  // NC-V9-3: mismatched hud_station MUST NOT leak another station's title!
  assert(ResolveFh2RadioTrackSyncDecision(2, 3, "", -1, "Levels", 1, 1, "Levels", 2,
                                          should_send, user_change, sel));
  assert(should_send && user_change && sel.track_key[0] == '\0');

  // 3D PA feed (station 4) -> user_change=false, is_off=0, is_3d_pa=1.
  assert(ResolveFh2RadioTrackSyncDecision(4, 3, "pa_prerace_01", 0, "", -1, 2, "", -1,
                                          should_send, user_change, sel));
  assert(should_send && !user_change && sel.is_off == 0u && sel.is_3d_pa == 1u);

  // Silent station (3) -> clears key and index.
  assert(ResolveFh2RadioTrackSyncDecision(3, 3, "pulse_02", 1, "Levels", 3, 4, "pa_prerace_01", 0,
                                          should_send, user_change, sel));
  assert(should_send && sel.is_off == 1u && sel.track_key[0] == '\0' && sel.track_index == -1);

  // NC-V9-4: FH1 off_index (7) MUST fail loudly.
  assert(!ResolveFh2RadioTrackSyncDecision(0, 7, "pulse_01", 0, "", -1, -2, "", -2,
                                           should_send, user_change, sel));
}

void TestRadioMusicSongAndPositionSync() {
  constexpr uint32_t kBase = 0x200000u;
  constexpr uint32_t kSize = 0x2000u;
  uint8_t mem[kSize]{};
  auto range_ok = [&](uint32_t a, size_t n) {
    return a >= kBase && n > 0u && a + n <= kBase + kSize;
  };
  auto wr32 = [&](uint32_t a, uint32_t v) {
    const uint32_t o = a - kBase;
    mem[o + 0] = uint8_t(v >> 24);
    mem[o + 1] = uint8_t(v >> 16);
    mem[o + 2] = uint8_t(v >> 8);
    mem[o + 3] = uint8_t(v);
  };
  auto wrf32 = [&](uint32_t a, float v) {
    uint32_t bits = 0u;
    std::memcpy(&bits, &v, sizeof(bits));
    wr32(a, bits);
  };
  auto rd32 = [&](uint32_t a) {
    const uint32_t o = a - kBase;
    return (uint32_t(mem[o + 0]) << 24) | (uint32_t(mem[o + 1]) << 16) |
           (uint32_t(mem[o + 2]) << 8) | uint32_t(mem[o + 3]);
  };
  auto rdf32 = [&](uint32_t a) {
    const uint32_t bits = rd32(a);
    float v = 0.0f;
    std::memcpy(&v, &bits, sizeof(v));
    return v;
  };
  auto rd_bytes = [&](uint32_t a, void* dst, size_t n) {
    if (!range_ok(a, n)) return false;
    std::memcpy(dst, mem + (a - kBase), n);
    return true;
  };
  auto wr_str = [&](uint32_t str_addr, const char* s, uint32_t heap_addr) {
    const uint32_t len = uint32_t(std::strlen(s));
    if (len < 16u) {
      std::memcpy(mem + (str_addr - kBase), s, len);
      wr32(str_addr + 16u, len);
      wr32(str_addr + 20u, 15u);
    } else {
      wr32(str_addr, heap_addr);
      std::memcpy(mem + (heap_addr - kBase), s, len);
      wr32(str_addr + 16u, len);
      wr32(str_addr + 20u, 63u);
    }
  };

  constexpr uint32_t kRadioSys = kBase + 0x100u;
  constexpr uint32_t kStation = kBase + 0x500u;
  constexpr uint32_t kSongPrimary = kBase + 0x800u;
  constexpr uint32_t kSongSelected = kBase + 0x900u;
  constexpr uint32_t kSongPlaying = kBase + 0xA00u;
  constexpr uint32_t kHeapA = kBase + 0xC00u;
  constexpr uint32_t kHeapB = kBase + 0xD00u;

  // Populate verified TU2 CRadioSong instances (vtable 0x8214BA38, +60 fmodname, +104 end_ms).
  wr32(kSongPrimary, Fh2AudioL7Layout::kRadioSongVtable);
  wr_str(kSongPrimary + Fh2AudioL7Layout::kRadioSongKeyOfs, "pulse_brighter_days_mix", kHeapA);
  wrf32(kSongPrimary + Fh2AudioL7Layout::kRadioSongEndMsOfs, 210000.0f);

  wr32(kSongSelected, Fh2AudioL7Layout::kRadioSongVtable);
  wr_str(kSongSelected + Fh2AudioL7Layout::kRadioSongKeyOfs, "pulse_always_classixx", kHeapB);
  wrf32(kSongSelected + Fh2AudioL7Layout::kRadioSongEndMsOfs, 180000.0f);

  wr32(kSongPlaying, Fh2AudioL7Layout::kRadioSongVtable);
  wr_str(kSongPlaying + Fh2AudioL7Layout::kRadioSongKeyOfs, "bass_01", 0u);
  wrf32(kSongPlaying + Fh2AudioL7Layout::kRadioSongEndMsOfs, 120000.0f);

  // Set TU2 sub_82D60F50 clock formula inputs:
  // clock_720 = 42.5s, st+296 = 30.0s, st+292 = 2.1s -> elapsed = 14.6s -> 14600 ms.
  wrf32(kRadioSys + Fh2AudioL7Layout::kRadioSystemClockSecOfs, 42.5f);
  wrf32(kStation + Fh2AudioL7Layout::kRadioStationStartClockSecOfs, 30.0f);
  wrf32(kStation + Fh2AudioL7Layout::kRadioStationStartOffsetSecOfs, 2.1f);
  wr32(kStation + Fh2AudioL7Layout::kRadioStationActiveSongPtrOfs, kSongPrimary);
  wr32(kStation + Fh2AudioL7Layout::kRadioStationSelectedSongPtrOfs, kSongSelected);
  wr32(kRadioSys + Fh2AudioL7Layout::kRadioSystemPlayingSongPtrOfs, kSongPlaying);
  wr32(kRadioSys + Fh2AudioL7Layout::kRadioSystemStartPosMsOfs, 7777u);

  char key[96]{};
  uint32_t pos_ms = 0u;
  const char* src = "";
  // Positive: CRadioStation+308 wins immediately over rs+104 / st+300 with exact position_ms.
  assert(DecodeFh2RadioSongKeyAndPos(range_ok, rd32, rdf32, rd_bytes, kRadioSys, kStation, key,
                                     sizeof(key), pos_ms, &src));
  assert(std::string_view(key) == "pulse_brighter_days_mix");
  assert(std::string_view(src) == "st+308");
  assert(pos_ms >= 14599u && pos_ms <= 14601u);

  // Positive: when st+308 is null, st+300 (selected song on target station) wins over rs+104
  // so stale silent-station voice tracks never leak across station switches.
  wr32(kStation + Fh2AudioL7Layout::kRadioStationActiveSongPtrOfs, 0u);
  assert(DecodeFh2RadioSongKeyAndPos(range_ok, rd32, rdf32, rd_bytes, kRadioSys, kStation, key,
                                     sizeof(key), pos_ms, &src));
  assert(std::string_view(key) == "pulse_always_classixx" && std::string_view(src) == "st+300");

  // Positive: when st+308 and st+300 are null, fall back to rs+104.
  wr32(kStation + Fh2AudioL7Layout::kRadioStationSelectedSongPtrOfs, 0u);
  assert(DecodeFh2RadioSongKeyAndPos(range_ok, rd32, rdf32, rd_bytes, kRadioSys, kStation, key,
                                     sizeof(key), pos_ms, &src));
  assert(std::string_view(key) == "bass_01" && std::string_view(src) == "rs+104");

  // NC-V9-8: R4_Blank* silent-station key MUST be rejected when reject_blank=true!
  wr_str(kSongPlaying + Fh2AudioL7Layout::kRadioSongKeyOfs, "R4_Blank_02", 0u);
  assert(!DecodeFh2RadioSongKeyAndPos(range_ok, rd32, rdf32, rd_bytes, kRadioSys, kStation, key,
                                      sizeof(key), pos_ms, &src, /*reject_blank=*/true));
  assert(key[0] == '\0');
  // Allowed only when reject_blank=false (silent station itself).
  assert(DecodeFh2RadioSongKeyAndPos(range_ok, rd32, rdf32, rd_bytes, kRadioSys, kStation, key,
                                     sizeof(key), pos_ms, &src, /*reject_blank=*/false));
  assert(std::string_view(key) == "R4_Blank_02");
  // Restore valid key & st+300 for subsequent negative controls.
  wr_str(kSongPlaying + Fh2AudioL7Layout::kRadioSongKeyOfs, "bass_01", 0u);
  wr32(kStation + Fh2AudioL7Layout::kRadioStationSelectedSongPtrOfs, kSongSelected);
  wr32(kRadioSys + Fh2AudioL7Layout::kRadioSystemPlayingSongPtrOfs, 0u);

  // Positive: clamping to song_end_ms (sub_82D5F150 -> +104).
  uint32_t clamped_ms = 0u;
  assert(ComputeFh2RadioSongPositionMs(500.0f, 10.0f, 0.0f, 180000.0f, clamped_ms));
  assert(clamped_ms == 180000u);

  // Positive: ResolveFh2RadioTrackSyncDecision preserves position_ms on active station, clears on OFF.
  bool should_send = false;
  bool user_change = false;
  Fh2GuestRadioTrackSelection sel{};
  assert(ResolveFh2RadioTrackSyncDecision(0, 3, "pulse_brighter_days_mix", -1, "", -1, 3, "", -1,
                                          should_send, user_change, sel, 14600u));
  assert(should_send && user_change && sel.position_ms == 14600u &&
         std::string_view(sel.track_key) == "pulse_brighter_days_mix");
  assert(ResolveFh2RadioTrackSyncDecision(3, 3, "pulse_brighter_days_mix", -1, "", -1, 0,
                                          "pulse_brighter_days_mix", -1, should_send, user_change,
                                          sel, 14600u));
  assert(should_send && sel.is_off == 1u && sel.position_ms == 0u);

  // NC-V9-5: wrong vtable (e.g. interstitial CRadioTrack or corrupt ptr) MUST fail loudly!
  wr32(kSongSelected, 0x8214BA94u);
  assert(!DecodeFh2RadioSongKeyAndPos(range_ok, rd32, rdf32, rd_bytes, kRadioSys, kStation, key,
                                      sizeof(key), pos_ms, &src));
  assert(key[0] == '\0' && pos_ms == 0u);

  // NC-V9-6: negative or NaN elapsed clock MUST return false and position_ms = 0.
  assert(!ComputeFh2RadioSongPositionMs(10.0f, 20.0f, 0.0f, 180000.0f, clamped_ms));
  assert(clamped_ms == 0u);
  assert(!ComputeFh2RadioSongPositionMs(std::numeric_limits<float>::quiet_NaN(), 0.0f, 0.0f,
                                        180000.0f, clamped_ms));
  assert(clamped_ms == 0u);

  // NC-V9-7: valid rs+104 with invalid clock MUST fall back to rs+100 start_ms, NOT garbage.
  wr32(kRadioSys + Fh2AudioL7Layout::kRadioSystemPlayingSongPtrOfs, kSongPlaying);
  wrf32(kRadioSys + Fh2AudioL7Layout::kRadioSystemClockSecOfs,
        std::numeric_limits<float>::quiet_NaN());
  assert(DecodeFh2RadioSongKeyAndPos(range_ok, rd32, rdf32, rd_bytes, kRadioSys, kStation, key,
                                     sizeof(key), pos_ms, &src));
  assert(std::string_view(key) == "bass_01" && pos_ms == 7777u);
}

}  // namespace

int main() {
  TestCategoryIsolation();
  TestAuthMix10x22AndValidation();
  TestRadioPolicyAnd3dPaFeeds();
  TestAudioWorldResolution();
  TestGuestFirstRadioHudMerge();
  TestRadio3dSourceCollisionAndEngineTorque();
  TestAudioCaptureRelativeSkipTime();
  TestRadioRbTreeWalkAndTrackSyncV9();
  TestRadioMusicSongAndPositionSync();
  return 0;
}
