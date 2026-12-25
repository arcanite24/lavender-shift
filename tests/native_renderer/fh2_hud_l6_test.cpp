#include "native_renderer/forzatech_bridge/fh2_hud_l6.h"

#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <vector>

namespace {

using namespace lavender_shift::native_renderer::forzatech_bridge;

bool Near(float a, float b, float eps = 1e-2f) { return std::fabs(a - b) <= eps; }

void TestTachAndSplitGear() {
  float rpm = 0.0f, red = 0.0f, max_r = 0.0f, spd = 0.0f;
  int8_t gear = 0;

  // Positive: 6000 RPM, 7500 redline, 9000 max, 42.5 m/s, 4th gear.
  assert(DecodeFh2TachAndGear(628.3185f, 785.3982f, 942.4778f, 42.5f, 4u, rpm, red, max_r, spd,
                              gear));
  assert(Near(rpm, 6000.0f, 1.0f));
  assert(Near(red, 7500.0f, 1.0f));
  assert(Near(max_r, 9000.0f, 1.0f));
  assert(Near(spd, 42.5f, 0.01f));
  assert(gear == 4);

  // Reverse (0 -> -1) and Neutral (9 -> 0).
  assert(DecodeFh2TachAndGear(100.0f, 750.0f, 900.0f, -5.0f, 0u, rpm, red, max_r, spd, gear));
  assert(gear == -1 && Near(spd, 5.0f));
  assert(DecodeFh2TachAndGear(90.0f, 750.0f, 900.0f, 0.0f, 9u, rpm, red, max_r, spd, gear));
  assert(gear == 0);

  // NC-L6-1: Corrupt gear (> 9), NaN RPM/speed, impossible RPM/speed, max < redline MUST fail!
  assert(!DecodeFh2TachAndGear(628.0f, 785.0f, 942.0f, 42.5f, 10u, rpm, red, max_r, spd, gear));
  assert(!DecodeFh2TachAndGear(std::numeric_limits<float>::quiet_NaN(), 785.0f, 942.0f, 42.5f, 3u,
                               rpm, red, max_r, spd, gear));
  assert(!DecodeFh2TachAndGear(628.0f, 785.0f, 942.0f, std::numeric_limits<float>::quiet_NaN(), 3u,
                               rpm, red, max_r, spd, gear));
  assert(!DecodeFh2TachAndGear(3000.0f, 785.0f, 942.0f, 42.5f, 3u, rpm, red, max_r, spd, gear));
  assert(!DecodeFh2TachAndGear(628.0f, 785.0f, 942.0f, 250.0f, 3u, rpm, red, max_r, spd, gear));
  assert(!DecodeFh2TachAndGear(628.0f, 900.0f, 700.0f, 42.5f, 3u, rpm, red, max_r, spd, gear));
}

void TestWrongWayAndCountdown() {
  // Positive WrongWay.
  assert(ComputeFh2WrongWay(true, 2.5f, 0.0f));
  assert(!ComputeFh2WrongWay(false, 2.5f, 0.0f));
  assert(!ComputeFh2WrongWay(true, 1.9f, 0.0f));
  assert(!ComputeFh2WrongWay(true, 2.5f, 2.1f));

  // NC-L6-2: NaN or negative timers MUST never trigger WrongWay.
  assert(!ComputeFh2WrongWay(true, std::numeric_limits<float>::quiet_NaN(), 0.0f));
  assert(!ComputeFh2WrongWay(true, 3.0f, -0.5f));

  // Positive Countdown.
  assert(DecodeFh2CountdownDigit(0.5f) == 3u);
  assert(DecodeFh2CountdownDigit(1.5f) == 2u);
  assert(DecodeFh2CountdownDigit(2.5f) == 1u);
  assert(DecodeFh2CountdownDigit(3.5f) == 4u);

  // NC-L6-3: Out-of-range or NaN elapsed_s returns 0.
  assert(DecodeFh2CountdownDigit(0.0f) == 0u);
  assert(DecodeFh2CountdownDigit(-1.0f) == 0u);
  assert(DecodeFh2CountdownDigit(5.0f) == 0u);
  assert(DecodeFh2CountdownDigit(std::numeric_limits<float>::quiet_NaN()) == 0u);
}

void TestFameAndDriverLevel() {
  uint32_t table[251]{};
  for (uint32_t r = 1u; r <= 249u; ++r) {
    table[r] = (250u - r) * 1000u;  // r=249 -> 1000, r=248 -> 2000, ..., r=1 -> 249000
  }
  int32_t rank = 0;
  uint32_t lvl = 0u, next_pts = 0u;
  float prog = 0.0f;

  // Positive: 2500 pts -> rank 248 (between 2000 and 3000), driver_level 3, prog 0.5.
  assert(DecodeFh2FameAndDriverLevel(2500u, table, rank, lvl, next_pts, prog));
  assert(rank == 248 && lvl == 3u && next_pts == 3000u && Near(prog, 0.5f));

  // Positive: rank 1 cap.
  assert(DecodeFh2FameAndDriverLevel(300000u, table, rank, lvl, next_pts, prog));
  assert(rank == 1 && lvl == 250u && Near(prog, 1.0f));

  // NC-L6-4: Null table, zero t249, corrupted non-monotonic table, huge pts MUST fail!
  assert(!DecodeFh2FameAndDriverLevel(2500u, nullptr, rank, lvl, next_pts, prog));
  assert(!DecodeFh2FameAndDriverLevel(200000000u, table, rank, lvl, next_pts, prog));
  uint32_t bad_table[251]{};
  assert(!DecodeFh2FameAndDriverLevel(2500u, bad_table, rank, lvl, next_pts, prog));
  table[240] = 500u;  // breaks monotonicity
  assert(!DecodeFh2FameAndDriverLevel(20000u, table, rank, lvl, next_pts, prog));
}

void TestActivityVtableClassification() {
  uint8_t icon = 0xFFu;
  uint32_t col = 0u;
  bool skip = false;

  assert(ClassifyFh2ActivityVtable(Fh2HudL6Layout::kVtActFestivalLocation, icon, col, skip));
  assert(icon == 0u && !skip);
  assert(ClassifyFh2ActivityVtable(Fh2HudL6Layout::kVtActDestination0, icon, col, skip));
  assert(icon == 0u && col == 0xFFFF2A9Du && !skip);
  assert(ClassifyFh2ActivityVtable(Fh2HudL6Layout::kVtActDestination1, icon, col, skip));
  assert(icon == 0u && col == 0xFFFF2A9Du && !skip);
  assert(ClassifyFh2ActivityVtable(Fh2HudL6Layout::kVtActDestinationArea, icon, col, skip));
  assert(icon == 0u && col == 0xFFFF2A9Du && !skip);
  assert(ClassifyFh2ActivityVtable(Fh2HudL6Layout::kVtActAutoshow, icon, col, skip));
  assert(icon == 2u && !skip);
  assert(ClassifyFh2ActivityVtable(Fh2HudL6Layout::kVtActSpeedCamera0, icon, col, skip));
  assert(icon == 10u && skip);
  assert(ClassifyFh2ActivityVtable(Fh2HudL6Layout::kVtActSpeedZone, icon, col, skip));
  assert(icon == 11u && skip);
  assert(ClassifyFh2ActivityVtable(Fh2HudL6Layout::kVtActFlyers0, icon, col, skip));
  assert(icon == 12u && skip);
  assert(ClassifyFh2ActivityVtable(Fh2HudL6Layout::kVtActBarnFind, icon, col, skip));
  assert(icon == 13u && skip);
  assert(ClassifyFh2ActivityVtable(Fh2HudL6Layout::kVtActBucketlist0, icon, col, skip));
  assert(icon == 7u && !skip);

  // NC-L6-5: Unknown/null/bogus vtables MUST fail loudly (zero silent POI fabrication!).
  assert(!ClassifyFh2ActivityVtable(0u, icon, col, skip));
  assert(!ClassifyFh2ActivityVtable(0xDEADBEEFu, icon, col, skip));
  assert(!ClassifyFh2ActivityVtable(Fh2HudL6Layout::kVtHudActivationPrompt, icon, col, skip));
}

void TestHorizonHudExtAndNoFh1Strings() {
  ShiftHorizonHudExt ext{};
  ext.xp_total = 42500u;
  ext.driver_level = 18u;
  ext.xp_next_level = 45000u;
  ext.skill_multiplier = 3.5f;
  ext.skill_bank = 12500;
  ext.bucket_list_active = 1u;
  std::snprintf(ext.road_trip_dest, sizeof(ext.road_trip_dest), "Castelletto");
  std::snprintf(ext.satnav_prompt, sizeof(ext.satnav_prompt), "Turn right in 200 m");
  assert(ValidateFh2HorizonHudExt(ext));

  // NC-L6-6: Corrupt multiplier/bank/bucket_list OR FH1 leftover strings MUST fail loudly!
  ShiftHorizonHudExt bad = ext;
  bad.skill_multiplier = std::numeric_limits<float>::quiet_NaN();
  assert(!ValidateFh2HorizonHudExt(bad));

  bad = ext;
  bad.skill_multiplier = 50.0f;
  assert(!ValidateFh2HorizonHudExt(bad));

  bad = ext;
  bad.skill_bank = -100;
  assert(!ValidateFh2HorizonHudExt(bad));

  bad = ext;
  bad.bucket_list_active = 2u;
  assert(!ValidateFh2HorizonHudExt(bad));

  bad = ext;
  std::snprintf(bad.road_trip_dest, sizeof(bad.road_trip_dest), "HORIZON OUTPOST");
  assert(!ValidateFh2HorizonHudExt(bad));

  bad = ext;
  std::snprintf(bad.satnav_prompt, sizeof(bad.satnav_prompt), "Head to Dak's Garage in Colorado");
  assert(!ValidateFh2HorizonHudExt(bad));
  assert(ContainsForbiddenFh1HudString("DAK'S GARAGE"));
  assert(ContainsForbiddenFh1HudString("Red Rock Outpost"));
  assert(!ContainsForbiddenFh1HudString("Nice Massena"));
}

void TestWideStringSanitization() {
  char out[64]{};
  // Positive: retail FH2 CTA with leading Xbox 360 Private Use Area X-button glyph (0xE002).
  const uint16_t enter_race[] = {0xE002u, ' ', 'E', 'n', 't', 'e', 'r', ' ', 'R', 'a', 'c', 'e', 0u};
  assert(SanitizeFh2WideStringToAscii(enter_race, 13u, out, sizeof(out)));
  assert(std::string_view(out) == "Enter Race");

  // Positive: typographic apostrophe & em-dash.
  const uint16_t curly[] = {'C', 'o', 't', 'e', ' ', 'd', 0x2019u, 'A', 'z', 'u', 'r', 0x2014u, '1', 0u};
  assert(SanitizeFh2WideStringToAscii(curly, 14u, out, sizeof(out)));
  assert(std::string_view(out) == "Cote d'Azur-1");

  // Positive: inline rich-text icon tag + newline in CTA string.
  const uint16_t tagged[] = {'<', 'i', 'c', 'o', 'n', '>', '\n', 'E', 'n', 't', 'e', 'r', ' ',
                             'R', 'a', 'c', 'e', 0u};
  assert(SanitizeFh2WideStringToAscii(tagged, 18u, out, sizeof(out)));
  assert(std::string_view(out) == "Enter Race");

  // Positive: Unicode button symbol (0x25C6) + zero-width/BOM + Latin-1 accents ("Côte d'Azur").
  const uint16_t unicode_cta[] = {0xFEFFu, 0x25C6u, 0x200Bu, ' ', 'E', 'n', 't', 'e', 'r', ' ',
                                  'R', 'a', 'c', 'e', 0u};
  assert(SanitizeFh2WideStringToAscii(unicode_cta, 15u, out, sizeof(out)));
  assert(std::string_view(out) == "Enter Race");
  const uint16_t french[] = {'C', 0x00F4u, 't', 'e', ' ', 'd', 0x2019u, 'A', 'z', 'u', 'r', 0u};
  assert(SanitizeFh2WideStringToAscii(french, 12u, out, sizeof(out)));
  assert(std::string_view(out) == "Cote d'Azur");

  // Positive: CHudStatusActivationPrompt visibility (entry frame with +34==0 vs dismissed +12==1).
  assert(ShouldShowFh2ActivationPrompt(0u, 0u, 0u, 1u, true));
  assert(ShouldShowFh2ActivationPrompt(0u, 0u, 0u, 0u, true));  // Sisteron Hub entry frame!
  // NC-L6-8: Dismissed (+12==1), locked (+32==1), or empty prompt MUST stay hidden!
  assert(!ShouldShowFh2ActivationPrompt(1u, 0u, 1u, 1u, true));
  assert(!ShouldShowFh2ActivationPrompt(0u, 1u, 1u, 1u, true));
  assert(!ShouldShowFh2ActivationPrompt(0u, 0u, 1u, 1u, false));

  // Positive + NC-L6-9: Exact verified TU2 per-status struct sizes (36 B for Radio & ActivationPrompt,
  // 40 B for Destination, preventing 68 B over-read drops near unmapped page ends; unknown vtable -> 0).
  assert(Fh2HudStatusMinSize(Fh2HudL6Layout::kVtHudActivationPrompt) == 36u);
  assert(Fh2HudStatusMinSize(Fh2HudL6Layout::kVtHudRadio) == 36u);
  assert(Fh2HudStatusMinSize(Fh2HudL6Layout::kVtHudDestination) == 40u);
  assert(Fh2HudStatusMinSize(Fh2HudL6Layout::kVtHudDrivingFeat) == 52u);
  assert(Fh2HudStatusMinSize(Fh2HudL6Layout::kVtHudDrivingFeatChain) == 28u);
  assert(Fh2HudStatusMinSize(Fh2HudL6Layout::kVtHudCombinedNotification) == 40u);
  assert(Fh2HudStatusMinSize(Fh2HudL6Layout::kVtHudAutosave) == 16u);
  assert(Fh2HudStatusMinSize(0xDEADBEEFu) == 0u);

  // Positive + NC-L6-10: CHudStatusRadio remains live on screen with st+12==1 (set by sub_8269B8B0
  // on frame 0 until Anark removes it via sub_825C02E0); corrupt byte > 1 fails loudly!
  assert(ShouldAcceptFh2RadioStatus(0u));
  assert(ShouldAcceptFh2RadioStatus(1u));
  assert(!ShouldAcceptFh2RadioStatus(2u));
  assert(!ShouldAcceptFh2RadioStatus(0xFFu));

  // Positive + NC-L6-11: CHudStatusDestination (0x82007538, 40 B) Road Trip destination gating.
  assert(ShouldAcceptFh2DestinationStatus(0u, 0u, 1u));
  assert(!ShouldAcceptFh2DestinationStatus(1u, 0u, 1u));
  assert(!ShouldAcceptFh2DestinationStatus(0u, 1u, 1u));
  assert(!ShouldAcceptFh2DestinationStatus(0u, 0u, 0u));
  assert(!ShouldAcceptFh2DestinationStatus(0u, 0u, 2u));

  // Positive + NC-L6-16: CHudStatusDrivingFeat (0x820A0E0C, 52 B; sub_82A4C848 / sub_82A4C868):
  // Completed feats ("Near Miss 100") have +12 finalized==1 AND +48 completed==1!
  assert(ShouldAcceptFh2DrivingFeatStatus(1u, 1u, 0u, 0u, 100, 0.0f));   // Frame-0 completed Near Miss
  assert(ShouldAcceptFh2DrivingFeatStatus(1u, 1u, 0u, 1u, 100, 0.45f));  // Showing Near Miss 100
  assert(ShouldAcceptFh2DrivingFeatStatus(1u, 1u, 2u, 2u, 500, 1.2f));   // Holding combo skill
  assert(ShouldAcceptFh2DrivingFeatStatus(1u, 0u, 0u, 3u, 0, 0.0f));     // Failed feat (sub_82A4C868)
  // Negative controls: unfinalized (+12==0), uncompleted (+48==0), ignored category (fcat==1),
  // done (fstate>=4), zero/oversized pts, or negative/NaN age MUST be rejected!
  assert(!ShouldAcceptFh2DrivingFeatStatus(0u, 0u, 0u, 0u, 0, 0.0f));
  assert(!ShouldAcceptFh2DrivingFeatStatus(0u, 1u, 0u, 1u, 100, 0.2f));
  assert(!ShouldAcceptFh2DrivingFeatStatus(1u, 0u, 0u, 0u, 100, 0.2f));
  assert(!ShouldAcceptFh2DrivingFeatStatus(1u, 1u, 1u, 1u, 100, 0.2f));  // fcat==1 ignored
  assert(!ShouldAcceptFh2DrivingFeatStatus(1u, 1u, 0u, 4u, 100, 2.0f));  // fstate==4 done
  assert(!ShouldAcceptFh2DrivingFeatStatus(1u, 1u, 0u, 1u, 0, 0.2f));    // pts==0
  assert(!ShouldAcceptFh2DrivingFeatStatus(1u, 1u, 0u, 1u, 1000000, 0.2f));
  assert(!ShouldAcceptFh2DrivingFeatStatus(1u, 1u, 0u, 1u, 100, -0.1f));
  assert(!ShouldAcceptFh2DrivingFeatStatus(1u, 1u, 0u, 1u, 100,
                                           std::numeric_limits<float>::quiet_NaN()));

  // NC-L6-7: Corrupt control chars, UTF-16 surrogates, or garbage non-Latin codepoints MUST fail loudly!
  const uint16_t bad_ctrl[] = {'A', 0x0007u, 'B', 0u};
  assert(!SanitizeFh2WideStringToAscii(bad_ctrl, 4u, out, sizeof(out)));
  const uint16_t bad_surr[] = {'A', 0xD800u, 'B', 0u};
  assert(!SanitizeFh2WideStringToAscii(bad_surr, 4u, out, sizeof(out)));
  const uint16_t bad_cjk[] = {0x4E2Du, 0x6587u, 0u};
  assert(!SanitizeFh2WideStringToAscii(bad_cjk, 3u, out, sizeof(out)));
  const uint16_t only_glyph[] = {0xE002u, ' ', 0u};
  assert(!SanitizeFh2WideStringToAscii(only_glyph, 3u, out, sizeof(out)));
}

void TestLocStringTableResolution() {
  // Build a synthetic big-endian guest memory map matching TU2 CLocString (0x8223EED8) ->
  // CStringTableManager (0x835DB86C) -> CStringTable -> 6 B packed {u16 id, u32 wchar_off} entries
  // -> UTF-16BE string pool ("SISTERON", "HUB", "Enter Now", "Enter Race").
  constexpr uint32_t kMgrAddr = 0x40001000u;
  constexpr uint32_t kTblAddr = 0x40002000u;
  constexpr uint32_t kHdrAddr = 0x40002100u;
  constexpr uint32_t kEntriesAddr = 0x40002200u;
  constexpr uint32_t kWcharBase = 0x40003000u;
  constexpr uint8_t kTableIdx = 5u;

  std::vector<uint8_t> ram(0x4000u, 0u);
  auto write_be_u16 = [&](uint32_t guest_addr, uint16_t v) {
    assert(guest_addr >= 0x40000000u && guest_addr + 2u <= 0x40004000u);
    const size_t o = guest_addr - 0x40000000u;
    ram[o] = static_cast<uint8_t>((v >> 8u) & 0xFFu);
    ram[o + 1u] = static_cast<uint8_t>(v & 0xFFu);
  };
  auto write_be_u32 = [&](uint32_t guest_addr, uint32_t v) {
    assert(guest_addr >= 0x40000000u && guest_addr + 4u <= 0x40004000u);
    const size_t o = guest_addr - 0x40000000u;
    ram[o] = static_cast<uint8_t>((v >> 24u) & 0xFFu);
    ram[o + 1u] = static_cast<uint8_t>((v >> 16u) & 0xFFu);
    ram[o + 2u] = static_cast<uint8_t>((v >> 8u) & 0xFFu);
    ram[o + 3u] = static_cast<uint8_t>(v & 0xFFu);
  };
  uint32_t pool_wchar_cursor = 0u;
  auto push_utf16 = [&](const char* ascii) -> uint32_t {
    const uint32_t start_off = pool_wchar_cursor;
    for (size_t i = 0u; ascii[i] != '\0'; ++i) {
      write_be_u16(kWcharBase + pool_wchar_cursor * 2u, static_cast<uint8_t>(ascii[i]));
      ++pool_wchar_cursor;
    }
    write_be_u16(kWcharBase + pool_wchar_cursor * 2u, 0u);
    ++pool_wchar_cursor;
    return start_off;
  };

  const uint32_t off_sisteron = push_utf16("SISTERON");
  const uint32_t off_hub = push_utf16("HUB");
  const uint32_t off_enter_now = push_utf16("Enter Now");
  const uint32_t off_enter_race = push_utf16("Enter Race");

  // Populate CStringTableManager slot + CStringTable + Header + 4 sorted 6-byte packed entries.
  write_be_u32(kMgrAddr + Fh2HudL6Layout::kStringTableMgrTablesOfs + uint32_t(kTableIdx) * 4u,
               kTblAddr);
  write_be_u32(kTblAddr + 0u, kHdrAddr);
  write_be_u32(kTblAddr + 4u, kEntriesAddr);
  write_be_u32(kTblAddr + 8u, kWcharBase);
  write_be_u32(kTblAddr + 12u, 0u);  // state == 0 (ready)
  write_be_u32(kHdrAddr + 4u, 4u);   // entry_count == 4

  const struct {
    uint16_t id;
    uint32_t woff;
  } kRows[4] = {
      {102u, off_sisteron},
      {415u, off_hub},
      {1200u, off_enter_now},
      {4099u, off_enter_race},
  };
  for (uint32_t i = 0u; i < 4u; ++i) {
    const uint32_t ea = kEntriesAddr + i * Fh2HudL6Layout::kStringTableEntryStride;
    write_be_u16(ea + 0u, kRows[i].id);
    write_be_u32(ea + 2u, kRows[i].woff);  // intentionally 2-byte unaligned on even entries!
  }

  uint32_t mgr_global_val = kMgrAddr;
  auto read_be_u32 = [&](uint32_t addr, uint32_t& out_v) -> bool {
    if (addr == Fh2HudL6Layout::kStringTableMgrGlobal) {
      out_v = mgr_global_val;
      return true;
    }
    if (addr < 0x40000000u || addr + 4u > 0x40004000u) return false;
    const size_t o = addr - 0x40000000u;
    out_v = (uint32_t(ram[o]) << 24u) | (uint32_t(ram[o + 1u]) << 16u) |
            (uint32_t(ram[o + 2u]) << 8u) | uint32_t(ram[o + 3u]);
    return true;
  };
  auto read_be_u16 = [&](uint32_t addr, uint16_t& out_v) -> bool {
    if (addr < 0x40000000u || addr + 2u > 0x40004000u) return false;
    const size_t o = addr - 0x40000000u;
    out_v = static_cast<uint16_t>((uint16_t(ram[o]) << 8u) | uint16_t(ram[o + 1u]));
    return true;
  };
  auto decode_at = [&](uint32_t wptr, char* dst, size_t dst_sz) -> bool {
    if (!wptr) return false;
    uint16_t units[64]{};
    size_t n = 0u;
    for (; n < 64u; ++n) {
      uint16_t u = 0u;
      if (!read_be_u16(wptr + uint32_t(n * 2u), u) || u == 0u) break;
      units[n] = u;
    }
    return SanitizeFh2WideStringToAscii(units, n, dst, dst_sz);
  };

  // Positive tests: exact binary search across start/middle/end + high bits masked to u16 (sub_82E310E8).
  char buf[64]{};
  const uint32_t p_sisteron = ResolveFh2LocStringWcharPtr(kTableIdx, 102u, read_be_u32, read_be_u16);
  assert(p_sisteron == kWcharBase + off_sisteron * 2u);
  assert(decode_at(p_sisteron, buf, sizeof(buf)) && std::strcmp(buf, "SISTERON") == 0);

  const uint32_t p_hub = ResolveFh2LocStringWcharPtr(kTableIdx, 415u, read_be_u32, read_be_u16);
  assert(p_hub == kWcharBase + off_hub * 2u);
  assert(decode_at(p_hub, buf, sizeof(buf)) && std::strcmp(buf, "HUB") == 0);

  const uint32_t p_now =
      ResolveFh2LocStringWcharPtr(kTableIdx, 0x00010000u | 1200u, read_be_u32, read_be_u16);
  assert(p_now == kWcharBase + off_enter_now * 2u);
  assert(decode_at(p_now, buf, sizeof(buf)) && std::strcmp(buf, "Enter Now") == 0);

  const uint32_t p_race = ResolveFh2LocStringWcharPtr(kTableIdx, 4099u, read_be_u32, read_be_u16);
  assert(p_race == kWcharBase + off_enter_race * 2u);
  assert(decode_at(p_race, buf, sizeof(buf)) && std::strcmp(buf, "Enter Race") == 0);

  // NC-L6-12: Invalid table index 255 or unloaded table slot MUST return 0 loudly!
  assert(ResolveFh2LocStringWcharPtr(Fh2HudL6Layout::kLocStringInvalidTableIdx, 415u, read_be_u32,
                                     read_be_u16) == 0u);
  assert(ResolveFh2LocStringWcharPtr(6u, 415u, read_be_u32, read_be_u16) == 0u);

  // NC-L6-13: Missing string ID MUST return 0 (never silently return a neighbor string!).
  assert(ResolveFh2LocStringWcharPtr(kTableIdx, 101u, read_be_u32, read_be_u16) == 0u);
  assert(ResolveFh2LocStringWcharPtr(kTableIdx, 999u, read_be_u32, read_be_u16) == 0u);
  assert(ResolveFh2LocStringWcharPtr(kTableIdx, 9999u, read_be_u32, read_be_u16) == 0u);

  // NC-L6-14: Non-zero CStringTable+12 state (unloaded/loading) MUST return 0!
  write_be_u32(kTblAddr + 12u, 1u);
  assert(ResolveFh2LocStringWcharPtr(kTableIdx, 415u, read_be_u32, read_be_u16) == 0u);
  write_be_u32(kTblAddr + 12u, 0u);

  // NC-L6-15: Corrupt entry_count (0 or > 65536) or null manager MUST return 0!
  write_be_u32(kHdrAddr + 4u, 0u);
  assert(ResolveFh2LocStringWcharPtr(kTableIdx, 415u, read_be_u32, read_be_u16) == 0u);
  write_be_u32(kHdrAddr + 4u, 70000u);
  assert(ResolveFh2LocStringWcharPtr(kTableIdx, 415u, read_be_u32, read_be_u16) == 0u);
  write_be_u32(kHdrAddr + 4u, 4u);
  mgr_global_val = 0u;
  assert(ResolveFh2LocStringWcharPtr(kTableIdx, 415u, read_be_u32, read_be_u16) == 0u);
}

}  // namespace

int main() {
  TestTachAndSplitGear();
  TestWrongWayAndCountdown();
  TestFameAndDriverLevel();
  TestActivityVtableClassification();
  TestHorizonHudExtAndNoFh1Strings();
  TestWideStringSanitization();
  TestLocStringTableResolution();
  return 0;
}
