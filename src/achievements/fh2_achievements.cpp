#include "achievements/fh2_achievements.h"

#include <algorithm>
#include <array>

#include "ui/hostui/painter.h"

namespace lavender_shift::achievements {
namespace {

using enum Category;
using A = Availability;
using P = ProgressSource;

// Verified FH2 TU2 XACH table (Title ID 4D530AA4): 46 achievements, 1000G
// total, IDs 155..201 excluding 163. Offline-earnable: 37 achievements (780G);
// Online/Rivals: 9 achievements (220G; 189 Rivals + 190, 193..197, 199, 200).
// Progress targets come from gamedb.slt (Wristbands, Achievements) and
// GameObjs.xml (150 reward boards).
constexpr AchievementMeta kAchievements[] = {
    {155, 10, kCareer},                                         // Festival arrival
    {156, 10, kRacing},                                         // First race win
    {157, 10, kFame},                                           // First sponsorship bonus
    {158, 30, kCareer},                                         // All 3 Road Trips
    {159, 10, kCareer},                                         // Amateur Road Trip
    {160, 10, kRacing},                                         // Train showcase
    {161, 10, kCareer},                                         // Destination 1 arrival
    {162, 10, kCareer},                                         // Destination 2 arrival
    {164, 10, kCareer},                                         // Destination 3 arrival
    {165, 20, kCareer},                                         // Destination 4 arrival
    {166, 10, kCareer},                                         // Destination 5 arrival
    {167, 20, kCareer},                                         // Destination 6 arrival
    {168, 40, kCareer},                                         // Horizon Champion
    {169, 10, kRacing},                                         // First Championship Event
    {170, 20, kRacing},                                         // Events at 1 Destination
    {171, 30, kRacing},                                         // Events at 3 Destinations
    {172, 50, kRacing},                                         // Events at every Destination
    {173, 10, kCareer},                                         // Yellow Wristband (Level 0)
    {174, 10, kCareer, A::kAvailable, P::kDriverLevel, 10},     // Blue Wristband
    {175, 20, kCareer, A::kAvailable, P::kDriverLevel, 50},     // Purple Wristband
    {176, 30, kCareer, A::kAvailable, P::kDriverLevel, 250},    // Bronze Wristband
    {177, 50, kCareer, A::kAvailable, P::kDriverLevel, 500},    // Gold Wristband
    {178, 10, kFestival},                                       // First car purchase
    {179, 20, kFestival},                                       // 50 cars in Garage
    {180, 40, kFestival},                                       // 20M Cr Garage value
    {181, 10, kFame, A::kAvailable, P::kSkillPoints, 10},       // 10 Skill Points
    {182, 40, kFame, A::kAvailable, P::kSkillPoints, 109},      // 109 Skill Points
    {183, 10, kExplore, A::kAvailable, P::kRewardBoards, 25},   // 25 Reward Boards
    {184, 40, kExplore, A::kAvailable, P::kRewardBoards, 150},  // Every Reward Board (150)
    {185, 20, kExplore},                                        // 20 Speed Cameras > 100 mph
    {186, 10, kFame, A::kAvailable, P::kBounties, 3},           // 3 Bounties
    {187, 10, kFame},                                           // 10 Bucket List Stunts
    {188, 30, kFame},                                           // All Bucket List Stunts
    {189, 30, kOnline, A::kNeedsRivals},                        // Rivals 1,000,000 Cr
    {190, 10, kOnline, A::kNeedsOnline},                        // Join a Car Club
    {191, 50, kExplore},                                        // Every road driven
    {192, 10, kExplore, A::kAvailable, P::kBarnFinds, 5},       // 5 Barn Finds restored
    {193, 10, kOnline, A::kNeedsOnline},                        // 20 Multiplayer Events
    {194, 50, kOnline, A::kNeedsOnline},                        // 200 Multiplayer Events
    {195, 10, kOnline, A::kNeedsOnline},                        // 1 Online Road Trip Location
    {196, 30, kOnline, A::kNeedsOnline},                        // 25 Online Road Trip Locations
    {197, 30, kOnline, A::kNeedsOnline},                        // 25 Co-op Bucket List Stunts
    {198, 20, kRacing, A::kAvailable, P::kCleanRacerSkills, 100},  // 100 Clean Racer Skills
    {199, 10, kOnline, A::kNeedsOnline},                        // Online Freeroam with friend
    {200, 40, kOnline, A::kNeedsOnline},                        // 100 Playground Games
    {201, 30, kFame},                                           // Every Sponsorship Bonus
};

constexpr std::array<std::string_view, size_t(kCount)> kCategoryLabels = {
    "CAREER", "RACING", "FAME", "EXPLORE", "FESTIVAL", "ONLINE",
};

using hostui::Rgba;
constexpr Wristband kWristbands[kWristbandCount] = {
    {"YELLOW", "Wristbands/YellowXl.xds", Rgba(255, 222, 0)},
    {"BLUE", "Wristbands/BlueXl.xds", Rgba(30, 150, 255)},
    {"PURPLE", "Wristbands/PurpleXl.xds", Rgba(150, 70, 230)},
    {"BRONZE", "Wristbands/OrangeXl.xds", Rgba(205, 127, 50)},
    {"GOLD", "Wristbands/GoldXl.xds", Rgba(240, 190, 70)},
};

// Shares of the offline gamerscore at which each wristband tier starts; the
// final entry (index kAllOfflineTier) is 100% of offline-earnable gamerscore.
constexpr float kTierThresholds[kWristbandCount + 1] = {
    0.05f, 0.20f, 0.40f, 0.65f, 0.85f, 1.0f,
};

}  // namespace

std::string_view CategoryLabel(Category category) {
  return size_t(category) < kCategoryLabels.size() ? kCategoryLabels[size_t(category)] : "";
}

std::span<const AchievementMeta> AllAchievementMeta() { return kAchievements; }

std::optional<AchievementMeta> FindAchievementMeta(uint32_t id) {
  for (const auto& meta : kAchievements) {
    if (meta.id == id) return meta;
  }
  return std::nullopt;
}

std::span<const Wristband> Wristbands() { return kWristbands; }

std::string_view StickerFor(uint32_t gamerscore) {
  return gamerscore >= 30   ? "Icons/TicketStickerGold.xds"
         : gamerscore >= 15 ? "Icons/TicketStickerSilver.xds"
                            : "Icons/TicketStickerBronze.xds";
}

int CompletionTier(uint32_t earned, uint32_t available) {
  if (available == 0) return -1;
  if (earned >= available) return kAllOfflineTier;
  const float share = float(earned) / float(available);
  int tier = -1;
  for (int i = 0; i < kWristbandCount; ++i) {
    if (share >= kTierThresholds[i]) tier = i;
  }
  return tier;
}

float TierThreshold(int tier) {
  return kTierThresholds[std::clamp(tier, 0, kAllOfflineTier)];
}

}  // namespace lavender_shift::achievements
