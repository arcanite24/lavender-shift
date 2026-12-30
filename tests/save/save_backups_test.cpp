#include <cassert>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#endif

#include <rex/system/xam/content_manager.h>

#include "diagnostics.h"
#include "save_backups.h"

namespace lavender_shift::diagnostics {
void RecordEvent(std::string_view, std::initializer_list<Field>) {}
void RecordEvent(std::string_view, std::span<const Field>) {}
}  // namespace lavender_shift::diagnostics

namespace {

namespace fs = std::filesystem;

constexpr uint32_t kFh2TitleId = 0x4D530AA4u;

fs::path LongPath(fs::path path) {
#ifdef _WIN32
  path = fs::absolute(path).make_preferred();
  path = L"\\\\?\\" + path.native();
#endif
  return path;
}

void Write(const fs::path& path, const std::string& value) {
  const auto output = LongPath(path);
  fs::create_directories(output.parent_path());
  std::ofstream(output, std::ios::binary | std::ios::trunc) << value;
}

std::string Read(const fs::path& path) {
  std::ifstream file(LongPath(path), std::ios::binary);
  return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
}

}  // namespace

int main() {
  // 1. IsSaveFolder rules: 16 hex digits, never the all-zero Marketplace root.
  assert(lavender_shift::IsSaveFolder("B13EBABEBABEBABE"));
  assert(lavender_shift::IsSaveFolder("0123456789abcdef"));
  assert(!lavender_shift::IsSaveFolder("0000000000000000"));
  assert(!lavender_shift::IsSaveFolder("config"));
  assert(!lavender_shift::IsSaveFolder("photos"));
  assert(!lavender_shift::IsSaveFolder("B13EBABEBABEBAB"));
  assert(!lavender_shift::IsSaveFolder("GGGGGGGGGGGGGGGG"));

  const auto root = fs::temp_directory_path() /
                    ("lavender-save-backups-" +
                     std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  const auto user = root / "user";
  const auto backups = root / "backups";
  const auto profile = fs::path("B13EBABEBABEBABE/4D530AA4/00000001");
  const auto title = fs::path("0000000000000000/4D530AA4");
  const auto enabled = title / "00000002/owned/Media" / std::string(100, 'a') /
                       std::string(100, 'b') / "terrain.bin";
  const auto disabled = title / "Disabled/00000002/other/car.bin";
  const auto header = title / "Headers/00000002/owned.header";

  Write(user / profile / "ForzaProfile", "current save");
  Write(user / profile / "Livery_1.bin", "current livery");
  Write(user / "config/lavender_shift.toml", "gpu_backend = \"vulkan\"\n");
  Write(user / enabled, "current terrain");
  Write(user / disabled, "disabled car");
  Write(user / header, "current entitlement");

  Write(backups / "prior/user" / profile / "ForzaProfile", "prior save");
  Write(backups / "prior/user" / profile / "Livery_1.bin", "prior livery");
  // Old snapshots or non-profile paths must never overwrite installed DLC or config.
  Write(backups / "prior/user" / header, "obsolete entitlement");
  Write(backups / "prior/user/config/lavender_shift.toml", "obsolete config");
  Write(backups / "restore-pending.txt", "prior\r\n");

  lavender_shift::SaveBackups::ApplyPendingRestore(user, backups);
  bool passed = Read(user / profile / "ForzaProfile") == "prior save" &&
                Read(user / profile / "Livery_1.bin") == "prior livery" &&
                Read(user / "config/lavender_shift.toml") == "gpu_backend = \"vulkan\"\n" &&
                Read(user / enabled) == "current terrain" &&
                Read(user / disabled) == "disabled car" &&
                Read(user / header) == "current entitlement";
  assert(passed);

  lavender_shift::SaveBackups manager(user, backups);
  const auto slots = manager.List();
  bool snapshot = false;
  for (const auto& slot : slots) {
    if (slot.name.find("before-restore") == std::string::npos) continue;
    snapshot = true;
    const bool slot_ok =
        slot.files == 2 && Read(slot.path / "user" / profile / "ForzaProfile") == "current save" &&
        Read(slot.path / "user" / profile / "Livery_1.bin") == "current livery" &&
        !fs::exists(slot.path / "user/config") && !fs::exists(slot.path / "user" / header) &&
        !fs::exists(slot.path / "user" / title / "00000002") &&
        !fs::exists(slot.path / "user" / title / "Disabled");
    assert(slot_ok);
    passed &= slot_ok;
  }
  assert(snapshot);

  // Schedule / cancel / path-traversal rejection / AddSlot.
  assert(!manager.RestorePending());
  assert(!manager.ScheduleRestore("../escape"));
  assert(!manager.ScheduleRestore("missing-slot"));
  assert(manager.ScheduleRestore("prior"));
  assert(manager.RestorePending());
  manager.CancelRestore();
  assert(!manager.RestorePending());

  const auto added = lavender_shift::SaveBackups::AddSlot(user, backups, "manual");
  assert(added.has_value());
  assert(Read(backups / *added / "user" / profile / "ForzaProfile") == "prior save");

  // Both profiles enumerate the launcher's shared Marketplace installation;
  // stale Marketplace copies in an isolated modded profile must stay ignored,
  // while saved games remain isolated to the modded profile.
  const auto modded = root / "user-modded";
  using rex::system::XContentType;
  using rex::system::xam::ContentManager;
  using rex::system::xam::XCONTENT_AGGREGATE_DATA;
  ContentManager content(nullptr, modded);
  content.SetMarketplaceRoot(user);
  XCONTENT_AGGREGATE_DATA data{};
  data.device_id = 1;
  data.title_id = kFh2TitleId;
  data.content_type = XContentType::kMarketplaceContent;
  data.set_file_name("owned");
  data.set_display_name(u"Owned DLC");
  passed &= content.WriteContentHeaderFile(0, data, 1) == 0;
  Write(modded / title / "00000002/stale/car.bin", "stale copy");
  auto packages = content.ListContent(1, 0, XContentType::kMarketplaceContent, kFh2TitleId);
  passed &= packages.size() == 1 && packages.front().file_name() == "owned";
  fs::rename(user / title / "00000002/owned", user / title / "Disabled/00000002/owned");
  passed &= content.ListContent(1, 0, XContentType::kMarketplaceContent, kFh2TitleId).empty();

  data.content_type = XContentType::kSavedGame;
  data.set_file_name("isolated");
  Write(modded / title / "00000001/isolated/profile.bin", "modded progress");
  passed &= content.ContentExists(0, data) && content.WriteContentHeaderFile(0, data) == 0 &&
            fs::exists(modded / title / "Headers/00000001/isolated.header") &&
            !fs::exists(user / title / "Headers/00000001/isolated.header");
  assert(passed);

  fs::remove_all(LongPath(root));
  if (!passed || !snapshot) {
    std::cerr << "DLC changed or entered a save backup\n";
    return 1;
  }
  std::cout << "Save restore preserves DLC; modded profiles share Marketplace selection.\n";
  return 0;
}
