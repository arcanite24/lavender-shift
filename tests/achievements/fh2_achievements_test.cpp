#include <cassert>
#include <cmath>
#include <cstdint>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "achievements/achievement_progress.h"
#include "achievements/achievement_strings.h"
#include "achievements/fh2_achievements.h"
#include "diagnostics.h"

namespace lavender_shift::diagnostics {
namespace {
std::vector<std::string> g_recorded_events;
}
void RecordEvent(std::string_view event, std::initializer_list<Field>) {
  g_recorded_events.emplace_back(event);
}
void RecordEvent(std::string_view event, std::span<const Field>) {
  g_recorded_events.emplace_back(event);
}
}  // namespace lavender_shift::diagnostics

namespace {

using namespace lavender_shift::achievements;

void AppendBe32(std::vector<uint8_t>& out, uint32_t v) {
  out.push_back(uint8_t((v >> 24) & 0xFFu));
  out.push_back(uint8_t((v >> 16) & 0xFFu));
  out.push_back(uint8_t((v >> 8) & 0xFFu));
  out.push_back(uint8_t(v & 0xFFu));
}

void AppendFieldHeader(std::vector<uint8_t>& out, std::string_view name, uint8_t type) {
  AppendBe32(out, uint32_t(name.size()));
  out.insert(out.end(), name.begin(), name.end());
  AppendBe32(out, 0x20u);
  AppendBe32(out, 0u);
  out.push_back(type);
}

void AppendU32Field(std::vector<uint8_t>& out, std::string_view name, uint32_t value) {
  AppendFieldHeader(out, name, 0x03u);
  AppendBe32(out, value);
}

std::vector<uint8_t> BuildSyntheticProfile(uint32_t level, uint32_t skill_tokens,
                                           uint32_t clean_skills, uint32_t bounties) {
  std::vector<uint8_t> body;
  AppendBe32(body, 2u);  // root structs: Main, CompareStats

  AppendFieldHeader(body, "Main", 0x0Fu);
  AppendBe32(body, 4u);
  AppendFieldHeader(body, "UseDefaultEffects", 0x00u);
  body.push_back(1u);
  AppendU32Field(body, "Level", level);
  AppendU32Field(body, "NumSkillTokens", skill_tokens);
  AppendU32Field(body, "NumFastCleanSkills", clean_skills);

  AppendFieldHeader(body, "CompareStats", 0x0Fu);
  AppendBe32(body, 1u);
  AppendU32Field(body, "BountiesCollected", bounties);
  return body;
}

void TestCatalogInvariants() {
  const auto all = AllAchievementMeta();
  assert(all.size() == kTotalAchievements);
  assert(all.size() == 46u);

  uint32_t total_g = 0;
  uint32_t offline_g = 0;
  uint32_t online_g = 0;
  size_t offline_count = 0;
  size_t online_count = 0;
  uint32_t prev_id = 0;
  std::set<uint32_t> seen_ids;
  std::set<uint32_t> online_ids;

  for (const auto& meta : all) {
    assert(meta.id >= kMinAchievementId && meta.id <= kMaxAchievementId);
    assert(meta.id != kUnusedAchievementId);
    assert(meta.id > prev_id);
    prev_id = meta.id;
    assert(seen_ids.insert(meta.id).second);
    assert(meta.gamerscore > 0);
    assert(meta.category < Category::kCount);
    assert(!CategoryLabel(meta.category).empty());

    if (meta.progress == ProgressSource::kNone) {
      assert(meta.target == 0);
    } else {
      assert(meta.target > 0);
    }

    total_g += meta.gamerscore;
    if (meta.availability == Availability::kAvailable) {
      offline_g += meta.gamerscore;
      ++offline_count;
    } else {
      online_g += meta.gamerscore;
      ++online_count;
      online_ids.insert(meta.id);
    }
  }

  assert(total_g == kTotalGamerscore);
  assert(total_g == 1000u);
  assert(offline_count == kOfflineAchievements);
  assert(offline_count == 37u);
  assert(online_count == kOnlineAchievements);
  assert(online_count == 9u);
  assert(offline_g == kOfflineGamerscore);
  assert(offline_g == 780u);
  assert(online_g == kOnlineGamerscore);
  assert(online_g == 220u);
  assert(offline_g + online_g == total_g);

  // Exact verified online-only set (189 Rivals + 190, 193..197, 199, 200 LIVE).
  const std::set<uint32_t> expected_online = {189, 190, 193, 194, 195, 196, 197, 199, 200};
  assert(online_ids == expected_online);
  assert(FindAchievementMeta(189)->availability == Availability::kNeedsRivals);
  for (uint32_t id : {190u, 193u, 194u, 195u, 196u, 197u, 199u, 200u}) {
    assert(FindAchievementMeta(id)->availability == Availability::kNeedsOnline);
  }

  // Every ID 155..201 except 163 must be present; 163 and out-of-range absent.
  for (uint32_t id = 155; id <= 201; ++id) {
    if (id == 163) {
      assert(!FindAchievementMeta(id).has_value());
    } else {
      const auto found = FindAchievementMeta(id);
      assert(found.has_value() && found->id == id);
    }
  }
  assert(!FindAchievementMeta(0).has_value());
  assert(!FindAchievementMeta(154).has_value());
  assert(!FindAchievementMeta(202).has_value());
  assert(!FindAchievementMeta(999).has_value());

  // Verified progress targets from TU2 codegen, gamedb.slt, and GameObjs.xml.
  assert(FindAchievementMeta(174)->progress == ProgressSource::kDriverLevel &&
         FindAchievementMeta(174)->target == 10u);
  assert(FindAchievementMeta(175)->progress == ProgressSource::kDriverLevel &&
         FindAchievementMeta(175)->target == 50u);
  assert(FindAchievementMeta(176)->progress == ProgressSource::kDriverLevel &&
         FindAchievementMeta(176)->target == 250u);
  assert(FindAchievementMeta(177)->progress == ProgressSource::kDriverLevel &&
         FindAchievementMeta(177)->target == 500u);
  assert(FindAchievementMeta(181)->progress == ProgressSource::kSkillPoints &&
         FindAchievementMeta(181)->target == 10u);
  assert(FindAchievementMeta(182)->progress == ProgressSource::kSkillPoints &&
         FindAchievementMeta(182)->target == 109u);
  assert(FindAchievementMeta(183)->progress == ProgressSource::kRewardBoards &&
         FindAchievementMeta(183)->target == 25u);
  assert(FindAchievementMeta(184)->progress == ProgressSource::kRewardBoards &&
         FindAchievementMeta(184)->target == 150u);
  assert(FindAchievementMeta(186)->progress == ProgressSource::kBounties &&
         FindAchievementMeta(186)->target == 3u);
  assert(FindAchievementMeta(192)->progress == ProgressSource::kBarnFinds &&
         FindAchievementMeta(192)->target == 5u);
  assert(FindAchievementMeta(198)->progress == ProgressSource::kCleanRacerSkills &&
         FindAchievementMeta(198)->target == 100u);
}

void TestWristbandsAndTiers() {
  const auto bands = Wristbands();
  assert(bands.size() == size_t(kWristbandCount));
  assert(bands.size() == 5u);
  assert(bands[0].name == "YELLOW");
  assert(bands[1].name == "BLUE");
  assert(bands[2].name == "PURPLE");
  assert(bands[3].name == "BRONZE");
  assert(bands[4].name == "GOLD");
  for (const auto& band : bands) {
    assert(!band.texture.empty());
    assert(band.colour != 0u);
  }

  // Tier thresholds are strictly increasing and clamped at endpoints.
  assert(TierThreshold(-5) == TierThreshold(0));
  assert(TierThreshold(99) == TierThreshold(kAllOfflineTier));
  for (int t = 0; t < kAllOfflineTier; ++t) {
    assert(TierThreshold(t) < TierThreshold(t + 1));
  }
  assert(std::fabs(TierThreshold(kAllOfflineTier) - 1.0f) < 1e-6f);

  // CompletionTier behavior across boundaries.
  assert(CompletionTier(0, 0) == -1);
  assert(CompletionTier(0, kOfflineGamerscore) == -1);
  assert(CompletionTier(30, kOfflineGamerscore) == -1);   // 3.8 % < 5 %
  assert(CompletionTier(40, kOfflineGamerscore) == 0);    // 5.1 % >= 5 % -> Yellow
  assert(CompletionTier(160, kOfflineGamerscore) == 1);   // 20.5 % -> Blue
  assert(CompletionTier(320, kOfflineGamerscore) == 2);   // 41.0 % -> Purple
  assert(CompletionTier(520, kOfflineGamerscore) == 3);   // 66.7 % -> Bronze
  assert(CompletionTier(670, kOfflineGamerscore) == 4);   // 85.9 % -> Gold
  assert(CompletionTier(kOfflineGamerscore, kOfflineGamerscore) == kAllOfflineTier);
  assert(CompletionTier(kTotalGamerscore, kOfflineGamerscore) == kAllOfflineTier);

  // Gamerscore stickers.
  assert(StickerFor(10) == "Icons/TicketStickerBronze.xds");
  assert(StickerFor(15) == "Icons/TicketStickerSilver.xds");
  assert(StickerFor(20) == "Icons/TicketStickerSilver.xds");
  assert(StickerFor(30) == "Icons/TicketStickerGold.xds");
  assert(StickerFor(50) == "Icons/TicketStickerGold.xds");
}

void TestProgressClampingAndObservation() {
  // Fraction clamping edge cases.
  assert((Progress{0, 0}.fraction() == 0.0f));
  assert((Progress{5, 0}.fraction() == 0.0f));
  assert((Progress{0, 10}.fraction() == 0.0f));
  assert((std::fabs(Progress{5, 10}.fraction() - 0.5f) < 1e-6f));
  assert((std::fabs(Progress{10, 10}.fraction() - 1.0f) < 1e-6f));
  assert((std::fabs(Progress{999, 150}.fraction() - 1.0f) < 1e-6f));  // clamped at 1.0

  ResetForTest();

  // Before any profile or census, ProgressFor returns nullopt.
  assert(!ProgressFor(174).has_value());
  assert(!ProgressFor(183).has_value());
  assert(!ProgressFor(163).has_value());
  assert(!InFreeRoam());

  int changed_calls = 0;
  ProgressSource last_source = ProgressSource::kNone;
  uint32_t last_prev = 0;
  uint32_t last_curr = 0;
  SetChangedCallback([&](ProgressSource src, uint32_t prev, uint32_t curr) {
    ++changed_calls;
    last_source = src;
    last_prev = prev;
    last_curr = curr;
  });

  // Negative control: malformed / truncated profile bodies must be ignored.
  const std::vector<uint8_t> garbage = {0xDE, 0xAD, 0xBE, 0xEF, 0x01};
  ObserveProfile(garbage.data(), garbage.size());
  ObserveProfile(nullptr, 0);
  assert(changed_calls == 0);
  assert(!ProgressFor(174).has_value());

  // Valid synthetic ForzaProfile body.
  const auto profile = BuildSyntheticProfile(/*level=*/27, /*skill_tokens=*/14,
                                             /*clean_skills=*/42, /*bounties=*/2);
  ObserveProfile(profile.data(), profile.size());
  assert(changed_calls == 4);
  assert(ProgressFor(174)->current == 27u && ProgressFor(174)->target == 10u);
  assert(std::fabs(ProgressFor(174)->fraction() - 1.0f) < 1e-6f);  // clamped!
  assert(ProgressFor(175)->current == 27u && ProgressFor(175)->target == 50u);
  assert(ProgressFor(181)->current == 14u && ProgressFor(181)->target == 10u);
  assert(ProgressFor(182)->current == 14u && ProgressFor(182)->target == 109u);
  assert(ProgressFor(186)->current == 2u && ProgressFor(186)->target == 3u);
  assert(ProgressFor(198)->current == 42u && ProgressFor(198)->target == 100u);
  // Achievement with ProgressSource::kNone still returns nullopt.
  assert(!ProgressFor(155).has_value());

  // Second observation with one field advanced fires only that change.
  changed_calls = 0;
  const auto profile2 = BuildSyntheticProfile(27, 14, 42, 3);
  ObserveProfile(profile2.data(), profile2.size());
  assert(changed_calls == 1);
  assert(last_source == ProgressSource::kBounties && last_prev == 2u && last_curr == 3u);

  // Collectible census via SetCollectibleCounter + RequestRefresh + Update.
  bool saw_free_roam = false;
  int free_roam_transitions = 0;
  SetFreeRoamCallback([&](bool fr) {
    saw_free_roam = fr;
    ++free_roam_transitions;
  });
  SetCollectibleCounter([]() -> std::optional<CollectibleCensus> {
    return CollectibleCensus{150u, 19u, 10u, 3u, true};
  });
  RequestRefresh();
  Update();
  assert(InFreeRoam());
  assert(saw_free_roam && free_roam_transitions == 1);
  assert(ProgressFor(183)->current == 19u && ProgressFor(183)->target == 25u);
  assert(ProgressFor(184)->current == 19u && ProgressFor(184)->target == 150u);
  assert(ProgressFor(192)->current == 3u && ProgressFor(192)->target == 5u);

  ResetForTest();
}

void TestStringsAndFormatting() {
  // Verify every Text entry is non-empty across all 14 supported XLanguage IDs.
  constexpr int kXLanguageCodes[] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 11, 12, 13, 15, 16};
  for (int code : kXLanguageCodes) {
    SetLanguageOverrideForTest(code);
    for (size_t i = 0; i < size_t(Text::kCount); ++i) {
      assert(!Tr(Text(i)).empty());
    }
    for (size_t c = 0; c < size_t(Category::kCount); ++c) {
      assert(!CategoryName(Category(c)).empty());
    }
    for (int b = 0; b < kWristbandCount; ++b) {
      assert(!BandName(b).empty());
    }
    assert(BandName(-1).empty());
    assert(BandName(kWristbandCount).empty());
  }
  assert(Tr(Text::kCount).empty());

  // English formatting.
  SetLanguageOverrideForTest(1);
  assert(Format(Text::kCountOf, {"12", "46"}) == "12 OF 46");
  assert(Format(Text::kNextBand, {"BLUE", "156"}) == "NEXT: BLUE AT 156 G");
  assert(Format(Text::kToastTotal, {"780"}) == "780 G TOTAL");
  assert(FormatDate(2026, 8, 26) == "26 AUG 2026");

  // Localized date formats.
  SetLanguageOverrideForTest(2);  // Japanese
  assert(FormatDate(2026, 8, 26) == "2026年8月26日");
  SetLanguageOverrideForTest(3);  // German
  assert(FormatDate(2026, 8, 26) == "26.08.2026");
  SetLanguageOverrideForTest(4);  // French
  assert(FormatDate(2026, 8, 26) == "26/08/2026");
  SetLanguageOverrideForTest(7);  // Korean
  assert(FormatDate(2026, 8, 26) == "2026년 8월 26일");
  SetLanguageOverrideForTest(13);  // Swedish
  assert(FormatDate(2026, 8, 26) == "2026-08-26");
  SetLanguageOverrideForTest(16);  // Dutch
  assert(FormatDate(2026, 8, 26) == "26-08-2026");

  SetLanguageOverrideForTest(-1);
}

}  // namespace

int main() {
  TestCatalogInvariants();
  TestWristbandsAndTiers();
  TestProgressClampingAndObservation();
  TestStringsAndFormatting();
  return 0;
}
