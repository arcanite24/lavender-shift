#pragma once

#include <shift/forzatech_render_api.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string_view>

namespace lavender_shift::native_renderer::forzatech_bridge {

// Verified Xbox 360 Forza Horizon 2 TU2 (4D530AA4) Stage 4 HUD, Skills, Fame/XP,
// Bucket List, Road Trip, SatNav, and Activity layouts.
// Every address, vtable, and offset below is traced directly from TU2 PPC codegen + Ghidra RTTI.
struct Fh2HudL6Layout {
  // Game component index globals (CGameComponent registry: [0x83422224] -> +4 -> +116 -> +0).
  static constexpr uint32_t kActivityMgrIdxGlobal = 0x834467ACu;    // sub_82655E88 (NOT 0x834467B4!)
  static constexpr uint32_t kHudInterfaceIdxGlobal = 0x834467B4u;   // sub_825C2C10 / sub_824C1498
  static constexpr uint32_t kSatNavIdxGlobal = 0x83446998u;         // CSatNav component index

  // CActivityComponent vector offsets (sub_82A2A4C8 / sub_82A2F840 / sub_824ED670).
  static constexpr uint32_t kActivityMgrBeginOfs = 36u;
  static constexpr uint32_t kActivityMgrEndOfs = 40u;

  // CHudInterfaceComponent status vector offsets (sub_824A17C8).
  static constexpr uint32_t kHudIfaceBeginOfs = 0u;
  static constexpr uint32_t kHudIfaceEndOfs = 4u;

  // Global TU2 radio HUD metadata struct populated by sub_8295C438 -> sub_8295C588 -> sub_825A3B90.
  static constexpr uint32_t kRadioHudInfoGlobal = 0x8344C7F8u;     // +28 seq, +32 track, +60 artist, +88 station, +92 delay_s
  static constexpr uint32_t kRadioHudLastSeqGlobal = 0x8344C454u;  // last consumed change_seq
  static constexpr uint32_t kRadioHudInfoTrackOfs = 32u;           // MSVC std::string (28 B)
  static constexpr uint32_t kRadioHudInfoArtistOfs = 60u;          // MSVC std::string (28 B)
  static constexpr uint32_t kRadioHudInfoStationOfs = 88u;         // int32_t station_id
  static constexpr uint32_t kRadioHudInfoMinSize = 97u;

  // Verified TU2 exact CHudStatus* allocation sizes (avoids 68 B over-read dropping 36 B statuses
  // allocated near an unmapped page boundary!).
  static constexpr uint32_t kHudStatusActivationPromptSize = 36u;  // sub_825C2310 (li r3, 36)
  static constexpr uint32_t kHudStatusRadioSize = 36u;             // sub_82822FD8 (li r3, 36)
  static constexpr uint32_t kHudStatusDestinationSize = 40u;       // sub_824B6AF0 (li r3, 40)
  static constexpr uint32_t kHudStatusAutosaveSize = 16u;
  static constexpr uint32_t kHudStatusCountdownSize = 20u;
  static constexpr uint32_t kHudStatusSatNavCommandsSize = 20u;
  static constexpr uint32_t kHudStatusDrivingFeatChainSize = 28u;  // sub_82A4F320 (+16 mult, +20 pts, +24 total)
  static constexpr uint32_t kHudStatusInstructionSize = 36u;
  static constexpr uint32_t kHudStatusCombinedNotifySize = 40u;
  static constexpr uint32_t kHudStatusSpeedCameraSize = 40u;
  static constexpr uint32_t kHudStatusDrivingFeatSize = 52u;

  // Live singletons & global flags (TU2 verified).
  static constexpr uint32_t kRaceFeatCompGlobal = 0x834467D8u;      // sub_827729D8 (vt 0x8204EC6C)
  static constexpr uint32_t kRaceFeatCompVtable = 0x8204EC6Cu;
  static constexpr uint32_t kRaceFeatChainMultOfs = 1364u;          // f32 (0x554, sub_82773FB0)
  static constexpr uint32_t kRaceFeatChainPtsOfs = 1372u;           // u32 (0x55C)
  static constexpr uint32_t kGameStateGlobal = 0x8344DA70u;         // g_game_state (+436 -> +4 mode)
  static constexpr uint32_t kGameStateModeStructOfs = 436u;         // sub_829D1FD0
  static constexpr uint32_t kGameStateModeByteOfs = 4u;             // 14 = Bucket List (sub_82A606A0)
  static constexpr uint8_t kGameStateModeBucketList = 14u;
  static constexpr uint32_t kInRoadTripProgressGlobal = 0x8344FE2Du;  // sub_82A8BC70

  // CWorld -> CFameManager* (sub_824A3DD0: +224, vt 0x820A20EC, sub_82A4CA48 / sub_82A4CA78).
  static constexpr uint32_t kWorldFameMgrOfs = 224u;
  static constexpr uint32_t kFameMgrVtable = 0x820A20ECu;
  static constexpr uint32_t kFameMgrPointsOfs = 4u;
  static constexpr uint32_t kFameMgrThresholdsOfs = 12u;            // uint32_t[251] (indices 1..250)
  static constexpr uint32_t kFameMgrMinSize = 0x414u;               // 1044 B

  // CCar WrongWay timers (sub_82506B78; +160 B shifted vs FH1 0x3C04 / 0x3C08).
  static constexpr uint32_t kCarWrongWayTimerOfs = 15524u;          // 0x3CA4
  static constexpr uint32_t kCarCorrectWayTimerOfs = 15528u;        // 0x3CA8

  // Verified TU2 IDisplayString vtables & CStringTableManager (sub_82E35290 / sub_82E34E90 / sub_82E310E8).
  static constexpr uint32_t kStringTableMgrGlobal = 0x835DB86Cu;        // *(u32*)0x835DB86C -> CStringTableManager*
  static constexpr uint32_t kStringTableMgrTablesOfs = 96u;             // +96 + table_index * 4 -> CStringTable*
  static constexpr uint8_t kLocStringInvalidTableIdx = 255u;            // CLocString+4 == 255 -> empty
  static constexpr uint32_t kLocStringTableIdxOfs = 4u;                 // u8 table_index
  static constexpr uint32_t kLocStringIdOfs = 8u;                       // u32 string_id (u16 key)
  static constexpr uint32_t kStringTableEntryStride = 6u;               // packed { u16 id_be; u32 wchar_off_be; }
  static constexpr uint32_t kStringTableMaxEntries = 65536u;            // u16 key space ceiling
  static constexpr uint32_t kNumUnitStringDirtyOfs = 38u;               // CNumUnitString+38 == 0 when formatted
  static constexpr uint32_t kNumUnitStringInnerOfs = 40u;               // CNumUnitString+40 embedded IDisplayString
  static constexpr uint32_t kVtUserString = 0x82001474u;                // CUserString (slot 7 = sub_8289AC98)
  static constexpr uint32_t kVtUserStringBuffer = 0x82020578u;          // CUserStringBuffer (slot 7 = sub_8289AC98)
  static constexpr uint32_t kVtTempBufferDisplayString = 0x8223EF08u;   // CTempBufferDisplayString (sub_8289AC98)
  static constexpr uint32_t kVtLocString = 0x8223EED8u;                 // CLocString (slot 7 = sub_82E35290)
  static constexpr uint32_t kVtNumUnitString = 0x8223F044u;             // CNumUnitString (slot 7 = sub_82E386A8)

  // Verified TU2 CHudStatus* vtables (Ghidra RTTI + PPC constructors).
  static constexpr uint32_t kVtHudDestination = 0x82007538u;            // CHudStatusDestination (sub_824B2660)
  static constexpr uint32_t kVtHudActivationPrompt = 0x820225C0u;
  static constexpr uint32_t kVtHudAutosave = 0x820225E0u;
  static constexpr uint32_t kVtHudCombinedNotification = 0x82022640u;
  static constexpr uint32_t kVtHudRadio = 0x82022680u;
  static constexpr uint32_t kVtHudCountdown = 0x820A6260u;
  static constexpr uint32_t kVtHudDrivingFeat = 0x820A0E0Cu;
  static constexpr uint32_t kVtHudDrivingFeatChain = 0x820A0E2Cu;
  static constexpr uint32_t kVtHudSpeedCamera = 0x820A0E4Cu;
  static constexpr uint32_t kVtHudSatNavCommands = 0x820B4538u;
  static constexpr uint32_t kVtHudInstructionSmall = 0x8201E7CCu;
  static constexpr uint32_t kVtHudInstructionLarge = 0x8201E7ECu;
  static constexpr uint32_t kVtHudInstructionInputHint = 0x8201E80Cu;

  // Verified TU2 CActivity* vtables (zero substring guessing!).
  static constexpr uint32_t kVtActDestination0 = 0x8200742Cu;       // ActivityDestination (Horizon Hub)
  static constexpr uint32_t kVtActDestination1 = 0x82007524u;       // ActivityDestination secondary iface
  static constexpr uint32_t kVtActDestinationArea = 0x82008014u;    // CActivityDestinationArea (HubTriggerZone)
  static constexpr uint32_t kVtActFestivalLocation = 0x8209EB4Cu;
  static constexpr uint32_t kVtActFestivalEntrance = 0x8209EAD4u;
  static constexpr uint32_t kVtActAutoshow = 0x8209E8C4u;
  static constexpr uint32_t kVtActPaintshop = 0x8209ED74u;
  static constexpr uint32_t kVtActWorkshop = 0x8209F384u;
  static constexpr uint32_t kVtActCarClub = 0x8209E9BCu;
  static constexpr uint32_t kVtActSpeedCamera0 = 0x8209FC08u;
  static constexpr uint32_t kVtActSpeedCamera1 = 0x8209FC1Cu;
  static constexpr uint32_t kVtActSpeedStunt = 0x8209F134u;
  static constexpr uint32_t kVtActAverageSpeed = 0x8209F9E4u;
  static constexpr uint32_t kVtActSpeedZone = 0x82008104u;
  static constexpr uint32_t kVtActRivalsAvgSpeedFest = 0x820A2D1Cu;
  static constexpr uint32_t kVtActRivalsAvgSpeedFree = 0x820A2D94u;
  static constexpr uint32_t kVtActFlyers0 = 0x8209EBC0u;
  static constexpr uint32_t kVtActFlyers1 = 0x8209EBD4u;
  static constexpr uint32_t kVtActBarnFind = 0x8209E93Cu;
  static constexpr uint32_t kVtActBucketlist0 = 0x82008CD0u;
  static constexpr uint32_t kVtActBucketlist1 = 0x82008CE4u;
  static constexpr uint32_t kVtActRoadTripController = 0x82008E04u;
  static constexpr uint32_t kVtActRaceActivation = 0x8209EFACu;
  static constexpr uint32_t kVtActRaceCentral = 0x8209F024u;
  static constexpr uint32_t kVtActStreetRaceHub = 0x8209F254u;
  static constexpr uint32_t kVtActCareerEventActivation = 0x8200D914u;
  static constexpr uint32_t kVtActPRStunt = 0x8209EE7Cu;
  static constexpr uint32_t kVtActGasStation0 = 0x8209FF28u;
  static constexpr uint32_t kVtActGasStation1 = 0x8209FF3Cu;

  // CActivityRoadTripController std::string offsets (sub_824C91F8).
  static constexpr uint32_t kRoadTripDestStr0Ofs = 312u;
  static constexpr uint32_t kRoadTripDestStr1Ofs = 340u;
};

// Decode & validate FH2 TU2 split-gear tachometer and speedometer telemetry.
// Rejects non-finite values, impossible RPMs/speeds, or out-of-range guest gear indices (> 9).
inline bool DecodeFh2TachAndGear(float rpm_rads, float red_rads, float max_rads, float speed_mps,
                                 uint8_t raw_gear, float& out_rpm, float& out_redline,
                                 float& out_max_rpm, float& out_speed_mps, int8_t& out_gear) {
  if (!std::isfinite(rpm_rads) || !std::isfinite(speed_mps)) return false;
  if (raw_gear > 9u) return false;
  constexpr float kRadToRpm = 9.5492966f;
  const float rpm = std::max(0.0f, rpm_rads * kRadToRpm);
  if (rpm > 25000.0f) return false;
  const float spd = std::fabs(speed_mps);
  if (spd > 200.0f) return false;
  const float red =
      (std::isfinite(red_rads) && red_rads > 100.0f && red_rads < 2600.0f) ? (red_rads * kRadToRpm)
                                                                            : 7000.0f;
  const float max_r =
      (std::isfinite(max_rads) && max_rads > 100.0f && max_rads < 2800.0f) ? (max_rads * kRadToRpm)
                                                                            : std::max(red + 1000.0f, 8500.0f);
  if (max_r < red) return false;
  out_rpm = rpm;
  out_redline = red;
  out_max_rpm = max_r;
  out_speed_mps = spd;
  out_gear = (raw_gear == 0u) ? int8_t(-1) : ((raw_gear == 9u) ? int8_t(0) : int8_t(raw_gear));
  return true;
}

// Evaluate TU2 WrongWay indicator from verified CCar +15524 / +15528 timers.
inline bool ComputeFh2WrongWay(bool in_race, float wrong_way_s, float correct_way_s) {
  if (!in_race) return false;
  if (!std::isfinite(wrong_way_s) || !std::isfinite(correct_way_s)) return false;
  if (wrong_way_s < 0.0f || correct_way_s < 0.0f) return false;
  return wrong_way_s >= 2.0f && correct_way_s < 2.0f;
}

// Decode TU2 CHudStatusCountdown (+16 f32 elapsed_s) into 947_HUD digit (3,2,1,4=GO,0=off).
inline uint8_t DecodeFh2CountdownDigit(float elapsed_s) {
  if (!std::isfinite(elapsed_s) || elapsed_s <= 0.0f || elapsed_s >= 5.0f) return 0u;
  if (elapsed_s <= 1.0f) return 3u;
  if (elapsed_s <= 2.0f) return 2u;
  if (elapsed_s <= 3.0f) return 1u;
  return 4u;
}

// Exact TU2 CFameManager rank/level decode (sub_82A4CA48 / sub_82A4CA78).
// thresholds_251[r] holds the required points for rank r (r=1..249, strictly decreasing with r).
inline bool DecodeFh2FameAndDriverLevel(uint32_t pts, const uint32_t thresholds_251[251],
                                        int32_t& out_rank, uint32_t& out_driver_level,
                                        uint32_t& out_next_pts, float& out_progress_01) {
  if (!thresholds_251 || pts >= 100000000u) return false;
  const uint32_t t249 = thresholds_251[249];
  const uint32_t t1 = thresholds_251[1];
  if (t249 == 0u || t1 <= t249) return false;
  int32_t rank = 250;
  if (pts >= t249) {
    for (int32_t r = 249; r >= 1; --r) {
      if (r < 249 && thresholds_251[r] < thresholds_251[r + 1]) return false;  // corrupted table
      if (pts >= thresholds_251[r]) {
        rank = r;
      } else {
        break;
      }
    }
  }
  const uint32_t cur_req = (rank >= 250) ? 0u : thresholds_251[rank];
  const uint32_t next_req = (rank <= 1) ? t1 : thresholds_251[rank - 1];
  const float prog = (rank <= 1)
                         ? 1.0f
                         : std::clamp(float(double(pts >= cur_req ? pts - cur_req : 0u) /
                                            double(next_req > cur_req ? next_req - cur_req : 1u)),
                                      0.0f, 1.0f);
  out_rank = rank;
  out_driver_level = uint32_t(251 - rank);  // 1..250 ascending driver level
  out_next_pts = next_req;
  out_progress_01 = prog;
  return true;
}

// Zero-heuristic TU2 CActivity* classification strictly by verified RTTI vtable.
// Returns false for unknown/null/corrupt vtables (never silently fabricates a POI icon!).
inline bool ClassifyFh2ActivityVtable(uint32_t vt, uint8_t& out_poi_icon_id,
                                      uint32_t& out_color_rgba, bool& out_skip_prompt) {
  out_poi_icon_id = 0xFFu;
  out_color_rgba = 0u;
  out_skip_prompt = false;
  switch (vt) {
    case Fh2HudL6Layout::kVtActDestination0:
    case Fh2HudL6Layout::kVtActDestination1:
    case Fh2HudL6Layout::kVtActDestinationArea:
    case Fh2HudL6Layout::kVtActFestivalLocation:
    case Fh2HudL6Layout::kVtActFestivalEntrance:
      out_poi_icon_id = 0u;  // Festival / Horizon Hub pink (H) pin
      out_color_rgba = 0xFFFF2A9Du;
      return true;
    case Fh2HudL6Layout::kVtActAutoshow:
    case Fh2HudL6Layout::kVtActPaintshop:
    case Fh2HudL6Layout::kVtActWorkshop:
    case Fh2HudL6Layout::kVtActCarClub:
      out_poi_icon_id = 2u;  // Garage / Autoshow / Paintshop
      out_color_rgba = 0xFFF2F4F8u;
      return true;
    case Fh2HudL6Layout::kVtActSpeedCamera0:
    case Fh2HudL6Layout::kVtActSpeedCamera1:
    case Fh2HudL6Layout::kVtActSpeedStunt:
      out_poi_icon_id = 10u;  // Speed Trap
      out_color_rgba = 0xFFFFB038u;
      out_skip_prompt = true;
      return true;
    case Fh2HudL6Layout::kVtActAverageSpeed:
    case Fh2HudL6Layout::kVtActSpeedZone:
    case Fh2HudL6Layout::kVtActRivalsAvgSpeedFest:
    case Fh2HudL6Layout::kVtActRivalsAvgSpeedFree:
      out_poi_icon_id = 11u;  // Speed Zone
      out_color_rgba = 0xFFFFB038u;
      out_skip_prompt = true;
      return true;
    case Fh2HudL6Layout::kVtActFlyers0:
    case Fh2HudL6Layout::kVtActFlyers1:
      out_poi_icon_id = 12u;  // Bonus / XP / Fast Travel Board
      out_color_rgba = 0xFF80F0FFu;
      out_skip_prompt = true;
      return true;
    case Fh2HudL6Layout::kVtActBarnFind:
      out_poi_icon_id = 13u;  // Barn Find
      out_color_rgba = 0xFFE8B060u;
      out_skip_prompt = true;
      return true;
    case Fh2HudL6Layout::kVtActBucketlist0:
    case Fh2HudL6Layout::kVtActBucketlist1:
      out_poi_icon_id = 7u;  // Bucket List challenge
      out_color_rgba = 0xFF40D8FFu;
      return true;
    case Fh2HudL6Layout::kVtActRaceActivation:
    case Fh2HudL6Layout::kVtActRaceCentral:
    case Fh2HudL6Layout::kVtActStreetRaceHub:
    case Fh2HudL6Layout::kVtActCareerEventActivation:
    case Fh2HudL6Layout::kVtActPRStunt:
      out_poi_icon_id = 7u;  // Event / Race / Championship
      out_color_rgba = 0xFF28E0FFu;
      out_skip_prompt = (vt == Fh2HudL6Layout::kVtActPRStunt);
      return true;
    case Fh2HudL6Layout::kVtActGasStation0:
    case Fh2HudL6Layout::kVtActGasStation1:
      out_poi_icon_id = 2u;
      out_color_rgba = 0xFFC0C8D0u;
      out_skip_prompt = true;
      return true;
    default:
      return false;
  }
}

// Exact minimum readable byte size for each verified TU2 CHudStatus* vtable.
// Returns 0 for unknown/unrecognized vtables so callers never over-read past a 36 B status.
inline uint32_t Fh2HudStatusMinSize(uint32_t vt) {
  switch (vt) {
    case Fh2HudL6Layout::kVtHudAutosave:
      return Fh2HudL6Layout::kHudStatusAutosaveSize;
    case Fh2HudL6Layout::kVtHudCountdown:
      return Fh2HudL6Layout::kHudStatusCountdownSize;
    case Fh2HudL6Layout::kVtHudSatNavCommands:
      return Fh2HudL6Layout::kHudStatusSatNavCommandsSize;
    case Fh2HudL6Layout::kVtHudDrivingFeatChain:
      return Fh2HudL6Layout::kHudStatusDrivingFeatChainSize;
    case Fh2HudL6Layout::kVtHudActivationPrompt:
      return Fh2HudL6Layout::kHudStatusActivationPromptSize;
    case Fh2HudL6Layout::kVtHudRadio:
      return Fh2HudL6Layout::kHudStatusRadioSize;
    case Fh2HudL6Layout::kVtHudDestination:
      return Fh2HudL6Layout::kHudStatusDestinationSize;
    case Fh2HudL6Layout::kVtHudInstructionSmall:
    case Fh2HudL6Layout::kVtHudInstructionLarge:
    case Fh2HudL6Layout::kVtHudInstructionInputHint:
      return Fh2HudL6Layout::kHudStatusInstructionSize;
    case Fh2HudL6Layout::kVtHudCombinedNotification:
      return Fh2HudL6Layout::kHudStatusCombinedNotifySize;
    case Fh2HudL6Layout::kVtHudSpeedCamera:
      return Fh2HudL6Layout::kHudStatusSpeedCameraSize;
    case Fh2HudL6Layout::kVtHudDrivingFeat:
      return Fh2HudL6Layout::kHudStatusDrivingFeatSize;
    default:
      return 0u;
  }
}

// Verified TU2 CHudStatusDrivingFeat (0x820A0E0C, 52 B; ctor sub_82A4F1F8, complete sub_82A4C848,
// fail sub_82A4C868, set_name sub_82A53750, Anark consumer sub_8279FAC0 / sub_827A8150):
//   +12 u8  finalized  (0=in-progress, 1=completed via sub_82A4C848 or failed via sub_82A4C868)
//   +16 ptr IDisplayString* feat_name (populated by sub_82A53750 from feat_def+40)
//   +20 f32 multiplier
//   +24 u32 feat_points
//   +28 u32 chain_total_points
//   +32 u32 category   (0=normal, 1=internal/ignored by sub_8279FDC0, 2=combo when 27<=tid<55)
//   +36 u8  skill_type_id
//   +40 f32 display_age_s (ticked by sub_82A4C8A0; reset to 0 on state transition in sub_82A4C880)
//   +44 u32 state      (0=pending_show, 1=showing, 2=shown/holding, 3=failed, 4=done/pending_remove)
//   +48 u8  completed  (1=awarded/ready to display — NOT chain-banked!)
//   +49 u8  added_to_chain (1=applied to CHudStatusDrivingFeatChain in sub_82799F00)
inline bool ShouldAcceptFh2DrivingFeatStatus(uint8_t finalized, uint8_t completed, uint32_t fcat,
                                             uint32_t fstate, int32_t pts, float age_s) {
  if (fcat == 1u || fstate >= 4u) return false;
  if (!std::isfinite(age_s) || age_s < 0.0f) return false;
  if (fstate == 3u) return finalized != 0u;
  return finalized != 0u && completed != 0u && pts > 0 && pts < 1000000;
}

// Verified TU2 CHudStatusRadio (0x82022680) lifecycle (sub_827A4528 -> sub_8269B8B0 -> sub_825C02E0):
// Anark sets status+12 = 1 on the VERY FIRST frame it displays the radio toast and keeps the
// CHudStatusRadio object inside CHudInterfaceComponent's vector for the entire on-screen duration,
// removing & destroying it only when the Anark widget finishes hiding. Therefore presence in the
// vector (for both consumed_flag == 0 and == 1) is the exact retail Xenos radio toast visibility.
inline bool ShouldAcceptFh2RadioStatus(uint8_t consumed_by_anark) {
  return consumed_by_anark <= 1u;
}

// Verified TU2 CHudStatusDestination (0x82007538, 40 B; sub_824C1040):
//   +12 = base dismiss byte (0 = live)
//   +24 = done/dismissed flag (0 = live)
//   +25 = active flag (1 = live Road Trip destination banner)
inline bool ShouldAcceptFh2DestinationStatus(uint8_t base_dismiss, uint8_t done_flag,
                                             uint8_t active_flag) {
  return base_dismiss == 0u && done_flag == 0u && active_flag == 1u;
}

// Exact TU2 CLocString (0x8223EED8) -> CStringTableManager (0x835DB86C) -> CStringTable::Lookup
// (sub_82E35290 -> sub_82E34E90 -> sub_82C06D00 / sub_82E310E8).
// Resolves (table_index, string_id) to the guest virtual address of the UTF-16BE string, or 0 on
// any invalid/unloaded/missing entry (zero silent fallbacks).
template <typename ReadBeU32Fn, typename ReadBeU16Fn>
inline uint32_t ResolveFh2LocStringWcharPtr(uint8_t table_index, uint32_t string_id,
                                            ReadBeU32Fn&& read_be_u32,
                                            ReadBeU16Fn&& read_be_u16) {
  if (table_index == Fh2HudL6Layout::kLocStringInvalidTableIdx) return 0u;
  uint32_t mgr = 0u;
  if (!read_be_u32(Fh2HudL6Layout::kStringTableMgrGlobal, mgr) || mgr == 0u || (mgr & 3u) != 0u) {
    return 0u;
  }
  uint32_t tbl = 0u;
  const uint32_t tbl_slot =
      mgr + Fh2HudL6Layout::kStringTableMgrTablesOfs + uint32_t(table_index) * 4u;
  if (!read_be_u32(tbl_slot, tbl) || tbl == 0u || (tbl & 3u) != 0u) return 0u;
  uint32_t tbl_state = 0u;
  if (!read_be_u32(tbl + 12u, tbl_state) || tbl_state != 0u) return 0u;
  uint32_t header = 0u;
  uint32_t entries = 0u;
  uint32_t wchar_base = 0u;
  if (!read_be_u32(tbl + 0u, header) || header == 0u) return 0u;
  if (!read_be_u32(tbl + 4u, entries) || entries == 0u) return 0u;
  if (!read_be_u32(tbl + 8u, wchar_base) || wchar_base == 0u || (wchar_base & 1u) != 0u) {
    return 0u;
  }
  uint32_t entry_count = 0u;
  if (!read_be_u32(header + 4u, entry_count) || entry_count == 0u ||
      entry_count > Fh2HudL6Layout::kStringTableMaxEntries) {
    return 0u;
  }
  const uint16_t key_id = static_cast<uint16_t>(string_id & 0xFFFFu);
  uint32_t lo = 0u;
  uint32_t hi = entry_count;
  while (lo < hi) {
    const uint32_t mid = lo + (hi - lo) / 2u;
    const uint32_t elem_addr = entries + mid * Fh2HudL6Layout::kStringTableEntryStride;
    uint16_t elem_id = 0u;
    if (!read_be_u16(elem_addr, elem_id)) return 0u;
    if (key_id < elem_id) {
      hi = mid;
    } else if (key_id > elem_id) {
      lo = mid + 1u;
    } else {
      uint32_t wchar_off = 0u;
      if (!read_be_u32(elem_addr + 2u, wchar_off)) return 0u;
      if (wchar_off > 0x0FFFFFFFu) return 0u;
      return wchar_base + (wchar_off << 1u);
    }
  }
  return 0u;
}

// Transliterate common Latin-1 accented letters (e.g. French/Italian FH2 location names like
// "Côte d'Azur") cleanly to ASCII instead of emitting '?'.
inline char TransliterateFh2Latin1(uint16_t ch) {
  switch (ch) {
    case 0x00C0u: case 0x00C1u: case 0x00C2u: case 0x00C3u: case 0x00C4u: case 0x00C5u: return 'A';
    case 0x00C7u: return 'C';
    case 0x00C8u: case 0x00C9u: case 0x00CAu: case 0x00CBu: return 'E';
    case 0x00CCu: case 0x00CDu: case 0x00CEu: case 0x00CFu: return 'I';
    case 0x00D1u: return 'N';
    case 0x00D2u: case 0x00D3u: case 0x00D4u: case 0x00D5u: case 0x00D6u: return 'O';
    case 0x00D9u: case 0x00DAu: case 0x00DBu: case 0x00DCu: return 'U';
    case 0x00DDu: return 'Y';
    case 0x00E0u: case 0x00E1u: case 0x00E2u: case 0x00E3u: case 0x00E4u: case 0x00E5u: return 'a';
    case 0x00E7u: return 'c';
    case 0x00E8u: case 0x00E9u: case 0x00EAu: case 0x00EBu: return 'e';
    case 0x00ECu: case 0x00EDu: case 0x00EEu: case 0x00EFu: return 'i';
    case 0x00F1u: return 'n';
    case 0x00F2u: case 0x00F3u: case 0x00F4u: case 0x00F5u: case 0x00F6u: return 'o';
    case 0x00F9u: case 0x00FAu: case 0x00FBu: case 0x00FCu: return 'u';
    case 0x00FDu: case 0x00FFu: return 'y';
    default: return '?';
  }
}

// Decode a big-endian-converted UTF-16 sequence from retail FH2 TU2 StringHandle memory.
// Strips Xbox 360 Private Use Area controller button glyphs (0xE000..0xF8FF), zero-width/BOM
// markers (0x200B..0x200F, 0xFEFF), Unicode UI icon symbols (0x2190..0x27BF), inline `<...>`
// rich-text tags, and normalizes typographic punctuation/newlines/Latin-1 accents so retail
// localized CTA strings (e.g. "Enter Race", "Cote d'Azur") never get dropped, while rejecting
// binary garbage, control bytes, surrogates, and non-Latin pointers loudly.
inline bool SanitizeFh2WideStringToAscii(const uint16_t* units, size_t unit_count, char* out,
                                         size_t out_size) {
  if (!units || !out || out_size < 2u) return false;
  out[0] = '\0';
  size_t n = 0u;
  bool prev_space = true;
  bool in_tag = false;
  for (size_t i = 0u; i < unit_count && n + 1u < out_size; ++i) {
    const uint16_t ch = units[i];
    if (ch == 0u) break;
    if (in_tag) {
      if (ch == '>') in_tag = false;
      continue;
    }
    if (ch == '<') {
      in_tag = true;
      continue;
    }
    // Skip zero-width spaces / directional marks / UTF-16 BOM cleanly.
    if ((ch >= 0x200Bu && ch <= 0x200Fu) || ch == 0xFEFFu) {
      continue;
    }
    // Skip Xbox 360 Private Use Area button glyphs (0xE000..0xF8FF) and Unicode UI button/arrow
    // dingbats (0x2190..0x27BF) cleanly without dropping the surrounding CTA text.
    if ((ch >= 0xE000u && ch <= 0xF8FFu) || (ch >= 0x2190u && ch <= 0x27BFu)) {
      if (!prev_space && n > 0u && n + 1u < out_size) {
        out[n++] = ' ';
        prev_space = true;
      }
      continue;
    }
    char mapped = 0;
    if (ch == 0x00A0u || ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n') {
      mapped = ' ';
    } else if (ch == 0x2018u || ch == 0x2019u) {
      mapped = '\'';
    } else if (ch == 0x201Cu || ch == 0x201Du) {
      mapped = '"';
    } else if (ch == 0x2013u || ch == 0x2014u) {
      mapped = '-';
    } else if (ch == 0x2026u) {
      mapped = '.';
    } else if (ch >= 0x20u && ch <= 0x7Eu) {
      mapped = static_cast<char>(ch);
    } else if (ch >= 0xFF01u && ch <= 0xFF5Eu) {
      mapped = static_cast<char>(ch - 0xFF01u + 0x21u);
    } else if (ch > 0x7Eu && ch <= 0x024Fu) {
      mapped = TransliterateFh2Latin1(ch);
    } else {
      out[0] = '\0';
      return false;
    }
    if (mapped == ' ') {
      if (prev_space) continue;
      prev_space = true;
    } else {
      prev_space = false;
    }
    out[n++] = mapped;
  }
  while (n > 0u && out[n - 1u] == ' ') --n;
  out[n] = '\0';
  return n >= 2u;
}

// Verified TU2 CHudStatusActivationPrompt (0x820225C0) visibility decision:
//   +12 = dismiss_requested (1 when car leaves trigger zone; sub_82A54EF8)
//   +32 = is_locked_prompt
//   +33 = active/transition flag, +34 = Anark is_shown flag.
// Under Stage 4 native HUD, accept any non-dismissed, non-locked prompt with live text
// even before Anark ticks +34 (fixes missing "SISTERON / HUB" prompt on entry frames).
inline bool ShouldShowFh2ActivationPrompt(uint8_t dismiss_requested, uint8_t is_locked,
                                          uint8_t flag33, uint8_t is_shown, bool has_text) {
  if (dismiss_requested != 0u || is_locked != 0u || !has_text) return false;
  return (is_shown != 0u) || (flag33 != 0u) || has_text;
}

// Guard against hardcoded FH1 leftover strings leaking into FH2 Stage 4 HUD prompts/destinations.
inline bool ContainsForbiddenFh1HudString(std::string_view text) {
  auto contains_ci = [&](std::string_view needle) -> bool {
    if (needle.empty() || text.size() < needle.size()) return false;
    for (size_t i = 0u; i + needle.size() <= text.size(); ++i) {
      bool ok = true;
      for (size_t j = 0u; j < needle.size(); ++j) {
        unsigned char a = static_cast<unsigned char>(text[i + j]);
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
  return contains_ci("dak's garage") || contains_ci("daks garage") ||
         contains_ci("horizon outpost") || contains_ci("red rock") ||
         contains_ci("carson") || contains_ci("colorado");
}

// Validate ShiftHorizonHudExt invariants before submitting to Native ForzaTech ABI v24.
inline bool ValidateFh2HorizonHudExt(const ShiftHorizonHudExt& ext) {
  if (!std::isfinite(ext.skill_multiplier) || ext.skill_multiplier < 0.0f ||
      ext.skill_multiplier > 20.0f) {
    return false;
  }
  if (ext.skill_bank < 0 || ext.skill_bank >= 10000000) return false;
  if (ext.xp_total >= 100000000u) return false;
  if (ext.driver_level > 999u) return false;
  if (ext.bucket_list_active > 1u) return false;
  if (ContainsForbiddenFh1HudString(ext.road_trip_dest)) return false;
  if (ContainsForbiddenFh1HudString(ext.satnav_prompt)) return false;
  return true;
}

}  // namespace lavender_shift::native_renderer::forzatech_bridge
