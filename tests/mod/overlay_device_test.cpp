#include <cassert>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include <rex/filesystem/vfs.h>

#include "diagnostics.h"
#include "mod/overlay_device.h"

namespace lavender_shift::diagnostics {
void RecordEvent(std::string_view, std::initializer_list<Field>) {}
void RecordEvent(std::string_view, std::span<const Field>) {}
}  // namespace lavender_shift::diagnostics

namespace fs = std::filesystem;

int main() {
  const auto root =
      fs::temp_directory_path() /
      ("lavender-overlay-" +
       std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  fs::create_directories(root / "base/media/shared");
  fs::create_directories(root / "overlay/media/shared");
  fs::create_directories(root / "overlay/media/Anthem/CustomPack");
  std::ofstream(root / "base/media/shared/keep.xml") << "base";
  std::ofstream(root / "base/media/shared/replacement.xml") << "stock";
  std::ofstream(root / "overlay/media/shared/replacement.xml") << "mod";
  std::ofstream(root / "overlay/media/Anthem/CustomPack/track.col") << "terrain";

  {
    rex::filesystem::VirtualFileSystem vfs;
    auto device = std::make_unique<lavender_shift::mod::OverlayDevice>(
        "\\Device\\Test", root / "base", std::vector<fs::path>{root / "overlay"});
    assert(device->Initialize());
    assert(vfs.RegisterDevice(std::move(device)));
    assert(vfs.RegisterSymbolicLink("game:", "\\Device\\Test"));

    for (const auto& [path, expected] :
         {std::pair{"game:\\media\\shared\\keep.xml", "base"},
          std::pair{"game:\\media\\shared\\replacement.xml", "mod"},
          std::pair{"game:\\media\\Anthem\\CustomPack\\track.col", "terrain"}}) {
      rex::filesystem::File* file = nullptr;
      rex::filesystem::FileAction action{};
      const auto status =
          vfs.OpenFile(nullptr, path, rex::filesystem::FileDisposition::kOpen,
                       rex::filesystem::FileAccess::kGenericRead, false, true, &file, &action);
      assert(status == 0 && file != nullptr);
      uint8_t bytes[32]{};
      size_t read = 0;
      assert(file->ReadSync(bytes, 0, &read) == 0);
      assert(std::string(reinterpret_cast<char*>(bytes), read) == expected);
      file->Destroy();
    }

    // Tracked overrides match case-insensitively and by trailing relative path;
    // untouched base files remain non-overridden.
    assert(lavender_shift::mod::IsOverriddenGamePath("game:\\media\\SHARED\\replacement.xml"));
    assert(lavender_shift::mod::IsOverriddenGamePath("shared/replacement.xml"));
    assert(!lavender_shift::mod::IsOverriddenGamePath("game:\\media\\shared\\keep.xml"));

    // A directory lists the mod's new files beside the base's, as the title
    // enumerates some directories.
    const auto listed = [&](const char* directory, const char* name) {
      auto* entry = vfs.ResolvePath(directory);
      if (!entry) return false;
      for (const auto& child : entry->children()) {
        if (child->name() == name) return true;
      }
      return false;
    };
    assert(listed("game:\\media\\shared", "keep.xml"));
    assert(listed("game:\\media\\shared", "replacement.xml"));
    assert(listed("game:\\media", "Anthem"));
  }

  fs::remove_all(root);
  std::cout << "Overlay keeps base files, opens assets in new directories, tracks overrides, "
               "and lists mod files.\n";
  return 0;
}
