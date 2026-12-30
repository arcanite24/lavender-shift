#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

#include <rex/ui/upscaler.h>
#include <rex/ui/window.h>

#include "config/host_config.h"
#include "platform/hardware_profile.h"
#include "ui/hostui/host_ui.h"
#include "ui/hostui/menu.h"

namespace lavender_shift {
class SaveBackups;
class SaveSync;
}

namespace lavender_shift::ui {

// What the settings screen reads from the running game.
struct SettingsServices {
  // The draw resolution scale the renderer uses now (0 when unknown).
  std::function<uint32_t()> draw_resolution_scale;
  // Where the latest frame reached the window, in pixels.
  std::function<std::optional<std::pair<uint32_t, uint32_t>>()> output_size;
  // The output scalers the presenter has; temporal ones say whether their
  // runtime loaded.
  std::function<std::vector<rex::ui::UpscalerInfo>()> upscalers;
  // The presenter's frame generators; no FRAME GENERATION row without one.
  std::function<std::vector<rex::ui::UpscalerInfo>()> frame_generators;
  // Connected displays, active display info, and supported Vulkan present modes.
  std::function<std::vector<rex::ui::Window::DisplayMonitorInfo>()> enumerate_displays;
  std::function<rex::ui::Window::DisplayMonitorInfo()> current_display;
  std::function<uint32_t()> supported_present_modes;
  // SAVE PHOTO: saves the frame behind the menu as a PNG, as F8 saves it.
  std::function<void()> save_photo;
  // RETURN TO LAUNCHER: flushes saves/photos/shutdown and opens the launcher.
  std::function<void()> return_to_launcher;
  // Closes the window the way its close button does; no row without it.
  std::function<void()> quit;
  // The player's .cube colour LUTs; no COLOUR LUT row without one.
  std::filesystem::path luts_dir;
  // Where DUMP TEXTURES writes; no row without it.
  std::filesystem::path texture_dumps_dir;
  // The save backups; no SAVE BACKUPS row without them.
  SaveBackups* save_backups = nullptr;
  // Save sync; no SAVE SYNC row without it.
  SaveSync* save_sync = nullptr;
  // Recommended Native ForzaTech hardware preset for the active GPU.
  std::function<lavender_shift::platform::HardwarePreset()> recommended_preset;
  // Achievements screen (SETTINGS > ACHIEVEMENTS, Shift+F7).
  std::function<std::unique_ptr<hostui::MenuScreen>()> achievements;
};

// The in-game settings screen: DISPLAY and GRAPHICS pages over the host UI.
// Every row applies while the game runs (the project's rule: no setting
// waits for a restart) and is saved to `config` at once, with a backup
// before the first save of the session.
std::unique_ptr<hostui::MenuScreen> CreateSettingsMenu(hostui::HostUi& host_ui,
                                                       config::HostConfig& config,
                                                       SettingsServices services = {});

// Master volume, 0 to 100, applied to the output mix.
void ApplyMasterVolume();

}  // namespace lavender_shift::ui
