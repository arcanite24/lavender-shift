#pragma once

#include <cstdint>
#include <filesystem>
#include <memory>
#include <unordered_map>
#include <vector>

#include <rex/system/achievement_store.h>

namespace rex::ui {
class ImmediateDrawer;
class ImmediateTexture;
}  // namespace rex::ui

namespace lavender_shift::ui {

// Achievement icons for the host UI: decoded at runtime from the player's
// retail XEX XDBF images (FH2 ns=2, IDs 167..212) and any installed content
// package spa.bin files. Each icon also has a luminance-darkened grey copy for
// locked achievements. UI thread only.
class AchievementIcons {
 public:
  // `content_root` holds installed packages
  // (<state>/user/<xuid>/<title>/00000002/<package>/spa.bin).
  AchievementIcons(rex::ui::ImmediateDrawer& drawer, std::filesystem::path content_root);
  ~AchievementIcons();

  rex::ui::ImmediateTexture* Get(const rex::system::AchievementInfo& achievement, bool grey);

 private:
  struct Entry {
    std::unique_ptr<rex::ui::ImmediateTexture> colour;
    std::unique_ptr<rex::ui::ImmediateTexture> grey;
  };

  std::vector<uint8_t> FindImage(const rex::system::AchievementInfo& achievement);
  void LoadPackages();

  rex::ui::ImmediateDrawer& drawer_;
  std::filesystem::path content_root_;
  bool packages_loaded_ = false;
  // Achievement ID -> PNG bytes from a content package's spa.bin.
  std::unordered_map<uint32_t, std::vector<uint8_t>> package_images_;
  std::unordered_map<uint32_t, Entry> icons_;
};

}  // namespace lavender_shift::ui
