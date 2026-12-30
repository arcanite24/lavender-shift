#pragma once

#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <set>

#include "achievements/fh2_achievements.h"
#include "ui/hostui/host_ui.h"

namespace rex::system {
struct AchievementInfo;
class AchievementManager;
}  // namespace rex::system

namespace lavender_shift::hostui {
class MenuScreen;
}  // namespace lavender_shift::hostui

namespace lavender_shift::ui {

class AchievementIcons;

// What the achievements screen remembers between opens, beside the unlock
// state (<state>/user/achievements/lavender-shift-ui.toml): the tracked
// achievement and the unlocks the player has seen, for the NEW marks.
class AchievementUiState {
 public:
  explicit AchievementUiState(std::filesystem::path path);

  std::optional<uint32_t> tracked() const { return tracked_; }
  void SetTracked(std::optional<uint32_t> id);
  // Unlocks not yet focused on the screen. Before the first save every unlock
  // counts as seen, so an existing save does not open full of marks.
  bool IsNew(uint32_t id) const { return known_ && !seen_.count(id); }
  void MarkSeen(uint32_t id);
  // Called when the screen opens: on the first open, marks every current
  // unlock as seen.
  void Prime(const rex::system::AchievementManager& achievements);

 private:
  void Save() const;

  std::filesystem::path path_;
  bool known_ = false;  // the file existed or the screen primed it
  std::optional<uint32_t> tracked_;
  std::set<uint32_t> seen_;
};

// The achievements screen: a header with gamerscore and FH2 completion
// wristband, category tabs, a grid of icon tiles and the focused achievement's
// details with unlock date and progress. Shift+F7, SETTINGS > ACHIEVEMENTS,
// and the title's XamShowAchievementsUI open it.
std::unique_ptr<hostui::MenuScreen> CreateAchievementsScreen(
    const rex::system::AchievementManager& achievements, AchievementIcons* icons,
    AchievementUiState& state);

// Queues unlock, category-complete, and wristband-tier toasts on `host_ui`
// (HostUi::DrawAchievementToast), plays FH2's UI notification cue when
// enabled, and clears tracking if the unlocked achievement was tracked.
// UI thread only.
void ShowAchievementUnlock(hostui::HostUi& host_ui,
                           const rex::system::AchievementManager& achievements,
                           AchievementIcons* icons, AchievementUiState& state,
                           const rex::system::AchievementInfo& achievement);

// Queues a milestone toast on `host_ui` when a tracked or major achievement
// crosses a 25/50/75 % mark (or every step for small tracked targets <= 10).
// UI thread only.
void ShowAchievementProgress(hostui::HostUi& host_ui,
                             const rex::system::AchievementManager& achievements,
                             AchievementIcons* icons, const AchievementUiState& state,
                             achievements::ProgressSource source, uint32_t previous,
                             uint32_t current);

// Builds the free-roam HUD track chip for HostUi::SetTrackSource; returns an
// empty TrackChip when nothing is tracked, outside free roam, or when the map
// overlay is open. UI thread only.
hostui::HostUi::TrackChip BuildTrackedAchievementChip(
    const rex::system::AchievementManager& achievements, AchievementIcons* icons,
    const AchievementUiState& state, bool map_view_open = false);

}  // namespace lavender_shift::ui
