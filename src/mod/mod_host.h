#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <initializer_list>
#include <string>
#include <string_view>
#include <vector>

#include "lavender_mod.h"

namespace lavender_shift::config {
class HostConfig;
}

namespace lavender_shift::mod {

// Hook dispatch, called from the title's hook sites on guest threads.
// Cheap when no mod subscribed.
bool HasSubscribers(LavenderHook hook);
void Dispatch(const LavenderHookEvent& event);
// Runs the guest tasks mods queued; at frame.tick, on the title's main thread.
void RunGuestTasks();
// The host's own guest work, run with the mods' tasks.
void EnqueueHostGuestTask(std::function<void()> task);
// Calls a guest function with up to six integer arguments (r3 to r8) and
// returns r3; only inside a guest task.
uint32_t CallGuest(uint32_t address, std::initializer_list<uint32_t> args);

// What the host gives the mod host besides the files.
struct HostServices {
  config::HostConfig* config = nullptr;  // saved values of mods' own settings
  // Runs `task` on the UI thread (for dialogs).
  std::function<void(std::function<void()> task)> post_to_ui;
};

// Discovery, validation, loading and lifecycle of native and asset mods.
// Coexists with src/mods/data_patches.* (patches.toml XML overrides) by
// exposing ModDirectories() in resolved load order.
struct ModInfo {
  std::string name;
  std::string version;
  std::filesystem::path directory;
  bool loaded = false;
  std::string problem;  // why it was not loaded
};

// Parses `enabled_mods`, validates each <state_root>/mods/<name>/mod.toml
// (ABI, game_version, requires, conflicts), orders them (requires and
// load_after, else list order), and loads their native libraries (if any).
// Asset-only and patches.toml mods omit `library` and load alongside native
// mods. Mods are never unloaded.
void LoadMods(const std::filesystem::path& state_root, const std::string& enabled_mods,
              HostServices services);
// The save tree the first valid enabled mod asks for with `profile` in its
// mod.toml, or "" for the shared modded profile. Read before mods load.
std::string RequestedProfile(const std::filesystem::path& state_root,
                             const std::string& enabled_mods);
// True when every enabled mod declares `shares_save = true` (it changes
// only how the game looks or sounds, never what it saves), so the player's
// own profile stays in use.
bool ModsShareSave(const std::filesystem::path& state_root, const std::string& enabled_mods);
const std::vector<ModInfo>& Mods();
bool AnyModLoaded();
// Directories of loaded mods in priority order (for patches.toml / data_patches).
std::vector<std::filesystem::path> ModDirectories();
// Directories of loaded mods' game/ overrides, in priority order.
std::vector<std::filesystem::path> OverlayRoots(std::string_view directory = "game");
// Marketplace packages that loaded mods cannot run with (mod.toml hide_dlc).
std::vector<std::string> HiddenDlc();
// Directories of loaded mods' textures/ replacements (<hash>.dds), priority order.
std::vector<std::filesystem::path> TextureRoots();
// Loaded mods' shaders/ directories, with the same first-wins order as game/.
std::vector<std::filesystem::path> ShaderRoots();

// Profile isolation: with mods enabled that do not share saves, the title plays
// the separate `user_root` profile; each save then writes
// lavender_shift_mods.json there with the enabled mods, mod-set hash and
// plaintext save body hash.
void SetModdedProfile(std::filesystem::path user_root);
bool ModdedProfile();
// At save.before_encrypt: tags the modded profile's save.
void RecordSave(uint32_t body_address, uint32_t body_size);
// A stable hash of the loaded mods' names and versions.
std::string ModSetHash();

// UI extensions: HUD labels and menu actions mods registered.
struct HudLabel {
  std::string text;
  float x = 0.0f, y = 0.0f, size = 24.0f;
};
std::vector<HudLabel> HudLabels();
struct MenuAction {
  std::string label;
  LavenderBindCallback callback = nullptr;
  void* user = nullptr;
};
std::vector<MenuAction> MenuActions();
// Called (on any thread) when HUD labels change, so the host can draw them.
void SetHudChangedCallback(std::function<void()> callback);

void NotifyCreateDialogs();
void NotifyModuleLaunched();
void NotifyShutdown();

}  // namespace lavender_shift::mod
