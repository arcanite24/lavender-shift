#include "lavender_shift_app.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <optional>
#include <regex>
#include <sstream>
#include <string>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#endif

#include <rex/cvar.h>
#include <rex/filesystem.h>
#include <rex/input/input_system.h>
#include <rex/logging.h>
#include <rex/perf/counter.h>
#include <rex/ppc/probe.h>
#include <rex/runtime.h>
#include <rex/system/gpu_plugin.h>
#include <rex/system/kernel_state.h>
#include <rex/system/xthread.h>
#include <rex/thread.h>
#include <rex/ui/flags.h>
#include <rex/ui/keybinds.h>
#include <rex/ui/presenter.h>
#include <rex/ui/vulkan/provider.h>
#if defined(__ANDROID__)
#include <rex/ui/vulkan/android_gpu_driver.h>
#endif
#include <rex/ui/window.h>
#include <rex/ui/windowed_app_context.h>

#if !defined(__ANDROID__)
#include <SDL3/SDL_video.h>
#endif

#include "achievements/achievement_progress.h"
#include "auto_start.h"
#include "cheats.h"
#include "config/default_keys.h"
#include "cvar_cycle.h"
#include "diagnostics.h"
#include "diagnostics/cpu_profiler.h"
#include "diagnostics/session_recorder.h"
#include "fh2_render_test.h"
#include "frame_rate.h"
#include "graphics_hooks.h"
#include "guest_native/guest_native.h"
#include "guest_native/retire_code.h"
#include "hud_toggle.h"
#include "install_paths.h"
#include "mod/mod_host.h"
#include "mods/data_patches.h"
#include "mods/immersive_camera.h"
#include "mods/mods.h"
#include "mods/overlay_device.h"
#include "movie_hooks.h"
#include "native_audio/forzatech_audio_bridge.h"
#include "native_renderer/forzatech_bridge/forzatech_bridge.h"
#include "native_renderer/guest_output_renderer.h"
#include "native_renderer/shader_capture.h"
#include "oracle_trace.h"
#include "pause_menu_hooks.h"
#include "platform/display_hdr.h"
#include "platform/graphics_probe.h"
#include "platform/hardware_profile.h"
#include "platform/host_platform.h"
#include "save_backups.h"
#include "ui/bug_report_capture.h"
#include "ui/cpu_profiler_overlay.h"
#include "ui/debug_hud_panel.h"
#include "ui/frame_inspector.h"
#include "ui/host_style.h"
#include "ui/music.h"
#include "ui/photo_export.h"
#include "ui/settings_menu.h"
#include "ui/touch_pad.h"
#include "ui/xam_dialogs.h"
#include "wide_view.h"

LavenderShiftApp::~LavenderShiftApp() = default;

REXCVAR_DECLARE(std::string, gpu_backend);

REXCVAR_DEFINE_UINT32(lavender_config_schema, 31, "Lavender Shift",
                      "Lavender Shift host configuration schema version");
REXCVAR_DEFINE_BOOL(lavender_precompile_aot_shaders, false, "Lavender Shift",
                    "Compile <title>.fbo.aot.xpso ahead-of-time into the Vulkan driver "
                    "pipeline cache and exit cleanly without booting the game")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(lavender_disable_eco_qos, true, "Lavender Shift",
                    "Windows 11: disable EcoQoS power throttling so GPU recorder and worker "
                    "threads are not relegated to throttled efficiency states")
    .lifecycle(rex::cvar::Lifecycle::kRequiresRestart);

REXCVAR_DEFINE_BOOL(lavender_host_xam_dialogs, true, "Lavender Shift",
                    "Draw the game's message boxes and keyboard with the host UI (the game's "
                    "fonts, pad navigation) instead of the SDK's ImGui dialogs")
    .lifecycle(rex::cvar::Lifecycle::kRequiresRestart);
REXCVAR_DEFINE_BOOL(lavender_save_backups, true, "Lavender Shift",
                    "Copy the profile folders to <user>/backups/saves after the game saves (at "
                    "most every ten minutes, and at exit); the PROFILE page restores them")
    .lifecycle(rex::cvar::Lifecycle::kRequiresRestart);
REXCVAR_DEFINE_INT32(lavender_save_backup_count, 10, "Lavender Shift",
                     "Save backups to keep; older ones are deleted")
    .lifecycle(rex::cvar::Lifecycle::kRequiresRestart);
REXCVAR_DEFINE_STRING(lavender_sync_folder, "", "Lavender Shift",
                      "A folder a sync app (Syncthing, Dropbox, OneDrive...) keeps in step "
                      "between devices; the save and achievements are shared through it "
                      "(docs/SAVE_SYNC.md). Empty: off")
    .lifecycle(rex::cvar::Lifecycle::kRequiresRestart);
REXCVAR_DEFINE_STRING(enabled_mods, "", "Mods",
                      "The mods in <user>/mods to load, comma-separated, earlier ones winning "
                      "(src/mods/mods.h)")
    .lifecycle(rex::cvar::Lifecycle::kRequiresRestart);
REXCVAR_DEFINE_STRING(lavender_device_name, "", "Lavender Shift",
                      "This device's name as other devices show it in SAVE SYNC; empty uses "
                      "the computer's name")
    .lifecycle(rex::cvar::Lifecycle::kRequiresRestart);
#if !defined(__ANDROID__)
REXCVAR_DEFINE_BOOL(fh1_frame_inspector, false, "GPU",
                    "Open the desktop frame inspector on startup (Ctrl+F8 toggles it)")
    .lifecycle(rex::cvar::Lifecycle::kRequiresRestart);
REXCVAR_DEFINE_BOOL(fh1_frame_inspector_replay, false, "GPU",
                    "Start a desktop frame-dump workspace with the title suspended")
    .lifecycle(rex::cvar::Lifecycle::kRequiresRestart);
REXCVAR_DEFINE_INT32(fh1_frame_inspector_view, 0, "GPU",
                     "Initial replay inspector view: 0 color, 1 wireframe, 2 overdraw")
    .range(0, 2);
#endif
REXCVAR_DEFINE_BOOL(lavender_windows_hdr, false, "Display",
                    "Windows: turn HDR on for the game's display while the game runs, and "
                    "back off when it closes (a display already in HDR is left on)")
    .lifecycle(rex::cvar::Lifecycle::kHotReload);
REXCVAR_DEFINE_BOOL(lavender_hor_plus, false, "Display",
                    "Ultrawide: widen the horizontal field of view to the window's aspect "
                    "(Hor+), shown stretched from the 16:9 image; the HUD keeps its shape")
    .lifecycle(rex::cvar::Lifecycle::kHotReload);

namespace {

constexpr uint32_t kConfigSchema = 31;

std::string DefaultConfigText() {
  std::ostringstream output;
  output << "# Lavender Shift host configuration, written by the in-game menu (F6).\n"
            "# Increment this only with an explicit migration.\n"
            "lavender_config_schema = "
         << kConfigSchema << "\n"
            // Keyboard and mouse beside any controller, as in Pinyon Shift: without
            // it a player with no controller cannot press Start at the title.
            "mnk_mode = true\n";
  // Driving-first keyboard keys (src/config/default_keys.h); older files
  // keep theirs until RESET KEYS on the CONTROLS page.
  for (const auto& key : lavender_shift::config::kDefaultKeys) {
    output << key.name << " = " << lavender_shift::config::Quote(key.keys) << "\n";
  }
  output <<
            "gpu_backend = \"vulkan\"\n"
            "host_present_fps_limit = 0\n"
            "clear_memory_page_state = false\n"
#if defined(_WIN32)
            // LOW-SPEC's shader translation (src/ui/settings_menu.cpp, GRAPHICS
            // PRESET). It needs a restart, so it goes in before the GPU starts; a
            // capable machine sets it back for the next start (ApplyFirstRunDefaults).
            "spirv_specialize_texture_signs = true\n"
            "spirv_fast_pixel_math = true\n"
            "spirv_implicit_lod_2d = true\n"
#endif
            ;
  return output.str();
}

bool EnsureSupportedConfig(const std::filesystem::path& path, bool& created, bool& migrated) {
  created = false;
  migrated = false;
  std::error_code dir_error;
  std::filesystem::create_directories(path.parent_path(), dir_error);
  if (!std::filesystem::exists(path, dir_error)) {
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    if (!output) {
      return false;
    }
    output << DefaultConfigText();
    created = true;
    return output.good();
  }

  const auto config_contents = lavender_shift::config::ReadFile(path);
  if (!config_contents) {
    return false;
  }
  std::string config_text = *config_contents;

  // Quote bare DualSense enum strings if an older build wrote them unquoted.
  {
    const std::regex bare_dualsense(
        R"((^|\n)(\s*pad_ds_(?:triggers|lightbar)\s*=\s*)([A-Za-z]+)(?=\s*(?:#[^\n]*)?(?:\r?\n|$)))");
    if (std::regex_search(config_text, bare_dualsense)) {
      std::filesystem::path backup = path;
      backup += ".dualsense.bak";
      std::error_code backup_error;
      std::filesystem::copy_file(path, backup, std::filesystem::copy_options::overwrite_existing,
                                 backup_error);
      const std::string repaired = std::regex_replace(config_text, bare_dualsense, "$1$2\"$3\"");
      if (backup_error || !lavender_shift::config::WriteAtomically(path, repaired)) {
        return false;
      }
      config_text = repaired;
      migrated = true;
    }
  }
  // Empty `name = ` lines make the whole file invalid TOML; give them `""`.
  {
    const std::regex empty_value(R"((^|\n)(\s*[A-Za-z0-9_]+\s*=)[ \t]*(?=\r?\n|$))");
    if (std::regex_search(config_text, empty_value)) {
      std::filesystem::path backup = path;
      backup += ".emptyvalue.bak";
      std::error_code backup_error;
      std::filesystem::copy_file(path, backup, std::filesystem::copy_options::overwrite_existing,
                                 backup_error);
      const std::string repaired = std::regex_replace(config_text, empty_value, "$1$2 \"\"");
      if (backup_error || !lavender_shift::config::WriteAtomically(path, repaired)) {
        return false;
      }
      config_text = repaired;
      migrated = true;
    }
  }
  // Unquoted `present_frame_generation = off` makes TOML invalid and drops
  // every setting at startup; quote the value.
  {
    const std::regex bare_frame_generation(
        R"((^|\n)(\s*present_frame_generation\s*=\s*)([A-Za-z0-9_]+)(?=\s*(?:#[^\n]*)?(?:\r?\n|$)))");
    if (std::regex_search(config_text, bare_frame_generation)) {
      std::filesystem::path backup = path;
      backup += ".framegeneration.bak";
      std::error_code backup_error;
      std::filesystem::copy_file(path, backup, std::filesystem::copy_options::overwrite_existing,
                                 backup_error);
      const std::string repaired =
          std::regex_replace(config_text, bare_frame_generation, "$1$2\"$3\"");
      if (backup_error || !lavender_shift::config::WriteAtomically(path, repaired)) {
        return false;
      }
      config_text = repaired;
      migrated = true;
    }
  }

  const std::regex schema_pattern(
      R"((?:^|\n)\s*lavender_config_schema\s*=\s*([0-9]+)\s*(?:#.*)?(?:\r?\n|$))");
  std::smatch match;
  if (!std::regex_search(config_text, match, schema_pattern) || match.size() != 2) {
    // Reject malformed non-numeric lavender_config_schema lines.
    if (std::regex_search(config_text, std::regex(R"((?:^|\n)\s*lavender_config_schema\s*=)"))) {
      return false;
    }
    std::filesystem::path backup = path;
    backup += ".noschema.bak";
    std::error_code backup_error;
    std::filesystem::copy_file(path, backup, std::filesystem::copy_options::overwrite_existing,
                               backup_error);
    if (backup_error) {
      return false;
    }
    std::string repaired;
    const std::string newline = config_text.find("\r\n") != std::string::npos ? "\r\n" : "\n";
    std::istringstream lines(DefaultConfigText());
    for (std::string line; std::getline(lines, line);) {
      const auto separator = line.find(" = ");
      if (separator != std::string::npos) {
        const std::string name = line.substr(0, separator);
        if (lavender_shift::config::GetValue(config_text, name).has_value()) {
          continue;
        }
      }
      repaired += line + newline;
    }
    repaired += config_text;
    if (!lavender_shift::config::GetValue(repaired, "display_mode").has_value()) {
      const auto fs_val = lavender_shift::config::GetValue(repaired, "fullscreen");
      const bool was_fs = !fs_val || *fs_val == "true" || *fs_val == "TRUE";
      repaired = lavender_shift::config::SetValue(
          repaired, "display_mode", was_fs ? "\"borderless\"" : "\"windowed\"");
    }
    if (!lavender_shift::config::WriteAtomically(path, repaired)) {
      return false;
    }
    migrated = true;
    return true;
  }

  try {
    const uint32_t schema = std::stoul(match[1].str());
    if (schema >= kConfigSchema) {
      // Exact match or newer launcher/downgrade: keep unchanged; unknown keys are ignored.
      return true;
    }
    if (schema < 1) {
      return false;
    }

    std::filesystem::path backup = path;
    backup += ".schema" + std::to_string(schema) + ".bak";
    std::error_code backup_error;
    std::filesystem::copy_file(path, backup, std::filesystem::copy_options::skip_existing,
                               backup_error);
    if (backup_error && backup_error != std::errc::file_exists) {
      return false;
    }

    std::string migrated_text = config_text;
    migrated_text.replace(static_cast<size_t>(match.position(1)),
                          static_cast<size_t>(match.length(1)), std::to_string(kConfigSchema));
    if (schema < 26) {
      migrated_text = std::regex_replace(
          migrated_text,
          std::regex(R"((^|\n)(\s*clear_memory_page_state\s*=\s*)true)", std::regex::icase),
          "$1$2false");
    }
    if (schema < 28) {
      migrated_text = std::regex_replace(
          migrated_text,
          std::regex(R"re((^|\n)(\s*gpu_backend\s*=\s*)"[^"]*")re", std::regex::icase),
          "$1$2\"vulkan\"");
    }
    if (schema < 29) {
      for (const auto& key : lavender_shift::config::kSchema28Keys) {
        if (!lavender_shift::config::GetValue(migrated_text, key.name)) {
          migrated_text = lavender_shift::config::SetValue(
              migrated_text, key.name, lavender_shift::config::Quote(key.keys));
        }
      }
    }
    if (schema < 30) {
      migrated_text = std::regex_replace(
          migrated_text, std::regex(R"((host_present_fps_limit\s*=\s*)\d+)", std::regex::icase),
          "$1 0");
    }
    if (schema < 31 && !lavender_shift::config::GetValue(migrated_text, "display_mode")) {
      const auto fs_val = lavender_shift::config::GetValue(migrated_text, "fullscreen");
      const bool was_fs = !fs_val || *fs_val == "true" || *fs_val == "TRUE";
      migrated_text = lavender_shift::config::SetValue(
          migrated_text, "display_mode", was_fs ? "\"borderless\"" : "\"windowed\"");
    }

    const std::pair<const char*, const char*> defaults[] = {
        {"gpu_backend", "\"vulkan\""},
        {"host_present_fps_limit", "0"},
        {"clear_memory_page_state", "false"},
        {"mnk_mode", "true"},
    };
    for (const auto& [name, literal] : defaults) {
      if (!lavender_shift::config::GetValue(migrated_text, name)) {
        migrated_text = lavender_shift::config::SetValue(migrated_text, name, literal);
      }
    }

    if (!lavender_shift::config::WriteAtomically(path, migrated_text)) {
      return false;
    }
    migrated = true;
    return true;
  } catch (const std::exception&) {
    return false;
  }
}

// The GPU stopped answering (TDR or driver fault): explain what happened and
// exit 1309 so launchers can advise instead of filing a crash.
void OnHostGpuLoss() {
  lavender_shift::diagnostics::RecordEvent(
      "graphics.device_lost", {{"gpu_backend", rex::cvar::GetFlagByName("gpu_backend")}});
  lavender_shift::platform::RestoreDisplayHdr();
  if (!lavender_shift::fh2_render_test::Enabled()) {
    lavender_shift::platform::ShowFatalError(
        "Graphics driver stopped responding",
        "The graphics driver stopped responding, so Lavender Shift has to close. Your "
        "progress up to the last save is kept. Install the newest graphics driver; on "
        "integrated or older graphics, choose a lower graphics preset or resolution scale.");
  }
  lavender_shift::platform::ExitImmediately(1309);
}

// WINDOWS HDR (Pinyon Shift's switch): HDR on for the display showing the
// window, or before the window exists for the primary display, which always
// holds the desktop's origin.
void TurnOnWindowsHdr(void* native_window) {
  const auto result = native_window ? lavender_shift::platform::TurnOnDisplayHdr(native_window)
                                    : lavender_shift::platform::TurnOnDisplayHdrAt(0, 0);
  lavender_shift::diagnostics::RecordEvent(
      "display.windows_hdr", {{"result", lavender_shift::platform::DisplayHdrResultName(result)}});
}

}  // namespace

// Stage 0 renders through ShiftGlue's Xenos (PM4) plugin, rexgpu-fh1, unless
// --gpu_plugin names another one.
void LavenderShiftApp::OnPreSetup(rex::RuntimeConfig& config) {
  lavender_shift::platform::ApplyProcessPerformancePolicy(REXCVAR_GET(lavender_disable_eco_qos));
  lavender_shift::platform::ApplyAndroidThreadQoS(true);
  rex::system::SetHostGpuLossHandler(&OnHostGpuLoss);
  // Before the guest reads its video mode (frame generation's render cap is
  // half of it).
  lavender_shift::frame_rate::PublishRefreshRate(window() ? window()->GetNativeWindowHandle()
                                                          : nullptr);
  // WINDOWS HDR: before the swapchain is made, so the presenter is offered
  // scRGB. A display a crashed run left in HDR is turned back off first. The
  // list lives in the player's own folder, also while a modded profile plays.
  lavender_shift::platform::SetDisplayHdrRestoreFile(photos_dir_.parent_path() / "cache" /
                                                     "windows_hdr_restore.txt");
  // On another MONITOR it waits for the window (OnPostSetup).
  if (REXCVAR_GET(lavender_windows_hdr)) {
    if (REXCVAR_GET(monitor) <= 0) TurnOnWindowsHdr(nullptr);
  } else if (const int restored = lavender_shift::platform::RestoreDisplayHdr()) {
    lavender_shift::diagnostics::RecordEvent(
        "display.windows_hdr",
        {{"result", "restored_after_crash"}, {"displays", std::to_string(restored)}});
  }
  if (config.gpu_plugin.empty()) {
    config.gpu_plugin = "fh1";
  }
  if (config.gpu_plugin == "fh1" && rex::cvar::GetFlagByName("gpu_backend") == "any") {
    rex::cvar::SetFlagByName("gpu_backend", "vulkan");
    lavender_shift::diagnostics::RecordEvent("config.gpu_backend_defaulted",
                                             {{"from", "any"}, {"to", "vulkan"}});
  }
#if defined(_WIN32)
  // A PC whose GPU has no Vulkan 1.3 driver but does have Direct3D feature
  // level 11_0 starts on the experimental Direct3D 11 backend for this run.
  if (config.gpu_plugin == "fh1" && rex::cvar::GetFlagByName("gpu_backend") == "vulkan" &&
      !lavender_shift::fh2_render_test::Enabled()) {
    const uint32_t vulkan = lavender_shift::platform::BestVulkanDeviceApiVersion();
    const bool vulkan13 = (vulkan >> 22) > 1 || ((vulkan >> 22) == 1 && ((vulkan >> 12) & 0x3FF) >= 3);
    if (!vulkan13 && lavender_shift::platform::HasDirect3D11FeatureLevel11()) {
      rex::cvar::SetFlagByName("gpu_backend", "d3d11");
      REXLOG_INFO("No Vulkan 1.3 device (best {}.{}); using the Direct3D 11 backend", vulkan >> 22,
                  (vulkan >> 12) & 0x3FF);
      lavender_shift::diagnostics::RecordEvent(
          "config.gpu_backend_fallback",
          {{"from", "vulkan"},
           {"to", "d3d11"},
           {"vulkan_version",
            std::to_string(vulkan >> 22) + "." + std::to_string((vulkan >> 12) & 0x3FF)}});
    }
  }
#endif
  // Loaded here rather than by the SDK just after, so its settings exist when
  // Lavender's defaults are set; on failure the SDK loads it again and reports.
  if (!config.graphics) {
    config.graphics = rex::system::LoadGpuPlugin(config.gpu_plugin, REXCVAR_GET(gpu_backend));
  }
  lavender_shift::fh2_render_test::Configure(config);
  // FH2 has no split screen and only user 0 is signed in, so every pad plays
  // as user 0, as in Pinyon Shift (its #553). With the SDK's slot assignment
  // a pad behind a virtual one (Steam Input, ViGEm) or a wheel pressed Start
  // as user 1 and FH2 showed "No Profiles".
  if (!lavender_shift::fh2_render_test::Enabled() && config.input_factory) {
    const bool auto_start_armed = lavender_shift::auto_start::Configure(user_root_);
    config.input_factory = [base = config.input_factory, auto_start_armed](bool tool_mode) {
      auto input = base(tool_mode);
      if (auto* system = dynamic_cast<rex::input::InputSystem*>(input.get())) {
        if (!tool_mode) {
          system->AddDriver(lavender_shift::ui::TouchPad::Get().CreateDriver());
          if (auto_start_armed) {
            system->AddDriver(lavender_shift::auto_start::CreateDriver());
          }
        }
        system->SetDeviceAssignment(std::make_unique<rex::input::SharedAssignment>());
      }
      return input;
    };
  }
  // Lavender's defaults where the SDK's differ, set once the GPU plugin has
  // registered its settings and before the runtime starts; a value from the
  // config file or the command line wins. Each game frame is shown exactly once, paced by
  // vsync: presenting on the host's own 60 Hz clock instead showed 8.4 repeated
  // and 9.0 dropped frames a second in free roam, because FH2 renders a frame
  // after a single 120 Hz guest vblank when the one before it ran late
  // (docs/STAGE0.md, "Frame pacing"). Keeping CPU-written pages between frames
  // took the free-roam route's process CPU from 1.58 to 1.36 cores with frame
  // times and pacing unchanged (docs/PINYON_PARITY.md, LP-1.2). Pinyon's
  // separate GPU recorder thread then cost 0.09 cores more, so it stays off
  // (LP-1.1).
  //
  // The motion blur's velocity pass reads each pixel's stencil as an object
  // ID, and its test for flag values (bit 7) starts just above 0x80, so the
  // road the car shadow's stencil volume marks with 0x80 took an identity
  // transform and stayed sharp: a square with no blur under moving cars.
  // A threshold of 0.5 counts 0x80 as a flag too (docs/STAGE0.md, "Motion blur").
  for (const auto& [name, value] :
       {std::pair{"pinyon_shift_fh1_source_presentation", "true"},
        std::pair{"host_present_fps_limit", "0"}, std::pair{"clear_memory_page_state", "false"},
        std::pair{"fh1_readback_enclosing_sizes", "2048x2048,1024x1024"},
        std::pair{"gpu_pixel_constant_fixups", "ADD2563BA387C2BF:253.w:3F008100=3F000000"}}) {
    if (rex::cvar::GetFlagSource(name) == rex::cvar::Source::kDefault) {
      rex::cvar::SetFlagByName(name, value);
    }
  }
  const auto cfg_text =
      host_config_ ? lavender_shift::config::ReadFile(host_config_->path()) : std::nullopt;
  auto user_set = [&](const char* key) {
    return rex::cvar::GetFlagSource(key) != rex::cvar::Source::kDefault ||
           (cfg_text && lavender_shift::config::GetValue(*cfg_text, key).has_value());
  };
  std::string effective_renderer = rex::cvar::GetFlagByName("lavender_native_renderer");
  if (rex::cvar::GetFlagSource("lavender_native_renderer") == rex::cvar::Source::kDefault &&
      cfg_text) {
    effective_renderer =
        lavender_shift::config::GetValue(*cfg_text, "lavender_native_renderer")
            .value_or(effective_renderer);
  }
  std::string effective_compare = rex::cvar::GetFlagByName("lavender_native_renderer_compare");
  if (rex::cvar::GetFlagSource("lavender_native_renderer_compare") == rex::cvar::Source::kDefault &&
      cfg_text) {
    effective_compare =
        lavender_shift::config::GetValue(*cfg_text, "lavender_native_renderer_compare")
            .value_or(effective_compare);
  }
  std::string effective_parity_dir = rex::cvar::GetFlagByName("lavender_parity_bundle_dir");
  if (rex::cvar::GetFlagSource("lavender_parity_bundle_dir") == rex::cvar::Source::kDefault &&
      cfg_text) {
    effective_parity_dir =
        lavender_shift::config::GetValue(*cfg_text, "lavender_parity_bundle_dir")
            .value_or(effective_parity_dir);
  }
  const bool native_zero_xenos =
      config.gpu_plugin == "fh1" && effective_renderer != "xenos" &&
      (effective_compare.empty() || effective_compare == "0") && effective_parity_dir.empty();
  if (native_zero_xenos) {
    // Native Zero-Xenos runs with 0 Xenos draws; skip Xenos's 256 MB upfront texture prealloc
    // and background Xenos AOT pipeline prewarming on all platforms unless explicitly requested.
    if (!user_set("vulkan_texture_memory_prealloc_mb")) {
      rex::cvar::SetFlagByName("vulkan_texture_memory_prealloc_mb", "0");
      REXLOG_INFO(
          "Native ForzaTech Zero-Xenos: vulkan_texture_memory_prealloc_mb=0 (Xenos prealloc disabled)");
    }
    if (!REXCVAR_GET(lavender_precompile_aot_shaders) && !user_set("vulkan_aot_pipelines")) {
      rex::cvar::SetFlagByName("vulkan_aot_pipelines", "false");
      REXLOG_INFO("Native ForzaTech Zero-Xenos: vulkan_aot_pipelines=false (Xenos AOT disabled)");
    }
  }
#if defined(__ANDROID__)
  // Native ForzaTech benefits from Adreno GMEM tile memory; ShiftGlue's legacy
  // Xenos-oriented default (TU_DEBUG=sysmem) disabled tiling and tripled scene
  // GPU time on Adreno 740 (~20 ms -> ~7 ms, eliminating VK_SUBOPTIMAL_KHR
  // stalls). Keep TU_DEBUG=sysmem available for explicit xenos mode or user
  // TOML/CLI overrides.
  if (config.gpu_plugin == "fh1" && effective_renderer != "xenos") {
    if (!user_set("android_gpu_driver_sysmem")) {
      rex::cvar::SetFlagByName("android_gpu_driver_sysmem", "false");
      REXLOG_INFO("Native ForzaTech Android: android_gpu_driver_sysmem=false (GMEM tiling enabled)");
    }
    // Pin max GPU turbo clocks on air-/fan-cooled handhelds, while letting KGSL DVFS scale
    // clocks naturally on passively cooled phones.
    if (!user_set("android_gpu_turbo")) {
      const bool air_cooled = lavender_shift::platform::IsAirCooledAndroidDevice();
      rex::cvar::SetFlagByName("android_gpu_turbo", air_cooled ? "true" : "false");
      REXLOG_INFO("Native ForzaTech Android: android_gpu_turbo={} ({})",
                  air_cooled ? "true" : "false",
                  air_cooled ? "air-cooled device detected"
                             : "passively cooled device, KGSL DVFS enabled");
    }
  }
#endif
  if (REXCVAR_GET(lavender_precompile_aot_shaders)) {
    rex::cvar::SetFlagByName("vulkan_aot_pipelines", "true");
    rex::cvar::SetFlagByName("vulkan_aot_prewarm_threads", "-1");
    rex::cvar::SetFlagByName("store_shaders", "true");
  }
  lavender_shift::diagnostics::RecordEvent(
      "runtime.setup.begin",
      {{"graphics_requested", (config.graphics || !config.gpu_plugin.empty()) ? "1" : "0"},
       {"gpu_plugin", config.gpu_plugin},
       {"audio_requested", config.audio_factory ? "1" : "0"},
       {"input_requested", config.input_factory ? "1" : "0"}});
}

bool LavenderShiftApp::SetupPresentation() {
  if (ReXApp::SetupPresentation()) {
    if (lavender_shift::platform::EnvironmentFlag("LAVENDER_SHIFT_GPU_LOSS_SELF_TEST")) {
      rex::system::ReportHostGpuLoss();
    }
    return true;
  }
  lavender_shift::diagnostics::RecordEvent(
      "graphics.unavailable", {{"gpu_backend", rex::cvar::GetFlagByName("gpu_backend")}});
  if (!lavender_shift::fh2_render_test::Enabled() &&
      rex::cvar::GetFlagByName("gpu_backend") == "d3d11") {
    lavender_shift::platform::ShowFatalError(
        "Graphics unavailable",
        "Lavender Shift could not start the experimental Direct3D 11 backend, which it "
        "uses when the GPU has no Vulkan 1.3 driver. Install the newest graphics "
        "driver, then retry; the runtime log names the step that failed.");
  } else if (!lavender_shift::fh2_render_test::Enabled()) {
    lavender_shift::platform::ShowFatalError(
        "Graphics unavailable",
        "Lavender Shift could not start the graphics device. It needs a GPU whose "
        "driver supports Vulkan 1.3. Install the newest driver from AMD, Intel or "
        "NVIDIA, then retry. Older integrated graphics, such as Intel HD Graphics "
        "before the 6th generation, cannot run the game.");
  }
  lavender_shift::platform::ExitImmediately(1308);
}

void LavenderShiftApp::OnPostLoadXexImage() {
  const auto title_id = runtime() && runtime()->kernel_state()
                            ? runtime()->kernel_state()->title_id()
                            : 0u;
  char title[16]{};
  std::snprintf(title, sizeof(title), "%08X", title_id);
  lavender_shift::diagnostics::RecordEvent("xex.loaded", {{"title_id", title}});
  lavender_shift::guest_native::RetireGuestCode(runtime() ? runtime()->memory() : nullptr);
  ApplyFirstRunDefaults();
}

// The settings live with the player's data, in <user>/config, so each user
// root (a test copy included) keeps its own. The SDK loads the file before
// anything reads a setting; the settings menu edits it in place.
void LavenderShiftApp::OnConfigurePaths(rex::PathConfig& paths) {
  // Started on its own, with no folders named: the ones setup put beside it.
  const bool found_install = lavender_shift::install::ResolveDefaults(paths);
  if (!lavender_shift::install::ClaimUserRoot(paths.user_data_root)) {
    lavender_shift::install::ShowAlreadyRunning();
    std::exit(0);
  }
  // Crash reports, stall dumps and session events (LP-1.10) from here on.
  lavender_shift::diagnostics::Initialize(paths.user_data_root);
  // The gamepad mappings the build puts beside the game (CMakeLists.txt),
  // wherever it was started from; SDL would look in the current folder.
  if (rex::cvar::GetFlagSource("hid_mappings_file") == rex::cvar::Source::kDefault) {
    rex::cvar::SetFlagByName(
        "hid_mappings_file",
        rex::path_to_utf8(rex::filesystem::GetExecutableFolder() / "gamecontrollerdb.txt"));
  }
  if (found_install) {
    lavender_shift::diagnostics::RecordEvent(
        "install.found", {{"game", rex::path_to_utf8(paths.game_data_root)},
                          {"user", rex::path_to_utf8(paths.user_data_root)}});
  }
  paths.config_path = paths.user_data_root / "config" / "lavender_shift.toml";
  const bool aot_precompile_only = REXCVAR_GET(lavender_precompile_aot_shaders);
  // A restore chosen on the PROFILE page, before the title reads its saves.
  if (!aot_precompile_only) {
    lavender_shift::SaveBackups::ApplyPendingRestore(paths.user_data_root,
                                                     paths.user_data_root / "backups" / "saves");
  }
  user_root_ = paths.user_data_root;
  // Save sync, also before the title reads its saves and the runtime its
  // achievement unlocks: a save another device continued from this one's
  // is put in place, and every device's unlocks are merged.
  // The settings file is loaded only after this, so its values are read
  // here when the command line did not set them.
  const auto setting = [&](const char* name, std::string value) {
    if (rex::cvar::GetFlagSource(name) == rex::cvar::Source::kDefault) {
      if (auto text = lavender_shift::config::ReadFile(paths.config_path)) {
        value = lavender_shift::config::GetValue(*text, name).value_or(value);
      }
    }
    return value;
  };
  if (!aot_precompile_only) {
    const bool scripted_route =
        (std::getenv("LAVENDER_SHIFT_FH2_RENDER_TEST_SCRIPT") != nullptr) ||
        !rex::cvar::GetFlagByName("fh2_render_test_script").empty();
    const std::string sync_folder =
        scripted_route ? std::string{}
                       : setting("lavender_sync_folder", REXCVAR_GET(lavender_sync_folder));
    if (!sync_folder.empty()) {
      save_sync_ = std::make_unique<lavender_shift::SaveSync>(
          paths.user_data_root, rex::to_path(sync_folder),
          setting("lavender_device_name", REXCVAR_GET(lavender_device_name)));
      sync_startup_ = save_sync_->Startup();
    }
  }
  photos_dir_ = paths.user_data_root / "photos";
  bool config_created = false;
  bool config_migrated = false;
  if (!EnsureSupportedConfig(paths.config_path, config_created, config_migrated)) {
    lavender_shift::diagnostics::RecordEvent(
        "config.unsupported", {{"path", rex::path_to_utf8(paths.config_path)},
                               {"required_schema", std::to_string(kConfigSchema)}});
    lavender_shift::platform::ShowFatalError(
        "Unsupported configuration",
        "Lavender Shift could not create the host configuration, or its schema is "
        "unsupported. Remove or migrate lavender_shift.toml before retrying.");
    lavender_shift::platform::ExitImmediately(1306);
  }
  config_created_ = config_created;
  host_config_ = std::make_unique<lavender_shift::config::HostConfig>(paths.config_path);
  lavender_shift::diagnostics::RecordEvent(
      "paths.configured",
      {{"game", rex::path_to_utf8(paths.game_data_root)},
       {"user", rex::path_to_utf8(paths.user_data_root)},
       {"config", rex::path_to_utf8(paths.config_path)},
       {"config_schema", std::to_string(kConfigSchema)},
       {"config_created", config_created ? "1" : "0"},
       {"config_migrated", config_migrated ? "1" : "0"}});
  // Mods that change more than how the game looks or sounds play a separate
  // profile, <user>-modded, which starts as a copy of the player's saves,
  // unlocks and caches. The settings, logs, photos, backups and save sync
  // stay with the player's own folder.
  std::error_code error;
  enabled_mods_ = setting("enabled_mods", REXCVAR_GET(enabled_mods));
  if (!enabled_mods_.empty() &&
      !lavender_shift::mods::ShareSave(paths.user_data_root, enabled_mods_)) {
    const auto modded = lavender_shift::mods::ModdedProfile(paths.user_data_root);
    if (!std::filesystem::exists(modded, error)) {
      std::filesystem::create_directories(modded, error);
      for (const auto& entry : std::filesystem::directory_iterator(paths.user_data_root, error)) {
        const auto name = entry.path().filename();
        if (entry.is_directory(error) && (lavender_shift::IsSaveFolder(name) ||
                                          name == "achievements" || name == "cache")) {
          std::filesystem::copy(entry.path(), modded / name,
                                std::filesystem::copy_options::recursive, error);
        }
      }
      lavender_shift::diagnostics::RecordEvent(
          "mod.profile.created",
          {{"path", rex::path_to_utf8(modded)}, {"error", error ? error.message() : ""}});
    }
    paths.user_data_root = modded;
  }
}

// The enabled mods' files: game/ over the disc's files, textures/ and
// shaders/ ahead of any folders the settings name.
void LavenderShiftApp::MountMods() {
  // The immersive camera's camera.zip (src/mods/immersive_camera.h), kept in
  // the player's own cache and served behind every mod's files.
  const auto immersive_camera = lavender_shift::mods::BuildImmersiveCamera(
      game_data_root(), photos_dir_.parent_path() / "cache");
  std::vector<std::filesystem::path> game_roots;
  if (!enabled_mods_.empty()) {
    lavender_shift::mods::Load(user_root_, enabled_mods_);
    lavender_shift::mod::LoadMods(
        user_root_, enabled_mods_,
        {host_config_.get(), [this](std::function<void()> task) {
           if (window()) window()->app_context().CallInUIThreadDeferred(std::move(task));
         }});
  }
  const auto join = [](const std::vector<std::filesystem::path>& roots, std::string configured) {
    std::string dirs;
    for (const auto& root : roots) dirs += (dirs.empty() ? "" : ";") + rex::path_to_utf8(root);
    if (!configured.empty()) dirs += ";" + configured;
    return dirs;
  };
  const auto append_unique = [](std::vector<std::filesystem::path>& dst,
                                const std::vector<std::filesystem::path>& src) {
    for (const auto& p : src) {
      if (std::find(dst.begin(), dst.end(), p) == dst.end()) dst.push_back(p);
    }
  };
  // Defined in the GPU module, so set by name.
  for (const auto& [folder, cvar] : {std::pair{"textures", "texture_replacement_dirs"},
                                     std::pair{"shaders", "vulkan_shader_override_dirs"}}) {
    auto roots = lavender_shift::mods::Roots(folder);
    append_unique(roots, std::string_view(folder) == "textures"
                             ? lavender_shift::mod::TextureRoots()
                             : lavender_shift::mod::ShaderRoots());
    if (!roots.empty()) {
      const std::string dirs = join(roots, rex::cvar::GetFlagByName(cvar));
      rex::cvar::SetFlagByName(cvar, dirs);
      lavender_shift::diagnostics::RecordEvent("mod.folders", {{"kind", folder}, {"dirs", dirs}});
    }
  }
  if (!enabled_mods_.empty()) {
    game_roots = lavender_shift::mods::Roots("game");
    append_unique(game_roots, lavender_shift::mod::OverlayRoots("game"));
  }
  if (!immersive_camera.empty()) game_roots.push_back(immersive_camera);
  // Mods' patches.toml edits (src/mods/data_patches.h), applied to the file
  // the game would read and served ahead of every mod's files.
  std::vector<std::filesystem::path> mod_directories;
  for (const auto& mod : lavender_shift::mods::Mods()) {
    if (mod.loaded) mod_directories.push_back(mod.directory);
  }
  append_unique(mod_directories, lavender_shift::mod::ModDirectories());
  if (!mod_directories.empty()) {
    const auto patched = photos_dir_.parent_path() / "cache" / "data-patches";
    const auto result = lavender_shift::mods::BuildDataPatches(mod_directories, game_data_root(),
                                                               game_roots, patched);
    for (const auto& problem : result.problems) REXLOG_WARN("Mods: {}", problem);
    if (result.files) {
      game_roots.insert(game_roots.begin(), patched);
      REXLOG_INFO("Mods: {} data patch(es) applied to {} file(s)", result.applied, result.files);
    }
    lavender_shift::diagnostics::RecordEvent(
        "mod.data_patches", {{"files", std::to_string(result.files)},
                             {"edits", std::to_string(result.applied)},
                             {"problems", std::to_string(result.problems.size())}});
  }
  // mods_log_game_files needs the overlay even with no mod files under it;
  // an empty folder of its own, never data-patches, whose files may be stale.
  if (game_roots.empty() && !rex::cvar::GetFlagByName("mods_log_game_files").empty()) {
    auto empty = photos_dir_.parent_path() / "cache" / "empty-overlay";
    std::error_code error;
    std::filesystem::create_directories(empty, error);
    game_roots.push_back(std::move(empty));
  }
  if (auto roots = std::move(game_roots); !roots.empty()) {
    mod_game_roots_ = roots;
    auto overlay = std::make_unique<lavender_shift::mods::OverlayDevice>(
        "\\Device\\Harddisk0\\Partition1", game_data_root(), std::move(roots));
    if (overlay->Initialize() && runtime()->file_system()->ReplaceDevice(std::move(overlay))) {
      lavender_shift::diagnostics::RecordEvent("mod.overlay.mounted");
    } else {
      REXLOG_ERROR("Mods: could not mount the game file overlay");
      lavender_shift::diagnostics::RecordEvent("mod.overlay.error");
    }
  }
}

std::optional<rex::PathConfig> LavenderShiftApp::OnFinalizePaths(
    const rex::PathConfig& defaults, std::function<void(rex::PathConfig)> resume) {
  (void)resume;
  auto refresh = lavender_shift::platform::DisplayRefreshRate(
      window() ? window()->GetNativeWindowHandle() : nullptr);
#if !defined(_WIN32) && !defined(__ANDROID__)
  if (!refresh) {
    const SDL_DisplayID display = SDL_GetPrimaryDisplay();
    if (const SDL_DisplayMode* mode = display ? SDL_GetCurrentDisplayMode(display) : nullptr;
        mode && mode->refresh_rate > 1.0f) {
      refresh = uint32_t(std::lround(mode->refresh_rate));
    }
  }
#endif
  if (refresh && *refresh >= 24 && *refresh <= 240) {
    REXCVAR_SET(video_mode_refresh_rate, double(*refresh));
    lavender_shift::diagnostics::RecordEvent("display.refresh.detected",
                                             {{"hz", std::to_string(*refresh)}});
  }
  return defaults;
}

void LavenderShiftApp::OnConfigureFonts(ImFontAtlas* atlas) {
  float dpi_scale = 1.0f;
  if (const rex::ui::Window* host_window = window()) {
    dpi_scale = float(host_window->GetDpi()) / float(host_window->GetMediumDpi());
  }
  lavender_shift::ui::ConfigureHostFonts(atlas, dpi_scale);
}

void LavenderShiftApp::OnConfigureStyle(ImGuiStyle& imgui_style, rex::ui::Style& ui_style) {
  lavender_shift::ui::ConfigureHostStyle(imgui_style, ui_style);
}

// --perf_log_csv=<path> writes one row of the SDK's counters per frame; the
// SDK leaves opening it to the app.
void LavenderShiftApp::OnPostInitLogging() {
  const std::string perf_csv = rex::cvar::GetFlagByName("perf_log_csv");
  if (!perf_csv.empty()) {
    rex::perf::SetCsvLogPath(perf_csv);
  }
}

void LavenderShiftApp::OnPostSetup() {
#if !defined(__ANDROID__)
  rex::ui::RegisterBind("bind_frame_inspector", "Ctrl+F8", "Toggle the desktop frame inspector",
                        [this] { ToggleFrameInspector(); });
  if (REXCVAR_GET(fh1_frame_inspector) || REXCVAR_GET(fh1_frame_inspector_replay)) {
    ToggleFrameInspector();
  }
  // The pointer hides over the game window after a few idle seconds and
  // comes back when the mouse moves (Pinyon's #1076). Mouse capture hides
  // it and then restores this.
  if (window()) {
    window()->app_context().CallInUIThreadDeferred([this] {
      if (window()) window()->SetCursorVisibility(rex::ui::Window::CursorVisibility::kAutoHidden);
    });
  }
#endif
  MountMods();
  if (!REXCVAR_GET(lavender_precompile_aot_shaders)) {
    lavender_shift::native_renderer::forzatech_bridge::MountConfig render_mount{};
    render_mount.game_root = game_data_root();
    render_mount.tu_path = update_data_root();
    render_mount.cache_dir = photos_dir_.parent_path() / "cache" / "forzatech_render";
    render_mount.mod_roots = mod_game_roots_;
    lavender_shift::native_renderer::forzatech_bridge::Install(
        runtime() ? runtime()->graphics_system() : nullptr, render_mount);

    lavender_shift::native_audio::forzatech_audio_bridge::MountConfig audio_mount{};
    audio_mount.game_root = game_data_root();
    audio_mount.tu_path = update_data_root();
    audio_mount.cache_dir = photos_dir_.parent_path() / "cache" / "forzatech_audio";
    audio_mount.mod_roots = mod_game_roots_;
    audio_mount.input_system =
        runtime() ? static_cast<rex::input::InputSystem*>(runtime()->input_system()) : nullptr;
    lavender_shift::native_audio::forzatech_audio_bridge::Install(audio_mount);
  }
  lavender_shift::native_renderer::InstallGuestOutputRenderer(
      runtime() ? runtime()->graphics_system() : nullptr);
  lavender_shift::native_renderer::InstallShaderCapture(
      runtime() ? runtime()->graphics_system() : nullptr);
  if (!REXCVAR_GET(lavender_precompile_aot_shaders)) {
    lavender_shift::fh2_render_test::Start(
        runtime() ? runtime()->graphics_system() : nullptr, &app_context(), window(),
        [this] { OnWindowCloseRequested(); });
  }
  lavender_shift::ui::InstallDebugHudPanel(
      {.toggle_renderer = [this] { ToggleNativeRenderer(); },
       .capture_dual_pair = [this] { CaptureDualBugReport(); },
       .capture_deep_bookmark = [this] { CaptureDeepBookmark(); },
       .capture_audio_bookmark = [this] { CaptureAudioBookmark(); }});
  if (imgui_drawer()) {
    session_overlay_ = std::make_unique<lavender_shift::ui::SessionOverlayDialog>(imgui_drawer());
    cpu_profiler_overlay_ = lavender_shift::ui::CreateCpuProfilerOverlay(imgui_drawer());
  }
  rex::ui::RegisterBind(
      "bind_cpu_profiler_dump", lavender_shift::config::kCpuProfilerDumpKeys,
      "Dump live CPU Profiler JSON/CSV spike report to <user>/logs/", [this] {
        lavender_shift::diagnostics::RequestCpuProfilerDump("hotkey");
        PostToast("CPU PROFILER", "Spike report queued", "Writing JSON/CSV to logs/");
      });
  rex::ui::RegisterBind(
      "bind_cpu_profiler", lavender_shift::config::kCpuProfilerKeys,
      "Toggle live CPU Profiler Mode (zero overhead when off)", [this] {
        const bool next = !lavender_shift::diagnostics::IsCpuProfilerEnabled();
        lavender_shift::diagnostics::SetCpuProfilerEnabled(next);
        if (next) {
          PostToast("CPU PROFILER", "ON (Shift+F3)", "Tracking per-stage CPU + world spikes");
        } else {
          const std::string dumped = lavender_shift::diagnostics::LastCpuProfilerDumpPath();
          const std::string fname =
              dumped.empty() ? "No frames captured"
                             : std::filesystem::path(dumped).filename().string();
          PostToast("CPU PROFILER", "OFF", fname);
        }
      });
  lavender_shift::diagnostics::session_recorder::InstallSessionRecorder(
      user_root_,
      runtime() ? static_cast<rex::input::InputSystem*>(runtime()->input_system()) : nullptr,
      [this](lavender_shift::diagnostics::session_recorder::BookmarkTriggerKind kind) {
        using Trigger = lavender_shift::diagnostics::session_recorder::BookmarkTriggerKind;
        if (kind == Trigger::kDeep) CaptureDeepBookmark();
        else if (kind == Trigger::kAudioOnly) CaptureAudioBookmark();
        else CaptureDualBugReport();
      });
  rex::ui::RegisterBind("bind_toggle_renderer", lavender_shift::config::kRendererToggleKeys,
                        "Toggle between Xenos and Shift Engine Native ForzaTech renderer",
                        [this] { ToggleNativeRenderer(); });
  rex::ui::RegisterBind("bind_bug_report_deep", "Shift+F12",
                        "Capture deep RE bookmark (pair + manifest + depth + 10s audio)",
                        [this] { CaptureDeepBookmark(); });
  rex::ui::RegisterBind("bind_bug_report_pair", lavender_shift::config::kRendererCaptureKeys,
                        "Capture same-frame Xenos + Native ForzaTech bug report pair",
                        [this] { CaptureDualBugReport(); });
  lavender_shift::movies::Install();
  lavender_shift::frame_rate::Install(window() ? window()->GetNativeWindowHandle() : nullptr);
  lavender_shift::ui::ApplyMasterVolume();
  rex::cvar::RegisterChangeCallback(
      "lavender_master_volume",
      [](std::string_view, std::string_view) { lavender_shift::ui::ApplyMasterVolume(); });
  if (window() && !resize_listener_added_) {
    window()->AddListener(&resize_listener_);
    resize_listener_added_ = true;
  }
  if (window() && !touch_pad_listener_added_) {
    auto& pad = lavender_shift::ui::TouchPad::Get();
    window()->AddInputListener(&pad, 0);
    touch_pad_listener_added_ = true;
    pad.SetChangedCallback([this] {
      if (window()) {
        window()->app_context().CallInUIThreadDeferred([this] {
          if (EnsureHostUi()) host_ui_->HudChanged();
        });
      }
    });
  }
  // The game starts outside the gameplay view (wide_view starts narrow).
  rex::cvar::SetFlagByName("fh1_hud_scale_suspended", "true");
  lavender_shift::wide_view::SetNarrowCallback([this](bool narrow) {
    if (window()) {
      window()->app_context().CallInUIThreadDeferred([this, narrow] { ApplyNarrowView(narrow); });
    }
  });
  rex::cvar::RegisterChangeCallback("lavender_hor_plus", [this](std::string_view, std::string_view) {
    if (window()) {
      window()->app_context().CallInUIThreadDeferred([this] { ApplyNarrowView(narrow_view_); });
    }
  });
  UpdateHorPlus();
  lavender_shift::cvar_cycle::Start();
  // F6 here, and Back+Start on a pad (the SDK's pad_chord_game_menu).
  rex::ui::RegisterBind("bind_game_menu", lavender_shift::config::kGameMenuKeys,
                        "Open the in-game settings menu", [this] { ToggleSettingsMenu(); });
  // The pause menu's SETTINGS tile (src/pause_menu_hooks.cpp) opens the same
  // menu; it runs on a guest thread, so post it to the UI thread.
  lavender_shift::pause_menu::SetSettingsHandler([this] {
    if (!window()) return;
    window()->app_context().CallInUIThreadDeferred([this] {
      if (!host_ui_ || !host_ui_->is_open()) ToggleSettingsMenu();
    });
  });
  rex::ui::RegisterBind("bind_photo", lavender_shift::config::kPhotoKeys,
                        "Save the current frame as a PNG photo", [this] {
    lavender_shift::ui::SavePhoto(
        runtime() && runtime()->graphics_system() ? runtime()->graphics_system()->presenter()
                                                  : nullptr,
        photos_dir_);
  });
  // LAVENDER_SHIFT_PHOTO_AT=<seconds>[,<seconds>...]: a photo, as the photo
  // key takes it, that many seconds after start. A check that needs no key
  // presses or screen-recording permission (a Mac driven over ssh).
  if (const char* times = std::getenv("LAVENDER_SHIFT_PHOTO_AT")) {
    std::vector<int> seconds;
    for (const char* at = times; *at;) {
      if (const int value = std::atoi(at); value > 0) seconds.push_back(value);
      at = std::strchr(at, ',');
      if (!at) break;
      ++at;
    }
    std::thread([this, seconds] {
      const auto start = std::chrono::steady_clock::now();
      for (const int at : seconds) {
        std::this_thread::sleep_until(start + std::chrono::seconds(at));
        if (!window()) return;
        window()->app_context().CallInUIThreadDeferred([this] {
          lavender_shift::ui::SavePhoto(runtime() && runtime()->graphics_system()
                                            ? runtime()->graphics_system()->presenter()
                                            : nullptr,
                                        photos_dir_);
        });
      }
    }).detach();
  }
  // A frame dump for tools/frame-replay.py (issue #5 captures), when
  // fh1_frame_dump_path names the file at startup.
  rex::ui::RegisterBind(
      "bind_frame_dump", "Shift+F8",
      "Record the next frame to fh1_frame_dump_path (for frame replays)", [] {
        const std::string path =
            rex::cvar::GetFlagByName("fh1_frame_dump_path");
        if (path.empty()) {
          REXLOG_WARN("Frame dump: set fh1_frame_dump_path and restart first");
          return;
        }
        // The recorder runs only at a draw resolution scale of 1.
        if (rex::cvar::GetFlagByName("draw_resolution_scale_x") != "1" ||
            rex::cvar::GetFlagByName("draw_resolution_scale_y") != "1") {
          REXLOG_WARN("Frame dump: set draw_resolution_scale_x and _y to 1 and restart first");
          return;
        }
        rex::cvar::SetFlagByName("fh1_frame_dump_frame", "-1");
        REXLOG_INFO("Frame dump: recording the next frame to {}", path);
      });
  rex::ui::RegisterBind("bind_fullscreen", lavender_shift::config::kFullscreenKeys,
                        "Toggle fullscreen (or capture 10s audio clip while session recording)",
                        [this] {
                          if (lavender_shift::diagnostics::session_recorder::IsRecording()) {
                            CaptureAudioBookmark();
                            return;
                          }
                          const bool fullscreen = !REXCVAR_GET(fullscreen);
                          rex::cvar::SetFlagByName("fullscreen", fullscreen ? "true" : "false");
                          if (host_config_ && host_config_->Load()) {
                            host_config_->Set("fullscreen", fullscreen ? "true" : "false");
                            host_config_->Save();
                          }
                        });
  rex::ui::RegisterBind("bind_hud", lavender_shift::config::kHudKeys, "Hide or show the game's HUD",
                        [] { lavender_shift::hud::Toggle(); });
  lavender_shift::cheats::InstallChangeLog();
  rex::ui::UnregisterBind("bind_achievements");
  rex::ui::RegisterBind("bind_achievements_menu", "Shift+F7", "Open the Achievements menu",
                        [this] { CreateAchievementsOverlay(); });
  if (!lavender_shift::config::kQuitKeys.empty()) {
    rex::ui::RegisterBind("bind_quit", lavender_shift::config::kQuitKeys, "Quit the game",
                          [this] { QuitFromMenu(); });
  }
  rex::ui::RegisterBind("bind_music_next", lavender_shift::config::kMusicNextKeys,
                        "Your music: next track", [] { lavender_shift::music::Next(); });
  rex::ui::RegisterBind("bind_music_previous", lavender_shift::config::kMusicPreviousKeys,
                        "Your music: previous track", [] { lavender_shift::music::Previous(); });
  lavender_shift::music::Install(user_root_, [this](std::function<void()> task) {
    if (window()) window()->app_context().CallInUIThreadDeferred(std::move(task));
  });
  // The Vulkan presenter picks its present mode from vsync when it creates
  // the swapchain, which a surface refresh does.
  // WINDOWS HDR on another MONITOR than the primary: through the window, then
  // the swapchain is made again so the presenter is offered scRGB.
  if (REXCVAR_GET(lavender_windows_hdr) && REXCVAR_GET(monitor) > 0 && window()) {
    TurnOnWindowsHdr(window()->GetNativeWindowHandle());
    RefreshSurface();
  }
  // WINDOWS HDR switched in the menu applies at once, the swapchain made again
  // for the display's new mode.
  rex::cvar::RegisterChangeCallback("lavender_windows_hdr",
                                    [this](std::string_view, std::string_view value) {
                                      if (!window()) return;
                                      const bool on = value == "true";
                                      window()->app_context().CallInUIThreadDeferred([this, on] {
                                        if (on) {
                                          TurnOnWindowsHdr(
                                              window() ? window()->GetNativeWindowHandle() : nullptr);
                                        } else {
                                          lavender_shift::platform::RestoreDisplayHdr();
                                        }
                                        RefreshSurface();
                                      });
                                    });
  rex::cvar::RegisterChangeCallback("vsync", [this](std::string_view, std::string_view) {
    if (window()) {
      window()->app_context().CallInUIThreadDeferred([this] { RefreshSurface(); });
    }
  });
  rex::cvar::RegisterChangeCallback("present_vsync_mode",
                                    [this](std::string_view, std::string_view) {
                                      if (window()) {
                                        window()->app_context().CallInUIThreadDeferred(
                                            [this] { RefreshSurface(); });
                                      }
                                    });
  if (REXCVAR_GET(lavender_save_backups)) {
    save_backups_ = std::make_unique<lavender_shift::SaveBackups>(
        user_root_, user_root_ / "backups" / "saves",
        size_t(std::max(1, REXCVAR_GET(lavender_save_backup_count))));
    // Each snapshot is a copy of the saves taken while they were still, so
    // sync publishes from it, never from files the title may be writing.
    if (save_sync_) {
      save_backups_->SetOnSnapshot(
          [sync = save_sync_.get()](const std::filesystem::path& copy) { sync->Export(copy); });
    }
    save_backups_->Start();
  }
  if (save_sync_) {
    save_sync_->Watch([this](const std::vector<lavender_shift::SaveSync::Remote>& news,
                             bool first_poll) {
      if (first_poll) {
        if (sync_startup_.folder_unavailable) {
          PostToast("SAVE SYNC", "THE SYNC FOLDER IS NOT REACHABLE",
                    "This session's progress stays on this device");
          return;
        }
        if (!sync_startup_.imported_from.empty()) {
          PostToast("SAVE SYNC", "LOADED THE SAVE FROM " + sync_startup_.imported_from,
                    "This device's previous save is in SAVE BACKUPS");
        }
      }
      for (const auto& remote : news) {
        if (remote.relation == lavender_shift::SaveSync::Relation::kDiverged) {
          PostToast("SAVE SYNC", "YOUR SAVE ALSO CHANGED ON " + remote.device_name,
                    "Choose which to keep: SETTINGS > PROFILE > SAVE SYNC");
        } else {
          PostToast("SAVE SYNC", "A NEWER SAVE FROM " + remote.device_name + " IS WAITING",
                    "It loads when the game next starts");
        }
      }
    });
  }
  if (REXCVAR_GET(lavender_host_xam_dialogs)) {
    xam_dialogs_ = lavender_shift::ui::CreateXamDialogs(
        [this]() -> lavender_shift::hostui::HostUi* {
          return EnsureHostUi() ? host_ui_.get() : nullptr;
        },
        [this]() -> std::unique_ptr<lavender_shift::hostui::MenuScreen> {
          return CreateAchievementsMenu();
        });
    rex::kernel::xam::SetXamUiProvider(xam_dialogs_.get());
    // LAVENDER_SHIFT_XAM_DIALOG_SELF_TEST=<seconds>: a message box, then a
    // keyboard, as the game would open them; the answers go to the log.
    if (const char* delay = std::getenv("LAVENDER_SHIFT_XAM_DIALOG_SELF_TEST")) {
      const int seconds = std::max(1, std::atoi(delay));
      std::thread([this, seconds] {
        std::this_thread::sleep_for(std::chrono::seconds(seconds));
        if (!window()) return;
        window()->app_context().CallInUIThreadDeferred([this] {
          xam_dialogs_->ShowMessageBox(
              "Self test", "A message box drawn by the host UI.", {"First", "Second"}, 0,
              [this](uint32_t button) {
                lavender_shift::diagnostics::RecordEvent(
                    "xam.dialog.self_test", {{"kind", "message_box"},
                                             {"button", std::to_string(int32_t(button))}});
                xam_dialogs_->ShowKeyboard(
                    "Self test", "Type a name", "LAV", 15,
                    [](bool accepted, std::string text) {
                      lavender_shift::diagnostics::RecordEvent(
                          "xam.dialog.self_test", {{"kind", "keyboard"},
                                                   {"accepted", accepted ? "1" : "0"},
                                                   {"text", text}});
                    });
              });
        });
      }).detach();
    }
  }
  // LAVENDER_SHIFT_SETTINGS_SELF_TEST=<seconds>: open the settings menu, as
  // F6 would, for scripted screenshots of its pages.
  if (const char* delay = std::getenv("LAVENDER_SHIFT_SETTINGS_SELF_TEST")) {
    const int seconds = std::max(1, std::atoi(delay));
    std::thread([this, seconds] {
      std::this_thread::sleep_for(std::chrono::seconds(seconds));
      if (!window()) return;
      window()->app_context().CallInUIThreadDeferred([this] {
        if (!host_ui_ || !host_ui_->is_open()) ToggleSettingsMenu();
      });
    }).detach();
  }
  lavender_shift::mod::SetHudChangedCallback([this] {
    if (!window()) return;
    window()->app_context().CallInUIThreadDeferred([this] {
      if (host_ui_) host_ui_->HudChanged();
    });
  });
  lavender_shift::mod::NotifyCreateDialogs();
  // The runtime's components may have replaced the crash filter by now.
  lavender_shift::diagnostics::RefreshCrashReporter();
}

void LavenderShiftApp::OnPreLaunchModule() {
  lavender_shift::diagnostics::RefreshCrashReporter();
  lavender_shift::diagnostics::RecordEvent("guest.launch.begin");
  if (!user_root_.empty()) {
    achievement_ui_state_ = std::make_unique<lavender_shift::ui::AchievementUiState>(
        user_root_ / "achievements" / "lavender-shift-ui.toml");
    lavender_shift::achievements::SetWanted(achievement_ui_state_->tracked().has_value());
  }
  if (runtime() && runtime()->kernel_state()) {
    achievement_listener_ = achievements().RegisterNotificationCallback(
        [this](const rex::system::AchievementEvent& event) {
          if (!window()) return;
          const auto info = event.achievement;
          window()->app_context().CallInUIThreadDeferred([this, info] {
            if (!EnsureHostUi() || !achievement_ui_state_) return;
            EnsureAchievementUi();
            lavender_shift::ui::ShowAchievementUnlock(*host_ui_, achievements(),
                                                      achievement_icons_.get(),
                                                      *achievement_ui_state_, info);
          });
        });
  }
  lavender_shift::achievements::SetChangedCallback(
      [this](lavender_shift::achievements::ProgressSource source, uint32_t previous,
             uint32_t current) {
        if (!window()) return;
        window()->app_context().CallInUIThreadDeferred([this, source, previous, current] {
          if (!EnsureHostUi() || !achievement_ui_state_) return;
          EnsureAchievementUi();
          lavender_shift::ui::ShowAchievementProgress(*host_ui_, achievements(),
                                                      achievement_icons_.get(),
                                                      *achievement_ui_state_, source, previous,
                                                      current);
        });
      });
  lavender_shift::achievements::SetFreeRoamCallback([this](bool) {
    if (!window()) return;
    window()->app_context().CallInUIThreadDeferred([this] {
      if (host_ui_) host_ui_->HudChanged();
    });
  });
}

void LavenderShiftApp::OnPostLaunchModule(rex::system::XThread* thread) {
  lavender_shift::mod::NotifyModuleLaunched();
  const std::string thread_id = thread ? std::to_string(thread->thread_id()) : "none";
  lavender_shift::diagnostics::RecordEvent("guest.thread.prepared", {{"thread_id", thread_id}});
  if (REXCVAR_GET(lavender_precompile_aot_shaders)) {
    auto* graphics = runtime() ? runtime()->graphics_system() : nullptr;
    aot_precompile_thread_ = std::thread([this, graphics] {
      const auto started = std::chrono::steady_clock::now();
      const uint64_t pipelines = graphics ? graphics->WaitForShaderStoragePrewarm() : 0;
      const auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                  std::chrono::steady_clock::now() - started)
                                  .count();
      REXLOG_INFO("AOT shader precompilation finished: {} pipelines in {} ms", pipelines,
                  elapsed_ms);
      lavender_shift::diagnostics::RecordEvent(
          "fh2.aot_precompile.complete",
          {{"pipelines", std::to_string(pipelines)}, {"elapsed_ms", std::to_string(elapsed_ms)}});
      app_context().CallInUIThreadDeferred([this] {
        if (window()) {
          if (OnWindowCloseRequested()) window()->RequestClose();
        } else {
          OnWindowCloseRequested();
          app_context().QuitFromUIThread();
        }
      });
    });
    return;
  }
}

void LavenderShiftApp::OnGuestThreadExit(rex::system::XThread* thread) {
  const std::string thread_id = thread ? std::to_string(thread->thread_id()) : "none";
  lavender_shift::diagnostics::RecordEvent("guest.thread.exit", {{"thread_id", thread_id}});
}

bool LavenderShiftApp::OnWindowCloseRequested() {
  lavender_shift::ui::WaitForBugReportCapture();
  lavender_shift::mod::SetHudChangedCallback(nullptr);
  lavender_shift::mod::NotifyShutdown();
  lavender_shift::diagnostics::FlushCpuProfilerOnShutdown();
  lavender_shift::diagnostics::session_recorder::UninstallSessionRecorder();
  lavender_shift::guest_native::FinalizeAudioDumpWav();
  lavender_shift::native_audio::forzatech_audio_bridge::Uninstall();
  lavender_shift::native_renderer::forzatech_bridge::Uninstall(
      runtime() ? runtime()->graphics_system() : nullptr);
  lavender_shift::native_renderer::UninstallShaderCapture(
      runtime() ? runtime()->graphics_system() : nullptr);
  save_backups_.reset();
  ExportSaveSync();
  lavender_shift::platform::RestoreDisplayHdr();
  RecordShutdownOnce();
#if REX_PLATFORM_WIN32
  // Avoid DLL detach deadlock in shift_forzatech_render.dll worker threads after
  // all host state, saves, and logs are flushed.
  if (lavender_shift::native_renderer::forzatech_bridge::IsDllLoaded()) {
    if (runtime() && runtime()->kernel_state()) {
      runtime()->kernel_state()->TerminateTitle();
    }
    if (runtime() && rex::ppc::ProbeActive()) {
      auto path = runtime()->user_data_root() / "logs" / "probe.json";
      if (rex::ppc::ProbeDump(path)) {
        REXLOG_INFO("Probe data written to {}", path.string());
      }
    }
    REXLOG_INFO("Title terminated; hard-exiting process.");
    rex::perf::FlushCsv();
    rex::FlushLogging();
    TerminateProcess(GetCurrentProcess(), 0);
  }
#endif
  return true;
}

void LavenderShiftApp::ExportSaveSync() {
  if (!save_sync_) return;
  save_sync_->StopWatching();
  save_sync_->Export(user_root_);
  save_sync_.reset();
}

void LavenderShiftApp::RecordShutdownOnce() {
  if (!shutdown_recorded_.exchange(true, std::memory_order_acq_rel)) {
    lavender_shift::diagnostics::RecordEvent("process.shutdown");
#if !defined(__ANDROID__)
    static constexpr auto exit_now = [] {
#if REX_PLATFORM_WIN32
      TerminateProcess(GetCurrentProcess(), 0);
#endif
      std::_Exit(0);
    };
    std::thread([] {
      std::this_thread::sleep_for(std::chrono::seconds(4));
      std::thread([] {
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
        exit_now();
      }).detach();
      lavender_shift::diagnostics::RecordEvent("process.shutdown.stalled");
      REXLOG_WARN("Shutdown stalled after the close; exiting.");
      rex::FlushLogging();
      exit_now();
    }).detach();
#endif
  }
}

void LavenderShiftApp::OnShutdown() {
  if (aot_precompile_thread_.joinable()) {
    aot_precompile_thread_.join();
  }
  rex::ui::UnregisterBind("bind_toggle_renderer");
  rex::ui::UnregisterBind("bind_bug_report_pair");
  rex::ui::UnregisterBind("bind_bug_report_deep");
  rex::ui::UnregisterBind("bind_cpu_profiler");
  rex::ui::UnregisterBind("bind_cpu_profiler_dump");
  lavender_shift::diagnostics::FlushCpuProfilerOnShutdown();
  lavender_shift::diagnostics::session_recorder::UninstallSessionRecorder();
  cpu_profiler_overlay_.reset();
  session_overlay_.reset();
  lavender_shift::ui::UninstallDebugHudPanel();
  lavender_shift::ui::WaitForBugReportCapture();
  lavender_shift::fh2_render_test::Stop();
  lavender_shift::native_renderer::UninstallShaderCapture(
      runtime() ? runtime()->graphics_system() : nullptr);
  lavender_shift::native_renderer::UninstallGuestOutputRenderer(
      runtime() ? runtime()->graphics_system() : nullptr);
  lavender_shift::guest_native::FinalizeAudioDumpWav();
  lavender_shift::native_audio::forzatech_audio_bridge::Uninstall();
  lavender_shift::native_renderer::forzatech_bridge::Uninstall(
      runtime() ? runtime()->graphics_system() : nullptr);
  rex::ui::UnregisterBind("bind_frame_inspector");
  frame_inspector_.reset();
  lavender_shift::guest_native::RecordSummary();
  rex::ui::UnregisterBind("bind_game_menu");
  lavender_shift::pause_menu::SetSettingsHandler(nullptr);
  lavender_shift::cvar_cycle::Stop();
  lavender_shift::frame_rate::Uninstall();
  rex::ui::UnregisterBind("bind_hud");
  rex::ui::UnregisterBind("bind_achievements_menu");
  lavender_shift::achievements::SetChangedCallback(nullptr);
  lavender_shift::achievements::SetFreeRoamCallback(nullptr);
  if (achievement_listener_ && runtime() && runtime()->kernel_state()) {
    achievements().UnregisterCallback(achievement_listener_);
    achievement_listener_ = 0;
  }
  rex::ui::UnregisterBind("bind_photo");
  rex::ui::UnregisterBind("bind_music_next");
  rex::ui::UnregisterBind("bind_music_previous");
  lavender_shift::music::Shutdown();
  rex::ui::UnregisterBind("bind_fullscreen");
  if (!lavender_shift::config::kQuitKeys.empty()) rex::ui::UnregisterBind("bind_quit");
  lavender_shift::movies::Uninstall();
  lavender_shift::oracle_trace::Shutdown();
  lavender_shift::wide_view::SetNarrowCallback(nullptr);
  rex::cvar::UnregisterChangeCallbacks("lavender_hor_plus");
  rex::cvar::UnregisterChangeCallbacks("lavender_master_volume");
  if (resize_listener_added_ && window()) {
    window()->RemoveListener(&resize_listener_);
    resize_listener_added_ = false;
  }
  rex::cvar::UnregisterChangeCallbacks("vsync");
  rex::cvar::UnregisterChangeCallbacks("present_vsync_mode");
  rex::cvar::UnregisterChangeCallbacks("lavender_windows_hdr");
  if (auto* input = rex::input::InputSystem::Live()) {
    input->SetFeedbackDriving(false);
  }
  if (touch_pad_listener_added_) {
    auto& pad = lavender_shift::ui::TouchPad::Get();
    pad.SetChangedCallback(nullptr);
    if (window()) window()->RemoveInputListener(&pad);
    touch_pad_listener_added_ = false;
  }
  // Before the presenter and drawer it uses are torn down.
  rex::kernel::xam::SetXamUiProvider(nullptr);
  xam_dialogs_.reset();
  achievement_icons_.reset();
  host_ui_.reset();
  // Takes the exit backup when the saves changed since the last one.
  save_backups_.reset();
  ExportSaveSync();
  lavender_shift::platform::RestoreDisplayHdr();
  RecordShutdownOnce();
}

void LavenderShiftApp::PostToast(std::string heading, std::string title, std::string detail) {
  if (!window()) return;
  window()->app_context().CallInUIThreadDeferred(
      [this, heading = std::move(heading), title = std::move(title),
       detail = std::move(detail)]() mutable {
        if (EnsureHostUi()) {
          host_ui_->ShowToast(std::move(heading), std::move(title), std::move(detail), nullptr);
        }
      });
}

void LavenderShiftApp::ToggleNativeRenderer() {
  const bool to_native = rex::cvar::GetFlagByName("lavender_native_renderer") != "native";
  const char* next = to_native ? "native" : "xenos";
  rex::cvar::SetFlagByName("lavender_native_renderer", next);
  PostToast("3D RENDERER", to_native ? "SHIFT ENGINE NATIVE (VULKAN 1.3)" : "XENOS PM4 EXECUTOR",
            to_native ? "Native ForzaTech 3D + Native HUD (Stage 4)" : "Retail Xbox 360 Xenos");
}

void LavenderShiftApp::CaptureDualBugReport() {
  auto* graphics = runtime() ? runtime()->graphics_system() : nullptr;
  auto* presenter = graphics ? graphics->presenter() : nullptr;
  lavender_shift::ui::SaveBugReportPair(
      presenter, [this](std::string heading, std::string title, std::string detail) {
        PostToast(std::move(heading), std::move(title), std::move(detail));
      });
}

void LavenderShiftApp::CaptureDeepBookmark() {
  auto* graphics = runtime() ? runtime()->graphics_system() : nullptr;
  auto* presenter = graphics ? graphics->presenter() : nullptr;
  lavender_shift::ui::CaptureSessionBookmark(
      presenter, lavender_shift::ui::BookmarkCaptureKind::kDeep,
      [this](std::string heading, std::string title, std::string detail) {
        PostToast(std::move(heading), std::move(title), std::move(detail));
      });
}

void LavenderShiftApp::CaptureAudioBookmark() {
  auto* graphics = runtime() ? runtime()->graphics_system() : nullptr;
  auto* presenter = graphics ? graphics->presenter() : nullptr;
  lavender_shift::ui::CaptureSessionBookmark(
      presenter, lavender_shift::ui::BookmarkCaptureKind::kAudioOnly,
      [this](std::string heading, std::string title, std::string detail) {
        PostToast(std::move(heading), std::move(title), std::move(detail));
      });
}

void LavenderShiftApp::ToggleFrameInspector() {
#if !defined(__ANDROID__)
  if (frame_inspector_ && frame_inspector_->is_open()) {
    frame_inspector_.reset();
    return;
  }
  auto* graphics = runtime() ? runtime()->graphics_system() : nullptr;
  if (!graphics || !imgui_drawer() || !immediate_drawer()) return;
  frame_inspector_ = std::make_unique<lavender_shift::ui::FrameInspector>(
      *imgui_drawer(), *immediate_drawer(), *graphics, REXCVAR_GET(fh1_frame_inspector_replay));
#endif
}

// A frame replay (fh1_frame_replay), AOT shader precompile, or the replay
// workspace drives the GPU on its own; the title stays suspended.
bool LavenderShiftApp::ShouldStartModuleThread() {
  if (REXCVAR_GET(lavender_precompile_aot_shaders)) return false;
#if !defined(__ANDROID__)
  if (REXCVAR_GET(fh1_frame_inspector_replay)) return false;
#endif
  return rex::cvar::GetFlagByName("fh1_frame_replay").empty();
}

void LavenderShiftApp::RefreshSurface() {
  auto* graphics = runtime() ? runtime()->graphics_system() : nullptr;
  if (graphics && graphics->presenter()) {
    graphics->presenter()->OnSurfaceResizeFromUIThread();
  }
}

bool LavenderShiftApp::EnsureHostUi() {
  if (host_ui_) {
    return true;
  }
  auto* graphics = runtime() ? runtime()->graphics_system() : nullptr;
  rex::ui::Presenter* presenter = graphics ? graphics->presenter() : nullptr;
  if (!presenter || !immediate_drawer() || !window()) {
    REXLOG_WARN("Host UI: presentation is not ready");
    return false;
  }
  host_ui_ = std::make_unique<lavender_shift::hostui::HostUi>(
      *this, *presenter, *immediate_drawer(), *window(),
      static_cast<rex::input::InputSystem*>(runtime()->input_system()), game_data_root());
  host_ui_->SetOverlaySource([this] {
    std::vector<lavender_shift::hostui::HostUi::OverlayDisc> discs;
    auto& pad = lavender_shift::ui::TouchPad::Get();
    const bool ui_open = host_ui_ && host_ui_->is_open();
    pad.SetSuspended(ui_open);
    if (!window() || !pad.Visible() || ui_open) {
      return discs;
    }
    for (const auto& shape : pad.Shapes(float(window()->GetActualPhysicalWidth()),
                                        float(window()->GetActualPhysicalHeight()))) {
      discs.push_back({shape.x, shape.y, shape.radius, shape.stick ? "" : shape.label,
                       shape.pressed && !shape.stick});
      if (shape.stick) {
        discs.push_back(
            {shape.stick_x, shape.stick_y, shape.radius * 0.45f, "", shape.pressed});
      }
    }
    return discs;
  });
  host_ui_->SetHudSource([] {
    std::vector<lavender_shift::hostui::HostUi::HudText> lines;
    for (const auto& l : lavender_shift::mod::HudLabels()) {
      lines.push_back({l.text, l.x, l.y, l.size});
    }
    return lines;
  });
  host_ui_->SetTrackSource([this] {
    if (!achievement_ui_state_ || !runtime() || !runtime()->kernel_state()) {
      return lavender_shift::hostui::HostUi::TrackChip{};
    }
    EnsureAchievementUi();
    return lavender_shift::ui::BuildTrackedAchievementChip(
        achievements(), achievement_icons_.get(), *achievement_ui_state_);
  });
  return true;
}

void LavenderShiftApp::EnsureAchievementUi() {
  if (!achievement_ui_state_ && !user_root_.empty()) {
    achievement_ui_state_ = std::make_unique<lavender_shift::ui::AchievementUiState>(
        user_root_ / "achievements" / "lavender-shift-ui.toml");
  }
  if (!achievement_icons_ && immediate_drawer() && !user_root_.empty()) {
    achievement_icons_ = std::make_unique<lavender_shift::ui::AchievementIcons>(
        *immediate_drawer(), user_root_ / "0000000000000000" / "4D530AA4" / "00000002");
  }
}

std::unique_ptr<lavender_shift::hostui::MenuScreen> LavenderShiftApp::CreateAchievementsMenu() {
  if (!runtime() || !runtime()->kernel_state()) return nullptr;
  EnsureAchievementUi();
  if (!achievement_ui_state_) return nullptr;
  return lavender_shift::ui::CreateAchievementsScreen(achievements(), achievement_icons_.get(),
                                                      *achievement_ui_state_);
}

std::unique_ptr<rex::ui::ImGuiDialog> LavenderShiftApp::CreateAchievementsOverlay() {
  if (host_ui_ && host_ui_->is_open()) {
    host_ui_->Close();
    return nullptr;
  }
  if (!EnsureHostUi()) return nullptr;
  if (auto screen = CreateAchievementsMenu()) {
    host_ui_->Open(std::move(screen));
  }
  return nullptr;
}

void LavenderShiftApp::ToggleSettingsMenu() {
  if (host_ui_ && host_ui_->is_open()) {
    host_ui_->Close();
    return;
  }
  if (!EnsureHostUi() || !host_config_) {
    return;
  }
  lavender_shift::ui::SettingsServices services;
#if defined(__ANDROID__)
  services.return_to_launcher = [this] { ReturnToLauncherFromMenu(); };
#endif
  services.quit = [this] { QuitFromMenu(); };
  services.save_photo = [this] {
    lavender_shift::ui::SavePhoto(
        runtime() && runtime()->graphics_system() ? runtime()->graphics_system()->presenter()
                                                  : nullptr,
        photos_dir_);
  };
  services.save_backups = save_backups_.get();
  services.save_sync = save_sync_.get();
  if (!user_root_.empty()) services.luts_dir = user_root_ / "luts";
  if (!user_root_.empty()) services.texture_dumps_dir = user_root_ / "texture-dumps";
  services.draw_resolution_scale = [this]() -> uint32_t {
    auto* graphics = runtime() ? runtime()->graphics_system() : nullptr;
    return graphics ? graphics->draw_resolution_scale() : 0;
  };
  services.output_size = [this]() -> std::optional<std::pair<uint32_t, uint32_t>> {
    const uint32_t width = window() ? window()->GetActualPhysicalWidth() : 0;
    const uint32_t height = window() ? window()->GetActualPhysicalHeight() : 0;
    if (!width || !height) {
      return std::nullopt;
    }
    if (rex::cvar::GetFlagByName("present_letterbox") != "true") {
      return std::pair{width, height};
    }
    return uint64_t(width) * 9 > uint64_t(height) * 16 ? std::pair{height * 16 / 9, height}
                                                       : std::pair{width, width * 9 / 16};
  };
  services.upscalers = [this]() -> std::vector<rex::ui::UpscalerInfo> {
    auto* graphics = runtime() ? runtime()->graphics_system() : nullptr;
    auto* presenter = graphics ? graphics->presenter() : nullptr;
    return presenter ? presenter->GetUpscalers() : rex::ui::GetSpatialUpscalerInfos();
  };
  services.enumerate_displays = [this]() -> std::vector<rex::ui::Window::DisplayMonitorInfo> {
    return window() ? window()->EnumerateDisplays()
                    : std::vector<rex::ui::Window::DisplayMonitorInfo>{};
  };
  services.current_display = [this]() -> rex::ui::Window::DisplayMonitorInfo {
    return window() ? window()->GetCurrentDisplayInfo() : rex::ui::Window::DisplayMonitorInfo{};
  };
  services.supported_present_modes = [this]() -> uint32_t {
    auto* graphics = runtime() ? runtime()->graphics_system() : nullptr;
    auto* presenter = graphics ? graphics->presenter() : nullptr;
    return presenter ? presenter->GetSupportedPresentModeMask()
                     : uint32_t(rex::ui::Presenter::kPresentModeFifo);
  };
  services.frame_generators = [this]() -> std::vector<rex::ui::UpscalerInfo> {
    auto* graphics = runtime() ? runtime()->graphics_system() : nullptr;
    auto* presenter = graphics ? graphics->presenter() : nullptr;
    return presenter ? presenter->GetFrameGenerators() : std::vector<rex::ui::UpscalerInfo>{};
  };
  services.recommended_preset = [this]() -> lavender_shift::platform::HardwarePreset {
    auto* graphics = runtime() ? runtime()->graphics_system() : nullptr;
    auto* provider = graphics ? graphics->provider() : nullptr;
    return lavender_shift::platform::RecommendHardwarePreset(
        lavender_shift::platform::ProbeActiveGpu(provider));
  };
  services.achievements = [this] { return CreateAchievementsMenu(); };
  host_ui_->Open(lavender_shift::ui::CreateSettingsMenu(*host_ui_, *host_config_, services));
}

void LavenderShiftApp::ReturnToLauncherFromMenu() {
  app_context().CallInUIThread([this] {
#if defined(__ANDROID__)
    OnWindowCloseRequested();
    rex::FlushLogging();
    if (!rex::ui::vulkan::CallAndroidActivityMethod("returnToLauncher") && window()) {
      window()->RequestClose();
    }
#else
    if (window() && OnWindowCloseRequested()) window()->RequestClose();
#endif
  });
}

void LavenderShiftApp::QuitFromMenu() {
  // A programmatic close skips the close-request handling; run it first, as
  // the close button does.
  app_context().CallInUIThread([this] {
#if defined(__ANDROID__)
    OnWindowCloseRequested();
    rex::FlushLogging();
    if (!rex::ui::vulkan::CallAndroidActivityMethod("exitApp") && window()) {
      window()->RequestClose();
    }
#else
    if (window() && OnWindowCloseRequested()) window()->RequestClose();
#endif
  });
}

void LavenderShiftApp::UpdateHorPlus() {
  float scale = 1.0f;
  if (REXCVAR_GET(lavender_hor_plus) && window()) {
    const uint32_t width = window()->GetActualPhysicalWidth();
    const uint32_t height = window()->GetActualPhysicalHeight();
    if (width && height) {
      scale = std::max(1.0f, (float(width) / float(height)) / (16.0f / 9.0f));
    }
  }
  lavender_shift::wide_view::SetAspectScale(scale);
  // The HUD keeps 16:9 proportions in the stretched image (the SDK squeezes
  // draws into the front buffer's 2_10_10_10 view).
  rex::cvar::SetFlagByName("fh1_hud_squeeze", narrow_view_ ? "1.0" : std::to_string(scale));
}

void LavenderShiftApp::ApplyNarrowView(bool narrow) {
  narrow_view_ = narrow;
  // HUD SCALE and SAFE ZONE move the gameplay HUD only; the game's own
  // screens keep their layout, as in Pinyon Shift's map view.
  rex::cvar::SetFlagByName("fh1_hud_scale_suspended", narrow ? "true" : "false");
  // The gameplay view is stretched over the window; the game's own 16:9
  // screens (menus, loading, the map) are letterboxed. Without WIDER VIEW the
  // ASPECT RATIO setting owns the letterbox.
  if (REXCVAR_GET(lavender_hor_plus)) {
    rex::cvar::SetFlagByName("present_letterbox", narrow ? "true" : "false");
  }
  UpdateHorPlus();
}

// Probes the active Vulkan GPU and applies recommended Native ForzaTech Stage 4
// defaults (desktop Ultra/High/Handheld or Android 8 Elite/High 1080p native / Balanced 720p)
// for any setting not already set on the command line or saved in lavender_shift.toml.
void LavenderShiftApp::ApplyFirstRunDefaults() {
  auto* graphics = runtime() ? runtime()->graphics_system() : nullptr;
  auto* provider = graphics ? graphics->provider() : nullptr;
  const auto gpu = lavender_shift::platform::ProbeActiveGpu(provider);
  const auto preset = lavender_shift::platform::RecommendHardwarePreset(gpu);
  size_t applied = 0;
  if (host_config_ && !lavender_shift::fh2_render_test::Enabled()) {
    applied = lavender_shift::platform::ApplyRecommendedDefaultsIfUnset(preset, *host_config_,
                                                                        config_created_);
    if (applied > 0 && graphics && graphics->presenter()) {
      graphics->presenter()->RefreshGuestOutputPaintConfigFromUIThread();
    }
  }
  REXLOG_INFO("HardwareProfile: probed GPU '{}' (discrete={}, android={}, vram={} MB) -> tier '{}'",
              gpu.device_name.empty() ? "unknown" : gpu.device_name, gpu.is_discrete,
              gpu.is_android, gpu.vram_bytes >> 20, preset.tier_id);
  lavender_shift::diagnostics::RecordEvent(
      "hardware.profile.detected",
      {{"gpu", gpu.device_name},
       {"tier", preset.tier_id},
       {"vram_mb", std::to_string(gpu.vram_bytes / (1024ull * 1024ull))},
       {"applied_defaults", std::to_string(applied)}});
}
