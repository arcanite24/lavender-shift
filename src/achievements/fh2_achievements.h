#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>

#include "ui/hostui/painter.h"

namespace lavender_shift::achievements {

// FH2 (Xbox 360, Title ID 4D530AA4) SPA/XDBF achievement catalog invariants.
// Localized names, descriptions, and icon images are read at runtime from the
// player's retail XEX XDBF (never hardcoded in source).
inline constexpr uint32_t kTitleId = 0x4D530AA4u;
inline constexpr size_t kTotalAchievements = 46;
inline constexpr size_t kOfflineAchievements = 37;
inline constexpr size_t kOnlineAchievements = 9;
inline constexpr uint32_t kTotalGamerscore = 1000;
inline constexpr uint32_t kOfflineGamerscore = 780;
inline constexpr uint32_t kOnlineGamerscore = 220;
inline constexpr uint32_t kMinAchievementId = 155;
inline constexpr uint32_t kMaxAchievementId = 201;
inline constexpr uint32_t kUnusedAchievementId = 163;

// Our own grouping of FH2's 46 achievements (IDs 155..201 excluding 163) for
// the achievements screen.
enum class Category : uint8_t {
  kCareer,    // festival arrival, road trips, destinations, wristbands, champion
  kRacing,    // race wins, showcase, championships, clean racing
  kFame,      // sponsorships, skill points, bounties, bucket list
  kExplore,   // reward boards, speed cameras, roads, barn finds
  kFestival,  // garage cars and collection value
  kOnline,    // Xbox LIVE multiplayer, online road trips, car club, rivals
  kCount,
};

// Short tab label, upper case (English diagnostic key).
std::string_view CategoryLabel(Category category);

// Whether an achievement can be earned offline in this port. Online play
// (Xbox LIVE) and Rivals leaderboards are unavailable offline.
enum class Availability : uint8_t {
  kAvailable,
  kNeedsOnline,  // Car Club, Multiplayer Events, Online Road Trips, Co-op, Playground
  kNeedsRivals,  // Rivals online ghosts
};

// Verified runtime progress sources for locked FH2 achievements. Only sources
// backed by verified ForzaProfile fields or live world activity scans are
// listed; every other achievement shows no bar.
enum class ProgressSource : uint8_t {
  kNone,
  kDriverLevel,       // ForzaProfile Main/Level (wristbands: 10, 50, 250, 500)
  kSkillPoints,       // ForzaProfile Main/NumSkillTokens (10, 109)
  kRewardBoards,      // live CActivityFlyers smashed count (25, 150)
  kBounties,          // ForzaProfile CompareStats/BountiesCollected (3)
  kBarnFinds,         // live CActivityBarnFind discovered count (5)
  kCleanRacerSkills,  // ForzaProfile Main/NumFastCleanSkills (100)
};

struct AchievementMeta {
  uint32_t id = 0;
  uint32_t gamerscore = 0;
  Category category = Category::kCareer;
  Availability availability = Availability::kAvailable;
  ProgressSource progress = ProgressSource::kNone;
  uint32_t target = 0;  // the progress value that unlocks it (0 if kNone)
};

// The table, in the title's XACH order; nullopt for an ID it does not list.
std::span<const AchievementMeta> AllAchievementMeta();
std::optional<AchievementMeta> FindAchievementMeta(uint32_t id);

// FH2's 5 achievement wristbands (Yellow, Blue, Purple, Bronze, Gold).
inline constexpr int kWristbandCount = 5;
inline constexpr int kAllOfflineTier = kWristbandCount;

struct Wristband {
  std::string_view name;     // upper case
  std::string_view texture;  // Horizon.zip member, the large art
  uint32_t colour;           // RGBA for accents
};

// The band inside each large wristband texture (512x256), measured on the
// disc's art, and its width over its height.
inline constexpr hostui::UvRect kWristbandUv = {0.098f, 0.172f, 0.818f, 0.797f};
inline constexpr float kWristbandAspect = 2.30f;

std::span<const Wristband> Wristbands();

// The trophy sticker (Horizon.zip) for an achievement's gamerscore.
std::string_view StickerFor(uint32_t gamerscore);

// Completion tier from the share of the gamerscore that can be earned
// offline: -1 below the first band, 0 (Yellow) to 4 (Gold), 5 (kAllOfflineTier)
// when everything that can be earned offline is unlocked.
int CompletionTier(uint32_t earned, uint32_t available);

// The gamerscore share (0 to 1) at which `tier` (0..kAllOfflineTier) starts.
float TierThreshold(int tier);

}  // namespace lavender_shift::achievements
