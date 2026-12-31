#include "ui/settings_menu.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include <fmt/format.h>
#include <rex/audio/downmix.h>
#include <rex/cvar.h>
#include <rex/filesystem.h>
#include <rex/logging.h>
#include <rex/input/dualsense.h>
#include <rex/input/pad_remap.h>
#include <rex/input/sdl/joystick_mapping.h>
#include <rex/input/sdl/sdl_input_driver.h>
#include <rex/input/sdl/wheel.h>
#include <rex/ui/keybinds.h>
#include <rex/ui/presenter.h>
#include <rex/ui/vulkan/presenter.h>

#include "cheats.h"
#include "cheats_locations.h"
#include "cheats_travel.h"
#include "config/default_keys.h"
#include "manual_save.h"
#include "mods/mods.h"
#include "native_renderer/forzatech_bridge/forzatech_bridge.h"
#include "native_renderer/forzatech_bridge/nextgen_graphics_policy.h"
#include "save_backups.h"
#include "save_sync.h"
#include "ui/music.h"
#include "diagnostics.h"
#include "frame_rate.h"
#include "trainer.h"

REXCVAR_DEFINE_INT32(lavender_master_volume, 100, "Audio",
                     "Master volume, 0 to 100, applied to the output mix")
    .range(0, 100);

namespace lavender_shift::ui {
namespace {

using hostui::MenuRow;
using hostui::MenuScreen;

// One choice of a setting: the label shown and the TOML literal each
// setting takes (several for choices such as the resolution scale, which
// sets both axes).
struct Choice {
  std::string label;
  std::vector<std::pair<std::string, std::string>> values;
};

std::string Unquote(std::string_view literal) {
  if (literal.size() >= 2 && literal.front() == '"' && literal.back() == '"') {
    literal = literal.substr(1, literal.size() - 2);
  }
  return std::string(literal);
}

// Whole-string number, so "-0.5" and "-0.500000" compare equal.
std::optional<double> Number(std::string_view text) {
  const std::string copy(text);
  char* end = nullptr;
  const double value = std::strtod(copy.c_str(), &end);
  if (copy.empty() || end != copy.c_str() + copy.size()) {
    return std::nullopt;
  }
  return value;
}

bool SameValue(std::string_view a, std::string_view b) {
  const auto number_a = Number(a);
  const auto number_b = Number(b);
  if (number_a && number_b) {
    return *number_a == *number_b;
  }
  return a.size() == b.size() &&
         std::equal(a.begin(), a.end(), b.begin(), [](char x, char y) {
           return std::tolower(static_cast<unsigned char>(x)) ==
                  std::tolower(static_cast<unsigned char>(y));
         });
}

std::string Upper(std::string text) {
  std::transform(text.begin(), text.end(), text.begin(),
                 [](unsigned char c) { return char(std::toupper(c)); });
  return text;
}

bool IsTemporalEffect(std::string_view effect) {
  return SameValue(effect, "fsr2") || SameValue(effect, "fsr3") || SameValue(effect, "fsr4") ||
         SameValue(effect, "dlss") || SameValue(effect, "xess") || SameValue(effect, "taa") ||
         SameValue(effect, "sgsr2");
}

std::string TemporalUpscalerLabel(std::string_view id) {
  return SameValue(id, "fsr2")    ? "FSR 2"
         : SameValue(id, "fsr3")  ? "FSR 3"
         : SameValue(id, "fsr4")  ? "FSR 4"
         : SameValue(id, "dlss")  ? "DLSS"
         : SameValue(id, "xess")  ? "XESS"
         : SameValue(id, "taa")   ? "NATIVE TAA"
         : SameValue(id, "sgsr2") ? "QUALCOMM SGSR 2"
                                  : Upper(std::string(id));
}

std::string FrameGeneratorLabel(std::string_view id) {
  return SameValue(id, "fsr3")   ? "FSR 3"
         : SameValue(id, "dlss") ? "DLSS"
         : SameValue(id, "mvfg") ? "MVFG (GPU)"
         : SameValue(id, "lsfg") ? "LOSSLESS SCALING (LSFG)"
                                 : Upper(std::string(id));
}

// Screens of one opening of the menu. The root screen's rows own the pages,
// so each function here may capture `this` through shared_from_this.
class SettingsPages : public std::enable_shared_from_this<SettingsPages> {
 public:
  SettingsPages(hostui::HostUi& host_ui, config::HostConfig& config, SettingsServices services)
      : host_ui_(host_ui), config_(config), services_(std::move(services)) {}

  std::unique_ptr<MenuScreen> Root();

 private:
  static std::string Live(const std::string& name) { return rex::cvar::GetFlagByName(name); }
  // The value in the settings file, or the running one.
  std::string Saved(const std::string& name) const {
    return config_.Get(name).value_or(Live(name));
  }

  // A setting the SDK applies only at the next start.
  static bool NextStart(const std::string& name) {
    const auto* flag = rex::cvar::GetFlagInfo(name);
    return flag && flag->lifecycle == rex::cvar::Lifecycle::kRequiresRestart;
  }
  // The running values, but the saved one for a setting that waits for the
  // next start, so a choice made this session still shows as chosen.
  int Find(const std::vector<Choice>& choices) const {
    for (size_t i = 0; i < choices.size(); ++i) {
      bool all = true;
      for (const auto& [name, literal] : choices[i].values) {
        const std::string value = NextStart(name) ? Unquote(Saved(name)) : Live(name);
        all = all && SameValue(value, Unquote(literal));
      }
      if (all) {
        return int(i);
      }
    }
    return -1;
  }

  // restart: the values take effect at the next start (the row says so).
  MenuRow Setting(std::string label, std::vector<Choice> choices, bool restart = false);
  MenuRow Toggle(std::string label, std::string name, bool inverted = false);
  int FindSaved(const std::vector<Choice>& choices) const {
    for (size_t i = 0; i < choices.size(); ++i) {
      bool all = true;
      for (const auto& [name, literal] : choices[i].values) {
        all = all && SameValue(Unquote(Saved(name)), Unquote(literal));
      }
      if (all) {
        return int(i);
      }
    }
    return -1;
  }
  MenuRow Page(std::string label, std::unique_ptr<MenuScreen> (SettingsPages::*page)());
  std::string ResolutionLine() const;
  bool FrameGeneratorAvailable(std::string_view id) const {
    if (!services_.frame_generators) return false;
    for (const rex::ui::UpscalerInfo& info : services_.frame_generators()) {
      if (SameValue(info.id, id)) return info.available;
    }
    return false;
  }
  bool TemporalUpscalerAvailable(std::string_view id) const {
    if (!services_.upscalers) return false;
    for (const rex::ui::UpscalerInfo& info : services_.upscalers()) {
      if (SameValue(info.id, id)) return info.available;
    }
    return false;
  }
  void Save();

  std::unique_ptr<MenuScreen> Display();
  std::unique_ptr<MenuScreen> Upscaling();
  std::unique_ptr<MenuScreen> Hud();
  std::unique_ptr<MenuScreen> Camera();
  std::unique_ptr<MenuScreen> HdrCalibration();
  std::unique_ptr<MenuScreen> Graphics();
  std::unique_ptr<MenuScreen> NativeGraphics();
  std::unique_ptr<MenuScreen> Audio();
  std::unique_ptr<MenuScreen> Gameplay();
  std::unique_ptr<MenuScreen> Debug();
  std::unique_ptr<MenuScreen> Mods();
  std::unique_ptr<MenuScreen> Cheats();
  std::unique_ptr<MenuScreen> CheatDestinations(bool barn_finds);
  std::unique_ptr<MenuScreen> Controls();
  std::unique_ptr<MenuScreen> ControllerButtons();
  std::unique_ptr<MenuScreen> MapController();
  std::unique_ptr<MenuScreen> MapControllerOptions(rex::input::sdl::JoystickInfo joystick);
  std::unique_ptr<MenuScreen> MapControllerSteps(rex::input::sdl::JoystickInfo joystick);
  std::unique_ptr<MenuScreen> Wheel();
  std::unique_ptr<MenuScreen> HeadTracking();
  std::unique_ptr<MenuScreen> DualSense();
  std::unique_ptr<MenuScreen> Profile();
  std::unique_ptr<MenuScreen> Gamertag();
  std::unique_ptr<MenuScreen> Backups();
  std::unique_ptr<MenuScreen> ConfirmRestore(std::string slot);
  std::unique_ptr<MenuScreen> Sync();
  std::unique_ptr<MenuScreen> ConfirmSync(SaveSync::Remote remote);
  static constexpr size_t kMaxGamertag = 15;

  hostui::HostUi& host_ui_;
  config::HostConfig& config_;
  SettingsServices services_;
  hostui::LivePreviewMode live_preview_mode_ = hostui::LivePreviewMode::kSideBySide;
};

// The row shows the choice that matches the running values (CUSTOM when
// none does) and applies the next one at once: every value is set live and
// saved. A live row may carry settings that need a restart (GRAPHICS PRESET's
// shader translation): those are only saved, matched against the file, and
// the row shows the RESTART badge while a saved one differs from the running
// one. Any other setting that does not apply live is logged, since the menu
// must not offer one (it would silently do nothing).
MenuRow SettingsPages::Setting(std::string label, std::vector<Choice> choices,
                               bool restart) {
  auto next_start = std::make_shared<std::vector<std::string>>();
  for (const auto& choice : choices) {
    for (const auto& [name, literal] : choice.values) {
      const auto* flag = rex::cvar::GetFlagInfo(name);
      if (!flag) {
        REXLOG_WARN("Settings: {} offers unknown setting {}", label, name);
      } else if (!restart && flag->lifecycle == rex::cvar::Lifecycle::kRequiresRestart) {
        if (std::find(next_start->begin(), next_start->end(), name) == next_start->end()) {
          next_start->push_back(name);
        }
      } else if (!restart && flag->lifecycle != rex::cvar::Lifecycle::kHotReload) {
        REXLOG_WARN("Settings: {} sets {}, which does not apply live", label, name);
      }
    }
  }
  MenuRow row;
  row.label = std::move(label);
  if (!next_start->empty()) {
    // Not the SDK's pending list: loading the settings file marks every
    // restart setting in it pending.
    row.restart_pending = [this, next_start] {
      for (const auto& name : *next_start) {
        if (!SameValue(Unquote(Saved(name)), Live(name))) return true;
      }
      return false;
    };
  }
  auto shared = std::make_shared<std::vector<Choice>>(std::move(choices));
  row.value = [this, shared, restart] {
    const int index = restart ? FindSaved(*shared) : Find(*shared);
    return index >= 0 ? (*shared)[size_t(index)].label : std::string("CUSTOM");
  };
  row.adjust = [this, shared, restart, next_start, label = row.label](int direction) {
    const auto& choices = *shared;
    const int count = int(choices.size());
    const int current = restart ? FindSaved(choices) : Find(choices);
    const int next = current < 0 ? 0 : (current + direction + count) % count;
    std::string values;
    for (const auto& [name, literal] : choices[size_t(next)].values) {
      config_.Set(name, literal);
      // A restart setting keeps its running value until the next start.
      if (std::find(next_start->begin(), next_start->end(), name) == next_start->end()) {
        rex::cvar::SetFlagByName(name, Unquote(literal));
      }
      values += (values.empty() ? "" : " ") + name + "=" + Unquote(literal);
    }
    diagnostics::RecordEvent("settings.changed", {{"row", label},
                                                  {"choice", choices[size_t(next)].label},
                                                  {"values", values}});
    Save();
  };
  return row;
}

MenuRow SettingsPages::Toggle(std::string label, std::string name, bool inverted) {
  const char* on = inverted ? "false" : "true";
  const char* off = inverted ? "true" : "false";
  return Setting(std::move(label), {{"OFF", {{name, off}}}, {"ON", {{name, on}}}});
}

MenuRow SettingsPages::Page(std::string label,
                            std::unique_ptr<MenuScreen> (SettingsPages::*page)()) {
  MenuRow row;
  row.label = std::move(label);
  row.activate = [self = shared_from_this(), page] { self->host_ui_.Push(((*self).*page)()); };
  return row;
}

void SettingsPages::Save() {
  if (!config_.Save()) {
    REXLOG_ERROR("Settings: could not write {}", rex::path_to_utf8(config_.path()));
  }
}

std::string SettingsPages::ResolutionLine() const {
  const auto number = [](const std::string& text, uint32_t fallback) {
    const auto value = Number(text);
    return value && *value >= 1 ? uint32_t(*value) : fallback;
  };
  uint32_t scale = services_.draw_resolution_scale ? services_.draw_resolution_scale() : 0;
  if (!scale) {
    scale = number(Live("draw_resolution_scale_x"), 1);
  }
  const uint32_t render_width = number(Live("video_mode_width"), 1280) * scale;
  const uint32_t render_height = number(Live("video_mode_height"), 720) * scale;
  const auto size = [](uint32_t width, uint32_t height) {
    return std::to_string(width) + "X" + std::to_string(height);
  };
  std::string line = "RENDERS " + size(render_width, render_height);
  const auto output = services_.output_size ? services_.output_size() : std::nullopt;
  if (!output || !output->first || !output->second) {
    return line;
  }
  const auto [output_width, output_height] = *output;
  const std::string effect = Unquote(Live("present_effect"));
  if (output_width == render_width && output_height == render_height) {
    if (IsTemporalEffect(effect) && TemporalUpscalerAvailable(effect)) {
      return line + ", " + TemporalUpscalerLabel(effect) + " ANTI-ALIASES AT THAT SIZE";
    }
    return line + ", SHOWN AT THAT SIZE";
  }
  std::string upscaler = SameValue(effect, "fsr")   ? ", FSR 1 UPSCALES TO "
                         : SameValue(effect, "gsr") ? ", GSR UPSCALES TO "
                         : IsTemporalEffect(effect)
                             ? ", " + TemporalUpscalerLabel(effect) + " UPSCALES TO "
                             : std::string(", STRETCHED TO ");
  std::string unavailable;
  if (IsTemporalEffect(effect) && !TemporalUpscalerAvailable(effect)) {
    upscaler = ", FSR 1 UPSCALES TO ";
    unavailable = " (" + TemporalUpscalerLabel(effect) + " UNAVAILABLE)";
  }
  if (output_width * output_height > render_width * render_height) {
    return line + upscaler + size(output_width, output_height) + unavailable;
  }
  return line + ", DOWNSCALED TO " + size(output_width, output_height);
}

std::unique_ptr<MenuScreen> SettingsPages::Display() {
  std::vector<MenuRow> rows;
#if !defined(__ANDROID__)
  {
    const size_t mode_idx = rows.size();
    MenuRow mode_row = Setting(
        "DISPLAY MODE",
        {{"BORDERLESS", {{"display_mode", "\"borderless\""}, {"fullscreen", "true"}}},
         {"EXCLUSIVE FULLSCREEN",
          {{"display_mode", "\"fullscreen\""}, {"fullscreen", "true"}}},
         {"WINDOWED", {{"display_mode", "\"windowed\""}, {"fullscreen", "false"}}}});
    auto base_adjust = std::move(mode_row.adjust);
    mode_row.adjust = [self = shared_from_this(), base = std::move(base_adjust), mode_idx](int dir) {
      base(dir);
      auto next = self->Display();
      next->SetFocus(mode_idx);
      self->host_ui_.ReplaceTop(std::move(next));
    };
    rows.push_back(std::move(mode_row));
  }
  {
    std::vector<Choice> monitors = {{"DEFAULT", {{"monitor", "0"}}}};
    const auto displays = services_.enumerate_displays
                              ? services_.enumerate_displays()
                              : std::vector<rex::ui::Window::DisplayMonitorInfo>{};
    if (!displays.empty()) {
      for (const auto& d : displays) {
        std::string name = Upper(d.name);
        if (name.size() > 26) name.resize(26);
        monitors.push_back(
            {std::to_string(d.index) + ": " + name, {{"monitor", std::to_string(d.index)}}});
      }
    } else {
      for (int i = 1; i <= 3; ++i) {
        monitors.push_back({std::to_string(i), {{"monitor", std::to_string(i)}}});
      }
    }
    rows.push_back(Setting("MONITOR", std::move(monitors)));
  }
  {
    std::vector<Choice> rates = {{"DESKTOP", {{"host_display_refresh_rate", "0.0"}}}};
    std::vector<int> hz_list;
    if (services_.current_display) {
      const auto cur = services_.current_display();
      for (const auto& m : cur.modes) {
        const int hz = int(std::lround(m.refresh_hz));
        if (hz >= 30 && std::find(hz_list.begin(), hz_list.end(), hz) == hz_list.end()) {
          hz_list.push_back(hz);
        }
      }
    }
    if (hz_list.empty()) hz_list = {60, 120, 144, 165, 240};
    std::sort(hz_list.begin(), hz_list.end());
    for (int hz : hz_list) {
      rates.push_back({std::to_string(hz) + " HZ",
                       {{"host_display_refresh_rate", std::to_string(hz) + ".0"}}});
    }
    rows.push_back(Setting("REFRESH RATE", std::move(rates)));
  }
  if (SameValue(Unquote(Saved("display_mode")), "windowed")) {
    std::vector<Choice> sizes = {{"DEFAULT", {{"window_width", "0"}, {"window_height", "0"}}}};
    for (const auto& [width, height] : {std::pair{1280, 720}, std::pair{1600, 900},
                                        std::pair{1920, 1080}, std::pair{2560, 1440},
                                        std::pair{3440, 1440}, std::pair{3840, 2160}}) {
      sizes.push_back({std::to_string(width) + "X" + std::to_string(height),
                       {{"window_width", std::to_string(width)},
                        {"window_height", std::to_string(height)}}});
    }
    rows.push_back(Setting("WINDOW SIZE", std::move(sizes)));
  }
#endif
  // WIDER VIEW widens the gameplay view to the window (Hor+, src/wide_view.cpp)
  // and switches the letterbox itself between it and the game's 16:9 screens.
  rows.push_back(Setting("ASPECT RATIO",
                         {{"LETTERBOX", {{"lavender_hor_plus", "false"},
                                         {"present_letterbox", "true"},
                                         {"present_allow_overscan_cutoff", "false"}}},
                          {"CROP", {{"lavender_hor_plus", "false"},
                                    {"present_letterbox", "true"},
                                    {"present_allow_overscan_cutoff", "true"}}},
                          {"STRETCH", {{"lavender_hor_plus", "false"},
                                       {"present_letterbox", "false"},
                                       {"present_allow_overscan_cutoff", "false"}}},
                          {"WIDER VIEW", {{"lavender_hor_plus", "true"},
                                          {"present_allow_overscan_cutoff", "false"}}}}));
  {
    const uint32_t mask = services_.supported_present_modes
                              ? services_.supported_present_modes()
                              : (rex::ui::Presenter::kPresentModeImmediate |
                                 rex::ui::Presenter::kPresentModeFifo |
                                 rex::ui::Presenter::kPresentModeMailbox |
                                 rex::ui::Presenter::kPresentModeFifoRelaxed);
    std::vector<Choice> vsync_choices;
    if (mask & rex::ui::Presenter::kPresentModeImmediate) {
      vsync_choices.push_back(
          {"OFF (VRR)", {{"present_vsync_mode", "\"off\""}, {"vsync", "false"}}});
    } else {
      vsync_choices.push_back({"OFF", {{"present_vsync_mode", "\"off\""}, {"vsync", "false"}}});
    }
    vsync_choices.push_back({"ON (FIFO)", {{"present_vsync_mode", "\"on\""}, {"vsync", "true"}}});
    if (mask & rex::ui::Presenter::kPresentModeMailbox) {
      vsync_choices.push_back(
          {"FAST (MAILBOX)", {{"present_vsync_mode", "\"mailbox\""}, {"vsync", "true"}}});
    }
    if (mask & rex::ui::Presenter::kPresentModeFifoRelaxed) {
      vsync_choices.push_back(
          {"ADAPTIVE", {{"present_vsync_mode", "\"adaptive\""}, {"vsync", "false"}}});
    }
    rows.push_back(Setting("VSYNC MODE", std::move(vsync_choices)));
  }
  // ShiftGlue's Reflex-style cap (low_latency_frame_cap): a little under the
  // refresh so frames do not queue behind v-sync. For G-SYNC and FreeSync.
  rows.push_back(Toggle("LOW LATENCY (VRR DISPLAYS)", "low_latency_frame_cap"));
  // NVIDIA Reflex (VK_NV_low_latency2), only where the driver offers it.
  if (rex::ui::vulkan::ReflexAvailable()) {
    rows.push_back(Setting("NVIDIA REFLEX",
                           {{"OFF", {{"present_reflex", "false"}, {"present_reflex_boost", "false"}}},
                            {"ON", {{"present_reflex", "true"}, {"present_reflex_boost", "false"}}},
                            {"ON + BOOST",
                             {{"present_reflex", "true"}, {"present_reflex_boost", "true"}}}}));
  }
  {
    // Every camera's vertical field of view (src/graphics_hooks.cpp).
    std::vector<Choice> fov;
    for (const char* value : {"0.9", "1.0", "1.1", "1.2", "1.3"}) {
      const int percent = int(std::lround(std::stod(value) * 100));
      fov.push_back({std::to_string(percent) + "%", {{"lavender_fov_scale", value}}});
    }
    rows.push_back(Setting("FIELD OF VIEW", std::move(fov)));
  }
  rows.push_back(Page("CAMERA", &SettingsPages::Camera));
  rows.push_back(Page("HUD", &SettingsPages::Hud));
  // The one frame rate (src/frame_rate.cpp): the rate the game simulates
  // and renders at, which sets most of its CPU cost. 30 is the console's.
  // 40 is for 120 Hz screens (the Odin 2 Portal) where 60 is not held: each
  // frame stays up for three refreshes and the game steps 25 ms a frame,
  // where a 60 limit falling to 40-55 mixes two- and three-vblank frames
  // whose one or two 16.7 ms steps judder (docs/ANDROID.md).
  {
    const std::string display =
        "DISPLAY (" + std::to_string(frame_rate::DisplayRefreshRate()) + " HZ)";
    std::vector<Choice> rates;
    for (const char* rate : {"30", "40", "60", "120", "144"}) {
      rates.push_back({rate, {{"lavender_frame_rate", "\"" + std::string(rate) + "\""}}});
    }
    rates.push_back({display, {{"lavender_frame_rate", "\"display\""}}});
    rates.push_back({"UNLOCKED", {{"lavender_frame_rate", "\"unlocked\""}}});
    rows.push_back(Setting("FRAME RATE", std::move(rates)));
  }
  // Under Native ForzaTech, F6 > GRAPHICS is the single unified home for
  // UPSCALER, QUALITY, SHARPENING, and FRAME GENERATION (zero duplicate rows!).
  const bool native_active = SameValue(Unquote(Saved("lavender_native_renderer")), "native");
#if defined(_WIN32) || defined(__linux__) || defined(__ANDROID__)
  if (!native_active && services_.frame_generators) {
    std::vector<Choice> generators = {{"OFF", {{"present_frame_generation", "\"off\""}}}};
    const std::string saved = Unquote(Live("present_frame_generation"));
    for (const rex::ui::UpscalerInfo& info : services_.frame_generators()) {
      if (info.available || SameValue(saved, info.id)) {
        std::string label = FrameGeneratorLabel(info.id);
        if (!info.available) label += " (UNAVAILABLE)";
        generators.push_back(
            {std::move(label), {{"present_frame_generation", "\"" + info.id + "\""}}});
      }
    }
    if (generators.size() > 1) {
      rows.push_back(Setting("FRAME GENERATION", std::move(generators)));
    }
  }
#endif
  if (!native_active) {
    std::vector<Choice> scaling = {{"BILINEAR", {{"present_effect", "\"bilinear\""}}},
                                   {"CAS", {{"present_effect", "\"cas\""}}},
                                   {"FSR 1", {{"present_effect", "\"fsr\""}}}};
    std::vector<rex::ui::UpscalerInfo> upscalers =
        services_.upscalers ? services_.upscalers() : std::vector<rex::ui::UpscalerInfo>{};
    std::stable_sort(upscalers.begin(), upscalers.end(),
                     [](const auto& a, const auto& b) { return a.id < b.id; });
    for (const rex::ui::UpscalerInfo& info : upscalers) {
      if (info.id == "gsr" && info.available) {
        scaling.push_back({"GSR", {{"present_effect", "\"gsr\""}}});
      }
    }
    for (const rex::ui::UpscalerInfo& info : upscalers) {
      if (info.kind == rex::ui::UpscalerKind::kTemporal && info.available) {
        scaling.push_back(
            {TemporalUpscalerLabel(info.id), {{"present_effect", "\"" + info.id + "\""}}});
      }
    }
    rows.push_back(Setting("OUTPUT SCALING", std::move(scaling)));
    MenuRow rcas = Setting("SHARPENING", {{"OFF", {{"present_fsr_sharpness_reduction", "2.0"}}},
                                          {"LOW", {{"present_fsr_sharpness_reduction", "1.0"}}},
                                          {"MEDIUM", {{"present_fsr_sharpness_reduction", "0.5"}}},
                                          {"HIGH", {{"present_fsr_sharpness_reduction", "0.2"}}},
                                          {"MAX", {{"present_fsr_sharpness_reduction", "0.0"}}}});
    MenuRow cas = Setting("SHARPENING", {{"LOW", {{"present_cas_additional_sharpness", "0.0"}}},
                                         {"MEDIUM", {{"present_cas_additional_sharpness", "0.33"}}},
                                         {"HIGH", {{"present_cas_additional_sharpness", "0.67"}}},
                                         {"MAX", {{"present_cas_additional_sharpness", "1.0"}}}});
    const auto under_cas = [] { return SameValue(Unquote(Live("present_effect")), "cas"); };
    MenuRow sharpening;
    sharpening.label = "SHARPENING";
    sharpening.enabled = [] { return !SameValue(Unquote(Live("present_effect")), "gsr"); };
    sharpening.value = [under_cas, rcas = rcas.value, cas = cas.value] {
      return under_cas() ? cas() : rcas();
    };
    sharpening.adjust = [under_cas, rcas = rcas.adjust, cas = cas.adjust](int direction) {
      if (under_cas()) {
        cas(direction);
      } else {
        rcas(direction);
      }
    };
    rows.push_back(std::move(sharpening));
    rows.push_back(Toggle("DITHERING", "present_dither"));
    rows.push_back(Page("UPSCALING AND FRAME GENERATION", &SettingsPages::Upscaling));
  }
#if defined(_WIN32)
  // Windows HDR on for the game's display while it runs and back off when it
  // closes; ON also turns the game's HDR output on (a display already in HDR
  // stays on).
  rows.push_back(Setting("WINDOWS HDR", {{"OFF", {{"lavender_windows_hdr", "false"}}},
                                         {"ON", {{"lavender_windows_hdr", "true"},
                                                 {"present_hdr", "true"}}}}));
#endif
  const rex::ui::vulkan::HdrOutputState hdr = rex::ui::vulkan::GetHdrOutputState();
  if (hdr.offered || hdr.active || SameValue(Live("present_hdr"), "true")) {
    rows.push_back(Toggle("HDR", "present_hdr"));
    std::vector<Choice> paper_white;
    for (const char* nits : {"100", "150", "200", "250", "300", "400"}) {
      paper_white.push_back(
          {std::string(nits) + " NITS", {{"present_hdr_paper_white_nits", nits}}});
    }
    rows.push_back(Setting("HDR PAPER WHITE", std::move(paper_white)));
    rows.push_back(Setting("HDR HIGHLIGHTS", {{"OFF", {{"present_hdr_highlights", "0.0"}}},
                                              {"LOW", {{"present_hdr_highlights", "0.25"}}},
                                              {"MEDIUM", {{"present_hdr_highlights", "0.5"}}},
                                              {"HIGH", {{"present_hdr_highlights", "1.0"}}}}));
    // 2.2 matches what an SDR monitor shows; sRGB's linear toe lifts the
    // blacks and washes the colors out.
    rows.push_back(Setting("HDR GAMMA", {{"2.2", {{"present_hdr_gamma", "2.2"}}},
                                         {"2.4", {{"present_hdr_gamma", "2.4"}}},
                                         {"SRGB", {{"present_hdr_gamma", "0.0"}}}}));
    // The SDR image on the left, the HDR one on the right; not saved.
    {
      MenuRow compare;
      compare.label = "HDR COMPARE";
      compare.value = [] {
        return std::string(rex::cvar::GetFlagByName("present_hdr_compare") == "true"
                               ? "SDR | HDR"
                               : "OFF");
      };
      compare.adjust = [](int) {
        const bool on = rex::cvar::GetFlagByName("present_hdr_compare") == "true";
        rex::cvar::SetFlagByName("present_hdr_compare", on ? "false" : "true");
      };
      rows.push_back(std::move(compare));
    }
    rows.push_back(Page("HDR CALIBRATION", &SettingsPages::HdrCalibration));
  }
  auto note = [this] {
    const std::string rate = Unquote(Live("lavender_frame_rate"));
    const auto number = Number(rate);
    const uint32_t refresh = frame_rate::DisplayRefreshRate();
    if (SameValue(Live("vsync"), "true") &&
        (rate == "unlocked" || (number && *number > double(refresh)))) {
      return "WITH VSYNC ON THE DISPLAY SHOWS AT MOST " + std::to_string(refresh) +
             " FRAMES A SECOND";
    }
    if (SameValue(Live("present_hdr"), "true") && !rex::ui::vulkan::GetHdrOutputState().offered) {
      return std::string("HDR NEEDS HDR TURNED ON FOR THIS DISPLAY IN WINDOWS");
    }
    if (!SameValue(Unquote(Live("present_frame_generation")), "off")) {
      // ShiftGlue holds the game at half the guest video mode's refresh
      // (video_mode_refresh_rate, the display's: frame_rate.cpp publishes it
      // before boot) while it generates frames. Below about 50
      // real frames a second the generated ones show their errors and the
      // input lag grows (AMD's and NVIDIA's guidance).
      const double guest_refresh = std::atof(Live("video_mode_refresh_rate").c_str());
      const double shown_per_real =
          SameValue(Unquote(Live("present_frame_generation")), "lsfg")
              ? std::clamp(std::atof(Live("present_frame_generation_multiplier").c_str()), 2.0,
                           4.0)
              : 2.0;
      if (guest_refresh > 0.0) {
        return "FRAME GENERATION: THE GAME RENDERS AT MOST " +
               std::to_string(uint32_t(guest_refresh / shown_per_real + 0.5)) + " FPS";
      }
    }
    return ResolutionLine();
  };
  return std::make_unique<MenuScreen>("DISPLAY", std::move(rows), std::move(note));
}

// Issue #1094's advanced options: what each provider lets the player choose
// beyond OUTPUT SCALING, SHARPENING and FRAME GENERATION on DISPLAY. The
// upscale mode (DLAA, quality, ...) follows from the render size and the
// output size (RESOLUTION SCALE on GRAPHICS and the window), as the
// providers pick it, so the page shows it rather than setting it.
std::unique_ptr<MenuScreen> SettingsPages::Upscaling() {
  std::vector<MenuRow> rows;
  const auto offered = [](const std::vector<rex::ui::UpscalerInfo>& infos, std::string_view id) {
    return std::any_of(infos.begin(), infos.end(),
                       [&](const auto& info) { return SameValue(info.id, id) && info.available; });
  };
  const std::vector<rex::ui::UpscalerInfo> generators =
      services_.frame_generators ? services_.frame_generators()
                                 : std::vector<rex::ui::UpscalerInfo>{};
  if (TemporalUpscalerAvailable("dlss")) {
    // J and K are DLSS 4's transformer model, L and M DLSS 4.5's; DEFAULT is
    // the runtime's choice, which the NVIDIA app's override replaces.
    rows.push_back(Setting("DLSS MODEL", {{"DEFAULT", {{"present_dlss_preset", "\"default\""}}},
                                          {"J (TRANSFORMER)", {{"present_dlss_preset", "\"j\""}}},
                                          {"K (TRANSFORMER)", {{"present_dlss_preset", "\"k\""}}},
                                          {"L (TRANSFORMER 2)", {{"present_dlss_preset", "\"l\""}}},
                                          {"M (TRANSFORMER 2)", {{"present_dlss_preset", "\"m\""}}}}));
  }
  // ShiftGlue's texture_mip_lod_bias_upscaler: under FSR 2/3 or DLSS each
  // texture picks the mip the output size would, log2(render / output) on
  // top of TEXTURE DETAIL (whose SHARPEST adds the vendors' further -1).
  if (TemporalUpscalerAvailable("dlss") || TemporalUpscalerAvailable("fsr2") ||
      TemporalUpscalerAvailable("fsr3")) {
    rows.push_back(Setting("UPSCALED TEXTURE DETAIL",
                           {{"OUTPUT SIZE", {{"texture_mip_lod_bias_upscaler", "true"}}},
                            {"RENDER SIZE", {{"texture_mip_lod_bias_upscaler", "false"}}}}));
  }
  rows.push_back(Toggle("HUD KEPT OUT OF GENERATED FRAMES", "present_frame_generation_hud"));
  if (offered(generators, "lsfg")) {
    // Frames shown per real one; FSR 3 and DLSS (on an RTX 40) stay at 2X.
    rows.push_back(Setting("LSFG FRAMES", {{"2X", {{"present_frame_generation_multiplier", "2"}}},
                                           {"3X", {{"present_frame_generation_multiplier", "3"}}},
                                           {"4X", {{"present_frame_generation_multiplier", "4"}}}}));
    rows.push_back(Setting("LSFG MODE", {{"QUALITY", {{"present_lsfg_performance", "false"}}},
                                         {"PERFORMANCE", {{"present_lsfg_performance", "true"}}}},
                           true));
    rows.push_back(Setting("LSFG FLOW SCALE", {{"100%", {{"present_lsfg_flow_scale", "1.0"}}},
                                               {"75%", {{"present_lsfg_flow_scale", "0.75"}}},
                                               {"50%", {{"present_lsfg_flow_scale", "0.5"}}},
                                               {"25%", {{"present_lsfg_flow_scale", "0.25"}}}},
                           true));
  }
  auto note = [this] {
    const std::string effect = Unquote(Live("present_effect"));
    const auto output = services_.output_size ? services_.output_size() : std::nullopt;
    uint32_t scale = services_.draw_resolution_scale ? services_.draw_resolution_scale() : 0;
    if (!scale) {
      const auto value = Number(Live("draw_resolution_scale_x"));
      scale = value && *value >= 1 ? uint32_t(*value) : 1;
    }
    const auto width = Number(Live("video_mode_width"));
    const uint32_t render_width = uint32_t(width && *width >= 1 ? *width : 1280) * scale;
    if (!IsTemporalEffect(effect) || !TemporalUpscalerAvailable(effect) || !output ||
        !output->first) {
      return std::string("SET OUTPUT SCALING TO DLSS OR FSR FOR AN UPSCALE MODE");
    }
    // The thresholds the DLSS feature uses (vulkan_dlss_upscaler.cpp); FSR
    // takes the ratio itself.
    const float ratio = float(output->first) / float(render_width);
    const char* mode = ratio <= 1.01f  ? (SameValue(effect, "dlss") ? "DLAA" : "NATIVE AA")
                       : ratio <= 1.55f ? "QUALITY"
                       : ratio <= 1.8f  ? "BALANCED"
                       : ratio <= 2.5f  ? "PERFORMANCE"
                                        : "ULTRA PERFORMANCE";
    return fmt::format("{} MODE: {} ({:.2f}X), SET BY RESOLUTION SCALE",
                       TemporalUpscalerLabel(effect), mode, ratio);
  };
  auto screen = std::make_unique<MenuScreen>("UPSCALING AND FRAME GENERATION", std::move(rows),
                                             std::move(note));
  screen->set_body("LSFG settings apply after a restart. LSFG runs from your own Lossless "
                   "Scaling (Steam) or the Lossless.dll set as present_lsfg_dll.");
  return screen;
}

std::unique_ptr<MenuScreen> SettingsPages::HdrCalibration() {
  // Pinyon Shift's calibration: test patterns the SDK's HDR pass draws under
  // the menu, in three steps:
  // the TV's own brightness for the blacks, then the paper white, then the
  // display's peak, which the highlights expand towards. The pattern is
  // never saved; leaving the page removes it.
  auto step = std::make_shared<int>(1);
  const auto show = [](int pattern) {
    rex::cvar::SetFlagByName("present_hdr_test_pattern", std::to_string(pattern));
  };
  show(*step);
  std::vector<MenuRow> rows;
  {
    MenuRow pattern;
    pattern.label = "STEP";
    pattern.value = [step] {
      static constexpr const char* kSteps[] = {"1 BLACK LEVEL", "2 PAPER WHITE", "3 PEAK"};
      return std::string(kSteps[*step - 1]);
    };
    pattern.adjust = [step, show](int direction) {
      *step = (*step - 1 + (direction < 0 ? 2 : 1)) % 3 + 1;
      show(*step);
    };
    rows.push_back(std::move(pattern));
  }
  {
    std::vector<Choice> paper_white;
    for (int nits = 80; nits <= 500; nits += 10) {
      paper_white.push_back({std::to_string(nits) + " NITS",
                             {{"present_hdr_paper_white_nits", std::to_string(nits)}}});
    }
    MenuRow row = Setting("PAPER WHITE", std::move(paper_white));
    row.enabled = [step] { return *step == 2; };
    rows.push_back(std::move(row));
  }
  {
    std::vector<Choice> peak;
    for (int nits = 300; nits <= 4000; nits += nits < 1500 ? 50 : 100) {
      peak.push_back(
          {std::to_string(nits) + " NITS", {{"present_hdr_peak_nits", std::to_string(nits)}}});
    }
    MenuRow row = Setting("PEAK", std::move(peak));
    row.enabled = [step] { return *step == 3; };
    rows.push_back(std::move(row));
  }
  auto note = [step] {
    switch (*step) {
      case 1:
        return std::string("TV BRIGHTNESS: FIRST SQUARE BLACK, SECOND JUST SHOWS");
      case 2:
        return std::string("THE WHITE SQUARE SHOULD LOOK LIKE WHITE PAPER");
      default:
        return std::string("RAISE THE PEAK UNTIL THE SQUARE DISAPPEARS");
    }
  };
  auto screen = std::make_unique<MenuScreen>("HDR CALIBRATION", std::move(rows), std::move(note));
  // The patterns' band (hdr_output.ps.glsl kPatternTop and kPatternBottom).
  screen->set_backdrop_gap(0.62f, 0.88f);
  screen->set_on_back([show] { show(0); });
  return screen;
}

std::unique_ptr<MenuScreen> SettingsPages::Hud() {
  std::vector<MenuRow> rows;
  // The same switch as F2: the HUD's elements hide while it is off.
  rows.push_back(Toggle("HUD", "hud_hidden", true));
  // Size around the screen's centre, over the gameplay view only: menus, the
  // map and loading screens keep theirs (ApplyNarrowView suspends it). Pinyon
  // Shift's HUD page; applies at once.
  std::vector<Choice> scales;
  for (int percent = 80; percent <= 120; percent += 5) {
    scales.push_back({std::to_string(percent) + "%",
                      {{"fh1_hud_scale", std::to_string(percent / 100.0)}}});
  }
  rows.push_back(Setting("HUD SCALE", std::move(scales)));
  // A margin kept clear on each side, for TVs that crop the picture.
  rows.push_back(Setting("SAFE ZONE", {{"OFF", {{"fh1_hud_safe_zone", "0.0"}}},
                                       {"2.5%", {{"fh1_hud_safe_zone", "0.025"}}},
                                       {"5%", {{"fh1_hud_safe_zone", "0.05"}}},
                                       {"7.5%", {{"fh1_hud_safe_zone", "0.075"}}},
                                       {"10%", {{"fh1_hud_safe_zone", "0.1"}}}}));
  return std::make_unique<MenuScreen>("HUD", std::move(rows));
}

// The chase camera editor (src/camera_editor.cpp), Pinyon Shift's: offsets
// and multipliers on the game's own chase-camera data, applied while driving.
std::unique_ptr<MenuScreen> SettingsPages::Camera() {
  std::vector<MenuRow> rows;
  for (const auto& [label, key, first, last] :
       {std::tuple{"CHASE HEIGHT", "lavender_chase_height", -2, 6},
        std::tuple{"CHASE DISTANCE", "lavender_chase_distance", -4, 12}}) {
    std::vector<Choice> choices;
    for (int step = first; step <= last; ++step) {
      choices.push_back({step == 0 ? std::string("DEFAULT") : fmt::format("{:+.2f} M", step * 0.25),
                         {{key, fmt::format("{:.2f}", step * 0.25)}}});
    }
    rows.push_back(Setting(label, std::move(choices)));
  }
  for (const auto& [label, key, first, last, increment] :
       {std::tuple{"CHASE FIELD OF VIEW", "lavender_chase_fov", 80, 130, 5},
        std::tuple{"CHASE STIFFNESS", "lavender_chase_stiffness", 50, 200, 25}}) {
    std::vector<Choice> choices;
    for (int percent = first; percent <= last; percent += increment) {
      choices.push_back({percent == 100 ? std::string("DEFAULT") : std::to_string(percent) + "%",
                         {{key, fmt::format("{:.2f}", percent / 100.0)}}});
    }
    rows.push_back(Setting(label, std::move(choices)));
  }
  rows.push_back(Setting("DRIVING VIEW", {{"NORMAL", {{"lavender_drive_camera", "0"}}},
                                         {"WHEEL", {{"lavender_drive_camera", "10"}}},
                                         {"REPLAY", {{"lavender_drive_camera", "15"}}}}));
  // G-forces, lean, speed shake and head motion layered on the game's own
  // camera physics (src/mods/immersive_camera.h, Pinyon Shift's), scaled
  // while the game runs: a preset sets all four, and changing one shows
  // CUSTOM. Lean, shake and head motion are on the cockpit and hood cameras.
  if (SameValue(Live("lavender_immersive_camera"), "true")) {
    const std::string_view groups[] = {"lavender_camera_gforce", "lavender_camera_lean",
                                       "lavender_camera_shake", "lavender_camera_head"};
    std::vector<Choice> presets;
    for (const auto& [label, value] : {std::pair{"OFF", "0.00"}, std::pair{"SUBTLE", "0.50"},
                                       std::pair{"DEFAULT", "1.00"}, std::pair{"STRONG", "1.50"}}) {
      Choice preset{label, {}};
      for (const auto group : groups) preset.values.push_back({std::string(group), value});
      presets.push_back(std::move(preset));
    }
    rows.push_back(Setting("IMMERSIVE CAMERA", std::move(presets)));
    const char* labels[] = {"CAMERA G-FORCE", "CAMERA LEAN", "CAMERA SPEED SHAKE",
                            "CAMERA HEAD MOTION"};
    for (size_t i = 0; i < std::size(groups); ++i) {
      std::vector<Choice> amounts;
      for (int percent = 0; percent <= 200; percent += 25) {
        amounts.push_back({percent == 100 ? std::string("DEFAULT") : std::to_string(percent) + "%",
                           {{std::string(groups[i]), fmt::format("{:.2f}", percent / 100.0)}}});
      }
      rows.push_back(Setting(labels[i], std::move(amounts)));
    }
  }
  MenuRow reset;
  reset.label = "RESET CAMERA";
  reset.activate = [this] {
    for (const auto& [key, value] : {std::pair{"lavender_chase_height", "0.0"},
                                     std::pair{"lavender_chase_distance", "0.0"},
                                     std::pair{"lavender_chase_fov", "1.0"},
                                     std::pair{"lavender_chase_stiffness", "1.0"},
                                     std::pair{"lavender_drive_camera", "0"}}) {
      config_.Set(key, value);
      rex::cvar::SetFlagByName(key, value);
    }
    Save();
  };
  rows.push_back(std::move(reset));
  return std::make_unique<MenuScreen>("CAMERA", std::move(rows), [] {
    return std::string("CHANGES BOTH CHASE VIEWS WHILE YOU DRIVE");
  });
}

// The output mix's gain and mute, both applied by the SDK's audio driver at
// once, and the game's own level of each sound category, scaled in its mixer
// table and re-applied with the game's fades (src/audio_mix.cpp).
std::unique_ptr<MenuScreen> SettingsPages::Audio() {
  std::vector<MenuRow> rows;
  std::vector<Choice> volumes;
  for (int volume = 0; volume <= 100; volume += 10) {
    volumes.push_back({std::to_string(volume), {{"lavender_master_volume", std::to_string(volume)}}});
  }
  rows.push_back(Setting("MASTER VOLUME", std::move(volumes)));
  rows.push_back(Toggle("MUTE", "audio_mute"));
  rows.push_back(Toggle("NATIVE AUDIO ENGINE (SHIFT ENGINE)", "lavender_native_audio"));
  rows.push_back(Toggle("FULL DYNAMIC RANGE", "lavender_mix_full_dynamic_range"));
  const auto mix = [&](std::string label, std::string name) {
    std::vector<Choice> levels;
    for (int percent = 0; percent <= 200; percent += 10) {
      levels.push_back({std::to_string(percent) + "%", {{name, std::to_string(percent)}}});
    }
    rows.push_back(Setting(std::move(label), std::move(levels)));
  };
  mix("ENGINE", "lavender_mix_engine");
  mix("OTHER CARS", "lavender_mix_opponents");
  mix("TYRES", "lavender_mix_tyres");
  mix("WIND", "lavender_mix_wind");
  mix("AMBIENCE", "lavender_mix_ambience");
  mix("GAME MUSIC", "lavender_mix_music");
  // Your Music (src/ui/music.cpp): the player's own files instead of the
  // game's radio, which the game mutes once the host player has the music.
  rows.push_back(Toggle("YOUR MUSIC", "lavender_music"));
  std::vector<Choice> music_volumes;
  for (int volume = 0; volume <= 100; volume += 10) {
    music_volumes.push_back(
        {std::to_string(volume), {{"lavender_music_volume", std::to_string(volume)}}});
  }
  rows.push_back(Setting("MUSIC VOLUME", std::move(music_volumes)));
  rows.push_back(Toggle("SHUFFLE", "lavender_music_shuffle"));
  MenuRow next;
  next.label = "NEXT TRACK";
  next.activate = [] { music::Next(); };
  rows.push_back(std::move(next));
  MenuRow previous;
  previous.label = "PREVIOUS TRACK";
  previous.activate = [] { music::Previous(); };
  rows.push_back(std::move(previous));
  return std::make_unique<MenuScreen>("AUDIO", std::move(rows), [] { return music::StatusLine(); });
}

// FH2's developer launch options, held live (src/dev_options.cpp).
std::unique_ptr<MenuScreen> SettingsPages::Gameplay() {
  std::vector<MenuRow> rows;
  rows.push_back(Toggle("START IN SINGLE PLAYER", "lavender_auto_start_single_player"));
  rows.push_back(Toggle("SKIP VOICE-OVERS WITH A", "lavender_skip_voiceover"));
  rows.push_back(Toggle("AUTOMATIC CAR RESET", "lavender_no_auto_reset", true));
  rows.push_back(Toggle("REPLAY INTRO WHEN IDLE", "lavender_no_attract_video", true));
  rows.push_back(Toggle("PHOTO CAMERA THROUGH WALLS", "lavender_photo_camera_through_walls"));
  rows.push_back(Toggle("TELEMETRY OUT (UDP)", "telemetry_udp"));
  rows.push_back(Setting("TELEMETRY FORMAT",
                         {{"FORZA MOTORSPORT (DASH)", {{"telemetry_udp_format", "\"fm7\""}}},
                          {"FORZA HORIZON 4/5", {{"telemetry_udp_format", "\"horizon\""}}}}));
  rows.push_back(Toggle("TELEMETRY MOVING ONLY", "telemetry_udp_moving_only"));
  rows.push_back(Toggle("ACHIEVEMENT UNLOCK SOUND", "lavender_achievement_sound"));
  rows.push_back(Toggle("ACHIEVEMENT MILESTONES", "lavender_achievement_milestones"));
  rows.push_back(Toggle("TREASURE MAP (REVEAL ALL)", "lavender_dlc_treasure_map"));
  rows.push_back(Toggle("FAST TRAVEL ANYWHERE (DLC)", "lavender_dlc_fast_travel_anywhere"));
  return std::make_unique<MenuScreen>("GAMEPLAY", std::move(rows));
}

// The live debug switches that otherwise need a command line: what the
// temporal upscaler and frame generation get (the depth, the motion and the
// objects with motion of their own), and the diagnostics. Each applies at
// once and is saved like any other row.
std::unique_ptr<MenuScreen> SettingsPages::Debug() {
  std::vector<MenuRow> rows;
  MenuRow overlay;
  overlay.label = "PERFORMANCE OVERLAY (F3)";
  overlay.activate = [] { rex::ui::TriggerBind("bind_debug_overlay"); };
  rows.push_back(std::move(overlay));
  rows.push_back(Toggle("CPU PROFILER (SHIFT+F3)", "lavender_cpu_profiler"));
  // Shown in place of the picture while a temporal upscaler (OUTPUT
  // SCALING DLSS, FSR 2 or FSR 3) runs.
  rows.push_back(Setting("UPSCALER INPUT VIEW",
                         {{"OFF", {{"present_upscaler_view", "\"upscale\""}}},
                          {"DEPTH", {{"present_upscaler_view", "\"depth\""}}},
                          {"MOTION", {{"present_upscaler_view", "\"motion\""}}}}));
  rows.push_back(Setting("OBJECT SLOTS IN MOTION VIEW",
                         {{"OFF", {{"present_upscaler_object_debug", "0"}}},
                          {"ON", {{"present_upscaler_object_debug", "1"}}},
                          {"REACTIVE", {{"present_upscaler_object_debug", "2"}}}}));
  rows.push_back(Toggle("OBJECT MOTION", "present_upscaler_object_motion"));
  rows.push_back(Toggle("CAMERA DEPTH AND MOTION", "present_upscaler_camera"));
  rows.push_back(Toggle("UPSCALER JITTER", "present_upscaler_jitter"));
  rows.push_back(Toggle("FRAME GENERATION KEEPS HUD OUT", "present_frame_generation_hud"));
  rows.push_back(Toggle("FSR 3 FRAME GENERATION DEBUG VIEW", "present_ffx_frame_generation_debug"));
  rows.push_back(Toggle("AI DRIVES THE CAR", "lavender_ai_drives_player"));
  rows.push_back(Toggle("LOG FRAME GENERATION", "present_frame_generation_log"));
  rows.push_back(Toggle("LOG INPUT LAG", "present_latency_log"));
  rows.push_back(Toggle("LOG SIMULATION RATE", "lavender_simulation_log"));
  auto screen = std::make_unique<MenuScreen>("DEBUG", std::move(rows));
  screen->set_body("Logs go to the file named by --log_file. Input views replace the picture "
                   "only while OUTPUT SCALING is DLSS, FSR 2 or FSR 3.");
  return screen;
}

// The loaded mods and texture modding (issue #5 SR-13). The texture rows act
// for this session only and are not saved.
std::unique_ptr<MenuScreen> SettingsPages::Mods() {
  std::vector<MenuRow> rows;
  MenuRow reload;
  reload.label = "RELOAD TEXTURES";
  reload.activate = [] {
    const auto count = Number(Live("texture_replacement_reload")).value_or(0);
    rex::cvar::SetFlagByName("texture_replacement_reload", std::to_string(int(count) + 1));
    diagnostics::RecordEvent("mods.textures.reload");
  };
  rows.push_back(std::move(reload));
  if (!services_.texture_dumps_dir.empty()) {
    MenuRow dump;
    dump.label = "DUMP TEXTURES";
    dump.value = [] { return std::string(Live("texture_dump_dir").empty() ? "OFF" : "ON"); };
    dump.adjust = [dir = services_.texture_dumps_dir](int) {
      const bool on = Live("texture_dump_dir").empty();
      rex::cvar::SetFlagByName("texture_dump_dir", on ? rex::path_to_utf8(dir) : std::string());
      diagnostics::RecordEvent("mods.textures.dump", {{"on", on ? "true" : "false"}});
    };
    dump.activate = [adjust = dump.adjust] { adjust(1); };
    rows.push_back(std::move(dump));
  }
  for (const auto& mod : mods::Mods()) {
    MenuRow row;
    std::string label = mod.name;
    for (char& c : label) c = char(std::toupper(static_cast<unsigned char>(c)));
    row.label = std::move(label);
    row.value = [loaded = mod.loaded] { return std::string(loaded ? "LOADED" : "NOT LOADED"); };
    rows.push_back(std::move(row));
  }
  auto screen = std::make_unique<MenuScreen>("MODS", std::move(rows));
  std::string body =
      "RELOAD TEXTURES rescans the mods' textures folders and loads every texture again. "
      "DUMP TEXTURES writes each texture the game loads, once, as <hash>.dds";
  if (!services_.texture_dumps_dir.empty()) {
    body += " into " + rex::path_to_utf8(services_.texture_dumps_dir);
  }
  body += "; tools/texture-pack.py builds a pack from them. Mods are chosen with enabled_mods "
          "and load at the next start.";
  screen->set_body(std::move(body));
  return screen;
}

// Cheats act live on the running game and player profile (src/cheats.cpp).
std::unique_ptr<MenuScreen> SettingsPages::CheatDestinations(bool barn_finds) {
  std::vector<MenuRow> rows;
  const auto add_dest = [&](const cheats::NamedDestination& dest) {
    MenuRow tp;
    tp.label = std::string("TELEPORT: ") + std::string(dest.label);
    tp.activate = [pt = dest.point] { (void)cheats::RequestTeleportDestination(pt); };
    rows.push_back(std::move(tp));
    MenuRow gps;
    gps.label = std::string("GPS: ") + std::string(dest.label);
    gps.activate = [pt = dest.point] { (void)cheats::RequestGpsDestination(pt); };
    rows.push_back(std::move(gps));
  };
  if (barn_finds) {
    for (const auto& dest : cheats::kBarnFindLocations) add_dest(dest);
  } else {
    for (const auto& dest : cheats::kSouthernEuropeLandmarks) add_dest(dest);
  }
  return std::make_unique<MenuScreen>(barn_finds ? "BARN FINDS" : "SOUTHERN EUROPE",
                                      std::move(rows));
}

std::unique_ptr<MenuScreen> SettingsPages::Cheats() {
  std::vector<MenuRow> rows;
  rows.push_back(Toggle("LIVE CHEATS", "lavender_cheats"));
  rows.push_back(Toggle("ANY CAR IN ANY EVENT", "lavender_cheat_any_car_events"));
  rows.push_back(Toggle("NO AI CATCH-UP", "lavender_cheat_no_catch_up"));
  rows.push_back(Toggle("FREE CAMERA", "cheat_free_camera"));
  rows.push_back(Toggle("FAST TRAVEL ANYWHERE", "cheat_fast_travel_anywhere"));
  rows.push_back(Toggle("SHOW COLLECTIBLES ON MAP", "cheat_show_collectibles"));
  rows.push_back(Toggle("NO CAR DAMAGE", "cheat_no_damage"));
  rows.push_back(Toggle("ALWAYS CLEAN CAR", "cheat_always_clean"));
  rows.push_back(Toggle("ENDLESS SKILL CHAIN", "cheat_endless_skill_chain"));
  rows.push_back(Toggle("FREEZE AI CARS", "cheat_freeze_ai_cars"));
  rows.push_back(Toggle("FREEZE PLAYER CAR", "cheat_freeze_player_car"));
  std::vector<Choice> times;
  times.push_back({"RUNNING", {{"lavender_cheat_time_of_day", "-1"}}});
  for (const char* hour : {"0", "3", "6", "9", "12", "15", "18", "21"}) {
    const std::string label = std::string(hour[1] ? "" : "0") + hour + ":00";
    times.push_back({label, {{"lavender_cheat_time_of_day", hour}}});
  }
  rows.push_back(Setting("TIME OF DAY", std::move(times)));
  // How long 24 game hours last while the time of day runs; events and
  // scripts that set the time still do.
  rows.push_back(Setting("DAY LENGTH", {{"GAME", {{"lavender_cheat_day_length_minutes", "0"}}},
                                        {"12 MIN", {{"lavender_cheat_day_length_minutes", "12"}}},
                                        {"24 MIN", {{"lavender_cheat_day_length_minutes", "24"}}},
                                        {"48 MIN", {{"lavender_cheat_day_length_minutes", "48"}}},
                                        {"2 H", {{"lavender_cheat_day_length_minutes", "120"}}},
                                        {"6 H", {{"lavender_cheat_day_length_minutes", "360"}}},
                                        {"24 H", {{"lavender_cheat_day_length_minutes", "1440"}}},
                                        {"PC CLOCK", {{"lavender_cheat_day_length_minutes", "-1"}}}}));
  // Vehicle & skill one-shot actions (simulation thread).
  {
    MenuRow row;
    row.label = "REPAIR & WASH CAR";
    row.activate = [] { (void)cheats::RequestVehicleAction(cheats::VehicleAction::kRepairAndWash); };
    rows.push_back(std::move(row));
  }
  {
    MenuRow row;
    row.label = "SPEED BOOST (+25 M/S)";
    row.activate = [] {
      (void)cheats::RequestVehicleAction(cheats::VehicleAction::kSpeedBoost, 25.0f);
    };
    rows.push_back(std::move(row));
  }
  {
    MenuRow row;
    row.label = "FLIP & UNSTICK CAR";
    row.activate = [] { (void)cheats::RequestVehicleAction(cheats::VehicleAction::kFlipUnstick); };
    rows.push_back(std::move(row));
  }
  {
    MenuRow row;
    row.label = "BOOST SKILL CHAIN (+50,000 X5)";
    row.activate = [] { (void)cheats::RequestSkillChainBoost(50'000, 5.0f); };
    rows.push_back(std::move(row));
  }
  {
    MenuRow row;
    row.label = "ADD 50,000 FAME";
    row.activate = [] { (void)cheats::RequestAddFame(50'000u); };
    rows.push_back(std::move(row));
  }
  // Credits change at once, through the title's own setter (LP-2.12).
  for (const auto& [label, amount] : {std::pair{"ADD 10,000 CR", int64_t(10'000)},
                                      std::pair{"ADD 100,000 CR", int64_t(100'000)},
                                      std::pair{"ADD 1,000,000 CR", int64_t(1'000'000)}}) {
    MenuRow row;
    row.label = label;
    row.activate = [amount] { trainer::AddCredits(amount); };
    rows.push_back(std::move(row));
  }
  {
    MenuRow row;
    row.label = "SOUTHERN EUROPE LANDMARKS";
    row.activate = [self = shared_from_this()] {
      self->host_ui_.Push(self->CheatDestinations(false));
    };
    rows.push_back(std::move(row));
  }
  {
    MenuRow row;
    row.label = "BARN FIND LOCATIONS";
    row.activate = [self = shared_from_this()] {
      self->host_ui_.Push(self->CheatDestinations(true));
    };
    rows.push_back(std::move(row));
  }
  {
    MenuRow row;
    row.label = "RESET ALL CHEATS";
    row.activate = [] { cheats::ResetAllCheats(); };
    rows.push_back(std::move(row));
  }
  auto note = [] {
    const auto credits = trainer::Credits();
    std::string text = "CHANGES APPLY LIVE; CAR & CATCH-UP APPLY FROM THE NEXT EVENT";
    if (credits) text += "   CREDITS: " + std::to_string(*credits);
    return text;
  };
  return std::make_unique<MenuScreen>("CHEATS", std::move(rows), std::move(note));
}

std::unique_ptr<MenuScreen> SettingsPages::NativeGraphics() {
  return Graphics();
}

std::unique_ptr<MenuScreen> SettingsPages::Graphics() {
  std::vector<MenuRow> rows;
  const bool native_active = SameValue(Unquote(Saved("lavender_native_renderer")), "native");
  auto screen_ref = std::make_shared<MenuScreen*>(nullptr);
  if (native_active) {
    MenuRow preview_row;
    preview_row.label = "LIVE WORLD PREVIEW";
    preview_row.description =
        "Inspect graphics changes live on the unblurred 3D world. Press Y or Tab anytime to "
        "cycle Split View, Fullscreen Peek (95%+ unobstructed), and Classic Menu.";
    preview_row.value = [self = shared_from_this()] {
      switch (self->live_preview_mode_) {
        case hostui::LivePreviewMode::kSideBySide:
          return std::string("SPLIT VIEW");
        case hostui::LivePreviewMode::kFullscreenPeek:
          return std::string("FULLSCREEN PEEK");
        case hostui::LivePreviewMode::kOff:
          return std::string("OFF");
      }
      return std::string("OFF");
    };
    preview_row.adjust = [self = shared_from_this(), screen_ref](int direction) {
      static constexpr hostui::LivePreviewMode kModes[3] = {
          hostui::LivePreviewMode::kSideBySide,
          hostui::LivePreviewMode::kFullscreenPeek,
          hostui::LivePreviewMode::kOff,
      };
      int idx = 0;
      for (int i = 0; i < 3; ++i) {
        if (kModes[i] == self->live_preview_mode_) {
          idx = i;
          break;
        }
      }
      idx = (idx + direction + 3) % 3;
      self->live_preview_mode_ = kModes[idx];
      if (*screen_ref) {
        (*screen_ref)->set_live_preview_mode(self->live_preview_mode_);
      }
    };
    rows.push_back(std::move(preview_row));
  }
  {
    const size_t r_idx = rows.size();
    MenuRow r_row = Setting(
        "3D RENDERER",
        {{"NATIVE FORZATECH (VULKAN)", {{"lavender_native_renderer", "\"native\""}}},
         {"XENOS (RETAIL)", {{"lavender_native_renderer", "\"xenos\""}}}});
    auto base_adjust = std::move(r_row.adjust);
    r_row.adjust = [self = shared_from_this(), base = std::move(base_adjust), r_idx](int dir) {
      base(dir);
      auto next = self->Graphics();
      bool focused = false;
      for (size_t i = 0; i < next->rows().size(); ++i) {
        if (next->rows()[i].label == "3D RENDERER") {
          next->SetFocus(i);
          focused = true;
          break;
        }
      }
      if (!focused && !next->rows().empty()) {
        next->SetFocus(std::min(r_idx, next->rows().size() - 1));
      }
      self->host_ui_.ReplaceTop(std::move(next));
    };
    rows.push_back(std::move(r_row));
  }
  if (native_active) {
    // 1. Recommended HardwareProfile one-click reset.
    if (services_.recommended_preset) {
      const auto rec = services_.recommended_preset();
      const size_t rec_idx = rows.size();
      MenuRow rec_row;
      rec_row.label = "RECOMMENDED PRESET";
      rec_row.value = [label = std::string(rec.tier_label)] { return "APPLY " + label; };
      rec_row.activate = [self = shared_from_this(), rec, rec_idx] {
        lavender_shift::platform::ApplyHardwarePresetNow(rec, self->config_);
        auto next = self->Graphics();
        next->SetFocus(rec_idx);
        self->host_ui_.ReplaceTop(std::move(next));
      };
      rows.push_back(std::move(rec_row));
    }

    // 2. Target Resolution & Aspect Ratio.
    rows.push_back(Setting(
        "TARGET RESOLUTION",
        {{"MONITOR NATIVE",
          {{"lavender_native_target_width", "0"}, {"lavender_native_target_height", "0"}}},
         {"1280 X 720 (720P)",
          {{"lavender_native_target_width", "1280"}, {"lavender_native_target_height", "720"}}},
         {"1920 X 1080 (1080P)",
          {{"lavender_native_target_width", "1920"}, {"lavender_native_target_height", "1080"}}},
         {"2560 X 1440 (1440P)",
          {{"lavender_native_target_width", "2560"}, {"lavender_native_target_height", "1440"}}},
         {"3840 X 2160 (4K)",
          {{"lavender_native_target_width", "3840"}, {"lavender_native_target_height", "2160"}}}}));
    rows.push_back(Setting("ASPECT RATIO",
                           {{"AUTO", {{"lavender_native_aspect", "\"auto\""}}},
                            {"16:9", {{"lavender_native_aspect", "\"16:9\""}}},
                            {"16:10", {{"lavender_native_aspect", "\"16:10\""}}},
                            {"21:9", {{"lavender_native_aspect", "\"21:9\""}}},
                            {"32:9", {{"lavender_native_aspect", "\"32:9\""}}}}));

    // 3. Unified Runtime-Detected Upscaler + Quality + Render Scale + Sharpening.
    const std::string saved_eff = Unquote(Saved("present_effect"));
    const bool temporal_aa_active =
        IsTemporalEffect(saved_eff) && TemporalUpscalerAvailable(saved_eff);
    const std::string managed_label =
        temporal_aa_active ? ("MANAGED BY " + TemporalUpscalerLabel(saved_eff)) : std::string();
    {
      std::vector<Choice> upscaler_choices = {{"OFF (BILINEAR)", {{"present_effect", "\"bilinear\""}}},
                                              {"CAS", {{"present_effect", "\"cas\""}}},
                                              {"FSR 1", {{"present_effect", "\"fsr\""}}}};
      std::vector<rex::ui::UpscalerInfo> upscalers =
          services_.upscalers ? services_.upscalers() : std::vector<rex::ui::UpscalerInfo>{};
      std::stable_sort(upscalers.begin(), upscalers.end(),
                       [](const auto& a, const auto& b) { return a.id < b.id; });
      for (const auto& info : upscalers) {
        if (info.kind != rex::ui::UpscalerKind::kTemporal ||
            (!info.available && !SameValue(saved_eff, info.id))) {
          continue;
        }
        std::string label = TemporalUpscalerLabel(info.id);
        if (!info.available) label += " (UNAVAILABLE)";
        upscaler_choices.push_back({label, {{"present_effect", "\"" + info.id + "\""}}});
      }
      const size_t up_idx = rows.size();
      MenuRow up_row = Setting("UPSCALER", std::move(upscaler_choices));
      auto base_adjust = std::move(up_row.adjust);
      up_row.adjust = [self = shared_from_this(), base = std::move(base_adjust), up_idx](int dir) {
        base(dir);
        auto next = self->Graphics();
        next->SetFocus(up_idx);
        self->host_ui_.ReplaceTop(std::move(next));
      };
      rows.push_back(std::move(up_row));
    }
    if (temporal_aa_active) {
      const size_t qm_idx = rows.size();
      MenuRow qm_row =
          Setting("UPSCALER QUALITY",
                  {{"NATIVE AA (100%)", {{"present_fsr_quality_mode", "\"nativeaa\""}}},
                   {"QUALITY (67%)", {{"present_fsr_quality_mode", "\"quality\""}}},
                   {"BALANCED (59%)", {{"present_fsr_quality_mode", "\"balanced\""}}},
                   {"PERFORMANCE (50%)", {{"present_fsr_quality_mode", "\"performance\""}}},
                   {"ULTRA PERF (33%)", {{"present_fsr_quality_mode", "\"ultra_performance\""}}},
                   {"CUSTOM %", {{"present_fsr_quality_mode", "\"auto\""}}}});
      auto base_adjust = std::move(qm_row.adjust);
      qm_row.adjust = [self = shared_from_this(), base = std::move(base_adjust), qm_idx](int dir) {
        base(dir);
        auto next = self->Graphics();
        next->SetFocus(qm_idx);
        self->host_ui_.ReplaceTop(std::move(next));
      };
      rows.push_back(std::move(qm_row));
    }
    if (!temporal_aa_active || SameValue(Unquote(Saved("present_fsr_quality_mode")), "auto")) {
      std::vector<Choice> pcts;
      for (int p : {50, 67, 75, 85, 100, 125, 150}) {
        pcts.push_back(
            {std::to_string(p) + "%", {{"lavender_native_render_scale_pct", std::to_string(p)}}});
      }
      rows.push_back(Setting("RENDER SCALE", std::move(pcts)));
    }
    if (SameValue(saved_eff, "dlss") && TemporalUpscalerAvailable("dlss")) {
      rows.push_back(Setting("DLSS PRESET",
                             {{"AUTO (DLSS 4.5)", {{"present_dlss_preset", "\"auto\""}}},
                              {"K (GEN-1 FAST)", {{"present_dlss_preset", "\"k\""}}},
                              {"M (GEN-2 PERF)", {{"present_dlss_preset", "\"m\""}}},
                              {"L (GEN-2 ULTRA)", {{"present_dlss_preset", "\"l\""}}},
                              {"J", {{"present_dlss_preset", "\"j\""}}},
                              {"DRIVER DEFAULT", {{"present_dlss_preset", "\"default\""}}}}));
    }
    if (!saved_eff.empty() && !SameValue(saved_eff, "bilinear")) {
      rows.push_back(Setting("SHARPENING",
                             {{"OFF", {{"present_fsr_sharpness_reduction", "2.0"}}},
                              {"LOW", {{"present_fsr_sharpness_reduction", "1.0"}}},
                              {"MEDIUM", {{"present_fsr_sharpness_reduction", "0.5"}}},
                              {"HIGH", {{"present_fsr_sharpness_reduction", "0.2"}}},
                              {"MAX", {{"present_fsr_sharpness_reduction", "0.0"}}}}));
    }

    // 4. Runtime-Detected Frame Generation (FSR3 / DLSS / MVFG / LSFG).
#if defined(_WIN32) || defined(__linux__) || defined(__ANDROID__)
    if (services_.frame_generators) {
      std::vector<Choice> generators = {{"OFF", {{"present_frame_generation", "\"off\""}}}};
      const std::string saved_fg = Unquote(Saved("present_frame_generation"));
      for (const rex::ui::UpscalerInfo& info : services_.frame_generators()) {
        if (info.available || SameValue(saved_fg, info.id)) {
          std::string label = FrameGeneratorLabel(info.id);
          if (!info.available) label += " (UNAVAILABLE)";
          generators.push_back(
              {std::move(label), {{"present_frame_generation", "\"" + info.id + "\""}}});
        }
      }
      if (generators.size() > 1) {
        const size_t fg_idx = rows.size();
        MenuRow fg_row = Setting("FRAME GENERATION", std::move(generators));
        auto base_adjust = std::move(fg_row.adjust);
        fg_row.adjust = [self = shared_from_this(), base = std::move(base_adjust), fg_idx](int dir) {
          base(dir);
          auto next = self->Graphics();
          next->SetFocus(fg_idx);
          self->host_ui_.ReplaceTop(std::move(next));
        };
        rows.push_back(std::move(fg_row));
      }
      if (SameValue(saved_fg, "lsfg") && FrameGeneratorAvailable("lsfg")) {
        rows.push_back(Setting("LSFG MODE",
                               {{"QUALITY", {{"present_lsfg_performance", "false"}}},
                                {"PERFORMANCE", {{"present_lsfg_performance", "true"}}}}));
        rows.push_back(Setting("LSFG FLOW SCALE",
                               {{"50% (FAST)", {{"present_lsfg_flow_scale", "0.5"}}},
                                {"75% (BALANCED)", {{"present_lsfg_flow_scale", "0.75"}}},
                                {"100% (NATIVE)", {{"present_lsfg_flow_scale", "1.0"}}}}));
      }
    }
#endif

    // 5. Quality Preset (300 ms debounced in forzatech_bridge.cpp).
    namespace ft_policy = lavender_shift::native_renderer::forzatech_bridge;
#if defined(__ANDROID__)
    constexpr bool kMobile = true;
#else
    constexpr bool kMobile = false;
#endif
    auto focus_by_label = [](MenuScreen& screen, std::string_view label, size_t fallback_idx) {
      const auto& screen_rows = screen.rows();
      for (size_t i = 0; i < screen_rows.size(); ++i) {
        if (screen_rows[i].label == label) {
          screen.SetFocus(i);
          return;
        }
      }
      if (!screen_rows.empty()) {
        screen.SetFocus(std::min(fallback_idx, screen_rows.size() - 1));
      }
    };
    auto set_both = [this](const char* key, const char* literal) {
      config_.Set(key, literal);
      rex::cvar::SetFlagByName(key, Unquote(literal));
    };
    auto seed_custom_from = [set_both](const std::string& prev_q) {
      const int pq = ft_policy::ParseQualityPresetInt(prev_q, 4);
      for (const auto& [key, literal] : ft_policy::SeedCustomSettingsFromPreset(pq, kMobile)) {
        set_both(key, literal);
      }
    };
    {
      const size_t q_idx = rows.size();
      MenuRow q_row = Setting("QUALITY PRESET",
                              {{"RETAIL PURE", {{"lavender_native_renderer_quality", "4"}}},
                               {"RETAIL NEXT-GEN", {{"lavender_native_renderer_quality", "7"}}},
                               {"LOW", {{"lavender_native_renderer_quality", "0"}}},
                               {"MEDIUM", {{"lavender_native_renderer_quality", "1"}}},
                               {"HIGH", {{"lavender_native_renderer_quality", "2"}}},
                               {"ULTRA", {{"lavender_native_renderer_quality", "3"}}},
                               {"NEXT-GEN", {{"lavender_native_renderer_quality", "6"}}},
                               {"CUSTOM", {{"lavender_native_renderer_quality", "5"}}}});
      q_row.description =
          "Master rendering preset. RETAIL PURE isolates 100% Xbox 360 retail shading with all "
          "Next-Gen shaders & XB1 assets OFF. NEXT-GEN and RETAIL NEXT-GEN activate all XB1 "
          "upgrades. Adjusting any individual Next-Gen shader toggle auto-seeds CUSTOM.";
      auto base_adjust = std::move(q_row.adjust);
      q_row.adjust = [self = shared_from_this(), base = std::move(base_adjust), seed_custom_from,
                      set_both, focus_by_label, q_idx](int dir) {
        const std::string prev_q = Unquote(self->Saved("lavender_native_renderer_quality"));
        base(dir);
        const std::string new_q = Unquote(self->Saved("lavender_native_renderer_quality"));
        if (new_q == "5" && prev_q != "5") {
          seed_custom_from(prev_q);
          self->Save();
        } else if ((new_q == "6" || new_q == "7") && prev_q != "6" && prev_q != "7") {
          for (const char* xb1_key : ft_policy::kXb1AssetCvars) {
            set_both(xb1_key, "true");
          }
          self->Save();
        }
        auto next = self->Graphics();
        focus_by_label(*next, "QUALITY PRESET", q_idx);
        self->host_ui_.ReplaceTop(std::move(next));
      };
      rows.push_back(std::move(q_row));
    }

    // 5b. All 17 Individual Next-Gen Graphics & XB1 HD Asset Pack Toggles (always visible under
    //     Native ForzaTech; displays true effective preset values on non-Custom presets and
    //     auto-seeds CUSTOM seamlessly when overriding a shader/AO tier or enabling from q=0..4).
    for (const ft_policy::NextGenToggleSpec& spec : ft_policy::NextGenToggleCatalog()) {
      const auto* flag = rex::cvar::GetFlagInfo(spec.cvar);
      if (!flag) {
        REXLOG_WARN("Settings: {} offers unknown setting {}", spec.label, spec.cvar);
      } else if (flag->lifecycle != rex::cvar::Lifecycle::kHotReload) {
        REXLOG_WARN("Settings: {} sets {}, which does not apply live", spec.label, spec.cvar);
      }
      const size_t row_idx = rows.size();
      MenuRow row;
      row.label = spec.label;
      row.description = spec.description;
      row.value = [this, &spec] {
        std::string q_str = Live("lavender_native_renderer_quality");
        if (q_str.empty()) q_str = Unquote(Saved("lavender_native_renderer_quality"));
        const int cur_q = ft_policy::ParseQualityPresetInt(q_str, 4);
        std::string live_val = Live(spec.cvar);
        if (live_val.empty()) live_val = Unquote(Saved(spec.cvar));
        return ft_policy::EffectiveNextGenToggleLabel(spec, cur_q, kMobile, live_val);
      };
      row.adjust = [self = shared_from_this(), &spec, set_both, focus_by_label, row_idx](int dir) {
        auto get_live = [self](const char* key) -> std::string {
          std::string v = Live(key);
          if (v.empty()) v = Unquote(self->Saved(key));
          return v;
        };
        const ft_policy::NextGenToggleStepResult step =
            ft_policy::ApplyNextGenToggleAdjust(spec, dir, kMobile, get_live, set_both);
        std::string values = std::string(spec.cvar) + "=" + step.chosen_literal;
        if (step.switched_to_custom) {
          values += " lavender_native_renderer_quality=5";
        }
        diagnostics::RecordEvent("settings.changed", {{"row", spec.label},
                                                      {"choice", step.chosen_label},
                                                      {"values", values}});
        self->Save();
        if (step.switched_to_custom) {
          auto next = self->Graphics();
          focus_by_label(*next, spec.label, row_idx);
          self->host_ui_.ReplaceTop(std::move(next));
        }
      };
      rows.push_back(std::move(row));
    }

    // 6. Smart AA Coupling (lock MSAA + Post-Process AA while temporal upscaler owns AA).
    if (temporal_aa_active) {
      MenuRow msaa_locked;
      msaa_locked.label = "MSAA";
      msaa_locked.value = [managed_label] { return managed_label; };
      msaa_locked.enabled = [] { return false; };
      rows.push_back(std::move(msaa_locked));

      MenuRow ppaa_locked;
      ppaa_locked.label = "POST-PROCESS AA";
      ppaa_locked.value = [managed_label] { return managed_label; };
      ppaa_locked.enabled = [] { return false; };
      rows.push_back(std::move(ppaa_locked));
    } else {
      rows.push_back(Setting("MSAA",
                             {{"OFF (1X)", {{"lavender_native_renderer_msaa", "1"}}},
                              {"2X", {{"lavender_native_renderer_msaa", "2"}}},
                              {"4X", {{"lavender_native_renderer_msaa", "4"}}}}));
      rows.push_back(Setting("POST-PROCESS AA",
                             {{"OFF", {{"swap_post_effect", "\"none\""}}},
                              {"FXAA", {{"swap_post_effect", "\"fxaa\""}}},
                              {"FXAA EXTREME", {{"swap_post_effect", "\"fxaa_extreme\""}}},
                              {"SMAA 1X", {{"swap_post_effect", "\"smaa\""}}}}));
    }

    rows.push_back(Setting("ANISOTROPIC FILTERING",
                           {{"1X", {{"lavender_native_anisotropy", "1"}}},
                            {"2X", {{"lavender_native_anisotropy", "2"}}},
                            {"4X", {{"lavender_native_anisotropy", "4"}}},
                            {"8X", {{"lavender_native_anisotropy", "8"}}},
                            {"16X", {{"lavender_native_anisotropy", "16"}}}}));
    rows.push_back(Setting("SHADOW RESOLUTION",
                           {{"OFF", {{"lavender_native_renderer_shadow_size", "0"}}},
                            {"1024", {{"lavender_native_renderer_shadow_size", "1024"}}},
                            {"2048", {{"lavender_native_renderer_shadow_size", "2048"}}},
                            {"4096", {{"lavender_native_renderer_shadow_size", "4096"}}}}));
    rows.push_back(Setting("SHADOW CASCADES",
                           {{"2", {{"lavender_native_renderer_shadow_cascades", "2"}}},
                            {"3", {{"lavender_native_renderer_shadow_cascades", "3"}}}}));
    rows.push_back(Toggle("BLOOM", "lavender_native_bloom"));
    rows.push_back(Toggle("DEPTH OF FIELD", "lavender_native_dof"));
    {
      MenuRow tm_row = Setting("TONEMAPPER",
                               {{"HABLE (RETAIL)", {{"lavender_native_tonemapper", "0"}}},
                                {"AGX", {{"lavender_native_tonemapper", "1"}}},
                                {"GT FILMIC", {{"lavender_native_tonemapper", "2"}}},
                                {"PBR NEUTRAL", {{"lavender_native_tonemapper", "3"}}}});
      tm_row.description =
          "HDR display tonemapper curve (live on all non-Retail Native presets; locked to HABLE "
          "(RETAIL) on Retail Pure).";
      auto base_adjust = std::move(tm_row.adjust);
      tm_row.enabled = [this] {
        std::string q_str = Live("lavender_native_renderer_quality");
        if (q_str.empty()) q_str = Unquote(Saved("lavender_native_renderer_quality"));
        return !ft_policy::IsNonRetailOverrideLocked(ft_policy::ParseQualityPresetInt(q_str, 4));
      };
      tm_row.value = [this] {
        std::string q_str = Live("lavender_native_renderer_quality");
        if (q_str.empty()) q_str = Unquote(Saved("lavender_native_renderer_quality"));
        const int cur_q = ft_policy::ParseQualityPresetInt(q_str, 4);
        std::string live_val = Live("lavender_native_tonemapper");
        if (live_val.empty()) live_val = Unquote(Saved("lavender_native_tonemapper"));
        return ft_policy::EffectiveTonemapperLabel(cur_q, live_val);
      };
      tm_row.adjust = [this, base = std::move(base_adjust)](int dir) {
        std::string q_str = Live("lavender_native_renderer_quality");
        if (q_str.empty()) q_str = Unquote(Saved("lavender_native_renderer_quality"));
        if (ft_policy::IsNonRetailOverrideLocked(ft_policy::ParseQualityPresetInt(q_str, 4))) {
          return;
        }
        base(dir);
      };
      rows.push_back(std::move(tm_row));
    }
    {
      MenuRow ml_row = Setting("MAX LOD",
                               {{"OFF", {{"lavender_native_max_lod", "false"}}},
                                {"ON", {{"lavender_native_max_lod", "true"}}}});
      ml_row.description =
          "Force maximum LOD0 meshes, mip-0 textures, and extended distant hillside/foliage "
          "reach (live on all non-Retail Native presets; locked OFF on Retail Pure).";
      auto base_adjust = std::move(ml_row.adjust);
      ml_row.enabled = [this] {
        std::string q_str = Live("lavender_native_renderer_quality");
        if (q_str.empty()) q_str = Unquote(Saved("lavender_native_renderer_quality"));
        return !ft_policy::IsNonRetailOverrideLocked(ft_policy::ParseQualityPresetInt(q_str, 4));
      };
      ml_row.value = [this] {
        std::string q_str = Live("lavender_native_renderer_quality");
        if (q_str.empty()) q_str = Unquote(Saved("lavender_native_renderer_quality"));
        const int cur_q = ft_policy::ParseQualityPresetInt(q_str, 4);
        std::string live_val = Live("lavender_native_max_lod");
        if (live_val.empty()) live_val = Unquote(Saved("lavender_native_max_lod"));
        return ft_policy::EffectiveMaxLodLabel(cur_q, live_val);
      };
      ml_row.adjust = [this, base = std::move(base_adjust)](int dir) {
        std::string q_str = Live("lavender_native_renderer_quality");
        if (q_str.empty()) q_str = Unquote(Saved("lavender_native_renderer_quality"));
        if (ft_policy::IsNonRetailOverrideLocked(ft_policy::ParseQualityPresetInt(q_str, 4))) {
          return;
        }
        base(dir);
      };
      rows.push_back(std::move(ml_row));
    }
#if !defined(__ANDROID__)
    rows.push_back(Setting("RAY TRACING",
                           {{"OFF", {{"lavender_native_renderer_rt", "0"}}},
                            {"HYBRID", {{"lavender_native_renderer_rt", "1"}}},
                            {"PATH TRACE", {{"lavender_native_renderer_rt", "2"}}}}));
#endif
    if (SameValue(Unquote(Saved("lavender_native_renderer_quality")), "5")) {
      auto add_custom = [&](const char* label, std::vector<Choice> choices) {
        for (auto& c : choices) {
          c.values.push_back({"lavender_native_renderer_quality", "5"});
        }
        rows.push_back(Setting(label, std::move(choices)));
      };
      add_custom("CONTACT SHADOWS",
                 {{"OFF", {{"lavender_native_contact_shadows", "false"}}},
                  {"ON", {{"lavender_native_contact_shadows", "true"}}}});
      add_custom("SCREEN-SPACE REFLECTIONS",
                 {{"OFF", {{"lavender_native_ssr", "0"}}},
                  {"LOW", {{"lavender_native_ssr", "1"}}},
                  {"HIGH", {{"lavender_native_ssr", "2"}}}});
      add_custom("VOLUMETRIC FOG",
                 {{"OFF", {{"lavender_native_volumetric_fog", "0"}}},
                  {"LOW", {{"lavender_native_volumetric_fog", "1"}}},
                  {"HIGH", {{"lavender_native_volumetric_fog", "2"}}}});
      add_custom("VELOCITY MOTION BLUR",
                 {{"OFF", {{"lavender_native_velocity_blur", "0"}}},
                  {"LOW", {{"lavender_native_velocity_blur", "1"}}},
                  {"HIGH", {{"lavender_native_velocity_blur", "2"}}}});
      add_custom("VARIABLE RATE SHADING",
                 {{"OFF", {{"lavender_native_vrs", "false"}}},
                  {"ON (2X2 PERIPHERAL)", {{"lavender_native_vrs", "true"}}}});
      add_custom("SOFT SHADOWS (PCSS)",
                 {{"OFF", {{"lavender_native_shadow_pcss", "false"}}},
                  {"ON", {{"lavender_native_shadow_pcss", "true"}}}});
      add_custom("SHADOW DISTANCE",
                 {{"DEFAULT", {{"lavender_native_shadow_distance", "0"}}},
                  {"FAR", {{"lavender_native_shadow_distance", "1"}}},
                  {"ULTRA", {{"lavender_native_shadow_distance", "2"}}}});
      add_custom("MODEL LOD",
                 {{"LOW", {{"lavender_native_model_lod", "0"}}},
                  {"MEDIUM", {{"lavender_native_model_lod", "1"}}},
                  {"HIGH", {{"lavender_native_model_lod", "2"}}},
                  {"ULTRA", {{"lavender_native_model_lod", "3"}}}});
      add_custom("DRAW DISTANCE",
                 {{"LOW", {{"lavender_native_draw_distance", "0"}}},
                  {"MEDIUM", {{"lavender_native_draw_distance", "1"}}},
                  {"HIGH", {{"lavender_native_draw_distance", "2"}}},
                  {"ULTRA", {{"lavender_native_draw_distance", "3"}}}});
      add_custom("TEXTURE RESOLUTION CAP",
                 {{"FULL", {{"lavender_native_texture_cap", "0"}}},
                  {"2048", {{"lavender_native_texture_cap", "1"}}},
                  {"1024", {{"lavender_native_texture_cap", "2"}}},
                  {"512", {{"lavender_native_texture_cap", "3"}}}});
      add_custom("CAR DETAIL",
                 {{"DEFAULT", {{"lavender_native_car_detail", "false"}}},
                  {"ULTRA", {{"lavender_native_car_detail", "true"}}}});
      add_custom("HEX TILING",
                 {{"OFF", {{"lavender_native_hex_tiling", "false"}}},
                  {"ON", {{"lavender_native_hex_tiling", "true"}}}});
    }
    rows.push_back(Setting("BYPASS STAGE",
                           {{"STAGE 1 (GPU SKIP)", {{"lavender_native_renderer_bypass_stage", "1"}}},
                            {"STAGE 2 (+CMDBUF)", {{"lavender_native_renderer_bypass_stage", "2"}}},
                            {"STAGE 3 (+DIRECT DRAW, RETAIL HUD)",
                             {{"lavender_native_renderer_bypass_stage", "3"}}},
                            {"STAGE 4 (NATIVE HUD)",
                             {{"lavender_native_renderer_bypass_stage", "4"}}}}));
    rows.push_back(Setting("COMPARE MODE",
                           {{"OFF", {{"lavender_native_renderer_compare", "0"}}},
                            {"SPLIT (XENOS | NATIVE)", {{"lavender_native_renderer_compare", "1"}}},
                            {"DIFF HEATMAP", {{"lavender_native_renderer_compare", "2"}}},
                            {"SIDE BY SIDE", {{"lavender_native_renderer_compare", "3"}}},
                            {"HUD LOCKSTEP DIFF", {{"lavender_native_renderer_compare", "4"}}},
                            {"HUD SIDE BY SIDE", {{"lavender_native_renderer_compare", "5"}}}}));
    rows.push_back(Toggle("NATIVE WMV9 FMV", "lavender_native_fmv"));
    auto screen = std::make_unique<MenuScreen>("GRAPHICS", std::move(rows));
    *screen_ref = screen.get();
    screen->set_live_preview_supported(true);
    screen->set_live_preview_mode(live_preview_mode_);
    screen->set_on_live_preview_changed(
        [self = shared_from_this()](hostui::LivePreviewMode mode) {
          self->live_preview_mode_ = mode;
        });
    screen->set_live_stats([] {
      return lavender_shift::native_renderer::forzatech_bridge::FormatLivePreviewStats();
    });
    return screen;
  }
  // Legacy Xenos graphics controls (shown when 3D RENDERER == XENOS).
  // Presets leave the frame rate alone (DISPLAY > FRAME RATE), but for
  // CONSOLE, which also runs the console's 30.
  const auto preset = [](const char* scale, const char* effect, const char* msaa_off,
                         std::vector<std::pair<std::string, std::string>> extra = {}) {
    std::vector<std::pair<std::string, std::string>> values = {
        {"draw_resolution_scale_x", scale},
        {"draw_resolution_scale_y", scale},
        {"present_effect", effect},
        {"fh1_msaa_single_sample", msaa_off},
        {"fh1_msaa_2x", "false"},
        {"vulkan_texture_max_size", "0"}};
    for (auto& [name, value] : extra) {
      const auto it = std::find_if(values.begin(), values.end(),
                                   [&](const auto& setting) { return setting.first == name; });
      if (it != values.end()) {
        it->second = value;
      } else {
        values.emplace_back(name, value);
      }
    }
    return values;
  };
  std::vector<std::pair<std::string, std::string>> cheapest = {
      {"anisotropic_override", "-1"},
      {"swap_post_effect", "\"none\""},
      {"swap_morphological_aa", "false"}};
  std::vector<std::pair<std::string, std::string>> console = {{"lavender_frame_rate", "\"30\""}};
  std::vector<std::pair<std::string, std::string>> full_math;
#if defined(_WIN32)
  // Pixel shader translation for weak GPUs (texture signs as specialization
  // constants, fast pixel math, implicit LOD for 2D fetches), from the next
  // start. On blindvac's Intel UHD 620 it cut Pinyon Shift's GPU frame 26-32 %
  // with no visible change (its LOW_SPEC_BACKLOG LS-6.6), and FH2 there:
  // docs/PINYON_PARITY.md LP-1.15. The other presets set the SDK's Windows
  // defaults back; Android keeps its own (on).
  for (const char* name :
       {"spirv_specialize_texture_signs", "spirv_fast_pixel_math", "spirv_implicit_lod_2d"}) {
    cheapest.emplace_back(name, "true");
    console.emplace_back(name, "false");
    full_math.emplace_back(name, "false");
  }
#endif
  rows.push_back(Setting("GRAPHICS PRESET",
                         {{"CONSOLE", preset("1", "\"bilinear\"", "false", console)},
                          {"LOW-SPEC", preset("1", "\"bilinear\"", "true", cheapest)},
                          {"PERFORMANCE", preset("1", "\"fsr\"", "false", full_math)},
                          {"QUALITY", preset("2", "\"bilinear\"", "false", full_math)}}));
  {
    std::vector<Choice> scales;
    for (int scale = 1; scale <= 4; ++scale) {
      const std::string value = std::to_string(scale);
      scales.push_back({value + "X", {{"draw_resolution_scale_x", value},
                                      {"draw_resolution_scale_y", value}}});
    }
    rows.push_back(Setting("RESOLUTION SCALE", std::move(scales)));
  }
  // The game's 4x MSAA; 2X keeps two samples of each pixel's four.
  rows.push_back(Setting("MSAA", {{"4X", {{"fh1_msaa_single_sample", "false"},
                                          {"fh1_msaa_2x", "false"}}},
                                  {"2X", {{"fh1_msaa_single_sample", "false"},
                                          {"fh1_msaa_2x", "true"}}},
                                  {"OFF", {{"fh1_msaa_single_sample", "true"},
                                           {"fh1_msaa_2x", "false"}}}}));
  // anisotropic_override holds the Xenos filter: 3, 4 and 5 are 4x, 8x and
  // 16x; -1 keeps what each texture asks for.
  rows.push_back(Setting("ANISOTROPIC FILTERING",
                         {{"GAME", {{"anisotropic_override", "-1"}}},
                          {"4X", {{"anisotropic_override", "3"}}},
                          {"8X", {{"anisotropic_override", "4"}}},
                          {"16X", {{"anisotropic_override", "5"}}}}));
  rows.push_back(Toggle("TRILINEAR FILTERING", "force_trilinear_filtering"));
  rows.push_back(Setting("TEXTURE DETAIL",
                         {{"SOFT", {{"texture_mip_lod_bias", "0.5"}}},
                          {"DEFAULT", {{"texture_mip_lod_bias", "0.0"}}},
                          {"SHARP", {{"texture_mip_lod_bias", "-0.5"}}},
                          {"SHARPEST", {{"texture_mip_lod_bias", "-1.0"}}}}));
  // Larger mipmapped textures start at the first level that fits.
  rows.push_back(Setting("TEXTURE SIZE", {{"FULL", {{"vulkan_texture_max_size", "0"}}},
                                         {"1024", {{"vulkan_texture_max_size", "1024"}}},
                                         {"512", {{"vulkan_texture_max_size", "512"}}},
                                         {"256", {{"vulkan_texture_max_size", "256"}}}}));
  // MLAA: ShiftGlue's morphological AA at swap (issue #5 SR-19), crisper
  // than FXAA on long edges.
  rows.push_back(Setting("POST-PROCESS AA",
                         {{"OFF", {{"swap_post_effect", "\"none\""},
                                   {"swap_morphological_aa", "false"}}},
                          {"FXAA", {{"swap_post_effect", "\"fxaa\""},
                                    {"swap_morphological_aa", "false"}}},
                          {"FXAA EXTREME", {{"swap_post_effect", "\"fxaa_extreme\""},
                                            {"swap_morphological_aa", "false"}}},
                          {"MLAA", {{"swap_post_effect", "\"none\""},
                                    {"swap_morphological_aa", "true"}}}}));
  rows.push_back(Toggle("AA ON THE HUD", "swap_post_effect_scene_only", true));
  // How often the HUD and the rest of the interface update
  // (src/guest_native/ui_update.cpp): HALF runs the interface's update on
  // every other frame; the minimap still draws every frame.
  rows.push_back(Setting("HUD UPDATES", {{"FULL", {{"lavender_ui_update_interval", "1"}}},
                                         {"HALF", {{"lavender_ui_update_interval", "2"}}}}));
  // FH2 has no ambient occlusion pass; ShiftGlue adds one at swap from the
  // scene depth (SR-3 in docs/SHADER_REPLACEMENT_RESEARCH.md).
  rows.push_back(Setting("AMBIENT OCCLUSION",
                         {{"OFF", {{"swap_ambient_occlusion", "false"}}},
                          {"LOW", {{"swap_ambient_occlusion", "true"},
                                   {"swap_ambient_occlusion_strength", "40"}}},
                          {"MEDIUM", {{"swap_ambient_occlusion", "true"},
                                      {"swap_ambient_occlusion_strength", "70"}}},
                          {"HIGH", {{"swap_ambient_occlusion", "true"},
                                    {"swap_ambient_occlusion_strength", "100"}}}}));
  // How far it looks for what occludes a pixel; it fades out from 80 to 200
  // radii away.
  {
    MenuRow radius = Setting("AO RADIUS", {{"0.5 M", {{"swap_ambient_occlusion_radius", "0.5"}}},
                                           {"1 M", {{"swap_ambient_occlusion_radius", "1.0"}}},
                                           {"1.5 M", {{"swap_ambient_occlusion_radius", "1.5"}}},
                                           {"2 M", {{"swap_ambient_occlusion_radius", "2.0"}}}});
    radius.enabled = [] { return SameValue(Live("swap_ambient_occlusion"), "true"); };
    rows.push_back(std::move(radius));
  }
  // A .cube colour LUT from <user>/luts on the scene at swap; the HUD keeps
  // its colours (Pinyon Shift's rows).
  {
    std::vector<Choice> luts = {{"OFF", {{"scene_lut_path", "\"\""}}}};
    std::vector<std::filesystem::path> files;
    if (!services_.luts_dir.empty()) {
      std::error_code error;
      for (auto it = std::filesystem::directory_iterator(services_.luts_dir, error);
           !error && it != std::filesystem::directory_iterator(); it.increment(error)) {
        std::string extension = rex::path_to_utf8(it->path().extension());
        std::transform(extension.begin(), extension.end(), extension.begin(),
                       [](unsigned char c) { return char(std::tolower(c)); });
        if (it->is_regular_file(error) && extension == ".cube") files.push_back(it->path());
      }
    }
    std::sort(files.begin(), files.end());
    for (const auto& file : files) {
      // UTF-8 throughout: path::string() throws on Windows for a name the
      // ANSI code page can't hold.
      std::string path = rex::path_to_utf8(file);
      std::replace(path.begin(), path.end(), '\\', '/');
      luts.push_back({Upper(rex::path_to_utf8(file.stem())),
                      {{"scene_lut_path", config::Quote(path)}}});
    }
    const bool any = luts.size() > 1 || !Unquote(Live("scene_lut_path")).empty();
    if (any) {
      rows.push_back(Setting("COLOUR LUT", std::move(luts)));
      std::vector<Choice> strengths;
      for (int strength : {25, 50, 75, 100}) {
        strengths.push_back({std::to_string(strength) + "%",
                             {{"scene_lut_strength", std::to_string(strength)}}});
      }
      MenuRow strength = Setting("LUT STRENGTH", std::move(strengths));
      strength.enabled = [] { return !Unquote(Live("scene_lut_path")).empty(); };
      rows.push_back(std::move(strength));
    }
  }
  // FH2's own post effects, set in its code (src/graphics_hooks.cpp). Bloom
  // and motion blur scale what the game sets, 100% being its own.
  const auto strength = [](const char* off_name, const char* strength_name) {
    std::vector<Choice> choices = {{"OFF", {{off_name, "true"}}}};
    for (const char* value : {"0.25", "0.5", "0.75", "1.0", "1.5", "2.0"}) {
      const int percent = int(std::lround(std::stod(value) * 100));
      choices.push_back(
          {std::to_string(percent) + "%", {{off_name, "false"}, {strength_name, value}}});
    }
    return choices;
  };
  rows.push_back(Setting("BLOOM", strength("disable_bloom", "lavender_bloom_strength")));
  rows.push_back(
      Setting("MOTION BLUR", strength("disable_motion_blur", "lavender_motion_blur_strength")));
  rows.push_back(Toggle("DEPTH OF FIELD", "disable_depth_of_field", true));
  // Through FH2's render scenarios (src/render_settings.cpp).
  rows.push_back(Toggle("SHADOWS", "lavender_shadows"));
  rows.push_back(Setting("REFLECTION UPDATES", {{"FULL", {{"lavender_env_map_rate", "1.0"}}},
                                                {"HALF", {{"lavender_env_map_rate", "0.5"}}},
                                                {"QUARTER", {{"lavender_env_map_rate", "0.25"}}}}));
#if !defined(__ANDROID__)
  // Model LODs and the procedural models' far limits (vegetation, crowds,
  // props), through native scene culling (src/guest_native/scene_cull.cpp),
  // which costs some CPU; issue #5 SR-20. SHORT draws less.
  rows.push_back(Setting("DRAW DISTANCE",
                         {{"DEFAULT", {{"lavender_native_scene_cull", "false"},
                                       {"lavender_lod_distance_scale", "1.0"}}},
                          {"SHORT", {{"lavender_native_scene_cull", "true"},
                                     {"lavender_lod_distance_scale", "1.5"}}},
                          {"FAR", {{"lavender_native_scene_cull", "true"},
                                   {"lavender_lod_distance_scale", "0.75"}}},
                          {"FARTHER", {{"lavender_native_scene_cull", "true"},
                                       {"lavender_lod_distance_scale", "0.5"}}}}));
#endif
  auto note = [this] { return ResolutionLine(); };
  return std::make_unique<MenuScreen>("GRAPHICS", std::move(rows), std::move(note));
}

std::unique_ptr<MenuScreen> SettingsPages::HeadTracking() {
  std::vector<MenuRow> rows;
  rows.push_back(Toggle("HEAD TRACKING", "head_tracking"));
  std::vector<Choice> ports;
  for (int port : {4242, 4243, 5555}) {
    ports.push_back({std::to_string(port), {{"head_tracking_port", std::to_string(port)}}});
  }
  rows.push_back(Setting("UDP PORT", std::move(ports)));
  rows.push_back(Setting("REVERSE", {{"NONE", {{"head_tracking_invert", "\"\""}}},
                                     {"YAW", {{"head_tracking_invert", "\"yaw\""}}},
                                     {"PITCH", {{"head_tracking_invert", "\"pitch\""}}},
                                     {"YAW AND PITCH", {{"head_tracking_invert", "\"yaw,pitch\""}}},
                                     {"ROLL", {{"head_tracking_invert", "\"roll\""}}}}));
  auto screen = std::make_unique<MenuScreen>("HEAD TRACKING", std::move(rows));
  screen->set_body(
      "Turns and moves the cockpit and hood cameras with your head. In OpenTrack, choose "
      "the output UDP over network, address 127.0.0.1 and the port here, and any tracker "
      "(TrackIR, a webcam, a phone or a VR headset). Its curves set how far the view turns.");
  return screen;
}

std::unique_ptr<MenuScreen> SettingsPages::DualSense() {
  std::vector<MenuRow> rows;
  rows.push_back(Setting("ADAPTIVE TRIGGERS", {{"OFF", {{"pad_ds_triggers", "\"off\""}}},
                                               {"BRAKE", {{"pad_ds_triggers", "\"brake\""}}},
                                               {"FULL", {{"pad_ds_triggers", "\"full\""}}}}));
  std::vector<Choice> strengths;
  for (int value : {25, 50, 75, 100}) {
    strengths.push_back(
        {std::to_string(value) + "%", {{"pad_ds_trigger_strength", std::to_string(value)}}});
  }
  rows.push_back(Setting("TRIGGER STRENGTH", std::move(strengths)));
  rows.push_back(Toggle("GEAR CLICK", "pad_ds_gear_click"));
  rows.push_back(Setting("LIGHTBAR", {{"PLAYER", {{"pad_ds_lightbar", "\"player\""}}},
                                      {"RPM", {{"pad_ds_lightbar", "\"rpm\""}}},
                                      {"OFF", {{"pad_ds_lightbar", "\"off\""}}}}));
  rows.push_back(Toggle("PLAYER LIGHTS", "pad_ds_player_leds"));
  rows.push_back(Toggle("TILT STEERING", "pad_gyro_steering"));
  std::vector<Choice> sensitivities;
  for (int value : {50, 75, 100, 150, 200, 300}) {
    sensitivities.push_back(
        {std::to_string(value) + "%", {{"pad_gyro_sensitivity", std::to_string(value)}}});
  }
  rows.push_back(Setting("TILT SENSITIVITY", std::move(sensitivities)));
  for (auto& row : rows) {
    row.enabled = [] {
      for (const auto& joystick : rex::input::sdl::ListJoysticks()) {
        if (joystick.dualsense) return true;
      }
      return false;
    };
  }
  auto screen = std::make_unique<MenuScreen>("DUALSENSE", std::move(rows), [] {
    bool dualsense = false;
    bool wireless = false;
    bool steam = false;
    for (const auto& joystick : rex::input::sdl::ListJoysticks()) {
      if (joystick.dualsense) {
        dualsense = true;
        wireless |= joystick.wireless;
      }
      steam |= joystick.steam_virtual;
    }
    if (dualsense) {
      return std::string(wireless ? "DUALSENSE CONNECTED (BLUETOOTH)"
                                  : "DUALSENSE CONNECTED (USB)");
    }
    if (steam || rex::input::sdl::SteamInputHidesDualSense()) {
      return std::string("STEAM INPUT HAS THE CONTROLLER");
    }
    return std::string("NO DUALSENSE CONNECTED");
  });
  screen->set_body(
      "The brake trigger stiffens and pulses when the wheels lock; FULL adds a buzz on the "
      "throttle when the wheels spin. RPM colours the lightbar toward the redline. Tilt "
      "steering adds the pad's tilt to the left stick; press the touchpad to re-centre. If Steam "
      "Input has the controller, turn it off for this game (Steam: Properties, Controller, "
      "Disable Steam Input) and restart.");
  return screen;
}

std::unique_ptr<MenuScreen> SettingsPages::Controls() {
  std::vector<MenuRow> rows;
  MenuRow controller;
  controller.label = "CONTROLLER BUTTONS";
  controller.activate = [this] { host_ui_.Push(ControllerButtons()); };
  rows.push_back(std::move(controller));
  MenuRow map;
  map.label = "MAP CONTROLLER";
  map.activate = [this] { host_ui_.Push(MapController()); };
  rows.push_back(std::move(map));
  rows.push_back(Page("RACING WHEEL", &SettingsPages::Wheel));
#if !defined(__ANDROID__)
  rows.push_back(Page("HEAD TRACKING", &SettingsPages::HeadTracking));
#endif
  rows.push_back(Page("DUALSENSE", &SettingsPages::DualSense));
  rows.push_back(Setting("RUMBLE",
                         {{"OFF", {{"pad_rumble_strength", "0"}}},
                          {"25%", {{"pad_rumble_strength", "25"}}},
                          {"50%", {{"pad_rumble_strength", "50"}}},
                          {"75%", {{"pad_rumble_strength", "75"}}},
                          {"100%", {{"pad_rumble_strength", "100"}}}}));
  rows.push_back(Toggle("MOUSE AND KEYBOARD", "mnk_mode"));
  rows.push_back(Setting("MOUSE",
                         {{"OFF", {{"mnk_mouse", "false"}, {"mnk_mouse_steering", "false"}}},
                          {"CAMERA", {{"mnk_mouse", "true"}, {"mnk_mouse_steering", "false"}}},
                          {"STEERING", {{"mnk_mouse", "false"}, {"mnk_mouse_steering", "true"}}}}));
  std::vector<Choice> sensitivities;
  for (const char* value : {"0.25", "0.5", "0.75", "1.0", "1.5", "2.0", "3.0"}) {
    sensitivities.push_back({value, {{"mnk_sensitivity", value}}});
  }
  rows.push_back(Setting("MOUSE SENSITIVITY", std::move(sensitivities)));
  // The keys each pad control maps to in mouse-and-keyboard mode. Choosing a row asks for a key; it replaces the row's keys and
  // applies at once, since the keyboard driver reads them on every press.
  static constexpr std::pair<const char*, const char*> binds[] = {
      // Labelled with the pad control and its role while driving.
      {"THROTTLE (RT)", "keybind_right_trigger"},
      {"BRAKE (LT)", "keybind_left_trigger"},
      {"STEER LEFT", "keybind_lstick_left"},
      {"STEER RIGHT", "keybind_lstick_right"},
      {"HANDBRAKE, ACCEPT (A)", "keybind_a"},
      {"SHIFT UP, BACK (B)", "keybind_b"},
      {"SHIFT DOWN (X)", "keybind_x"},
      {"REWIND (Y)", "keybind_y"},
      {"LB", "keybind_left_shoulder"},
      {"RB", "keybind_right_shoulder"},
      {"RIGHT STICK PRESS", "keybind_rstick_press"},
      {"BACK", "keybind_back"},
      {"PAUSE (START)", "keybind_start"},
  };
  for (const auto& [label, name] : binds) {
    MenuRow row;
    row.label = label;
    row.value = [this, name = std::string(name)] {
      std::string keys = Upper(Saved(name));
      for (size_t at = keys.find(','); at != std::string::npos; at = keys.find(',', at + 3)) {
        keys.replace(at, 1, " / ");
      }
      return keys.empty() ? std::string("NONE") : keys;
    };
    row.activate = [self = shared_from_this(), label = std::string(label),
                    name = std::string(name)] {
      auto prompt = std::make_unique<MenuScreen>("PRESS A KEY", std::vector<MenuRow>{});
      prompt->set_body("Press the key or mouse button for " + label +
                       ". Escape or the controller's B cancels.");
      const MenuScreen* screen = prompt.get();
      prompt->set_key_capture([self, screen, name](int virtual_key) {
        const auto key = rex::ui::VirtualKey(virtual_key);
        if (key == rex::ui::VirtualKey::kEscape) {
          self->host_ui_.Finish(screen);
          return;
        }
        const std::string key_name = rex::ui::VirtualKeyToString(key);
        if (key_name.empty()) {
          return;  // a key the keyboard driver cannot name; keep waiting
        }
        self->config_.Set(name, config::Quote(key_name));
        rex::cvar::SetFlagByName(name, key_name);
        self->Save();
        self->host_ui_.Finish(screen);
      });
      self->host_ui_.Push(std::move(prompt));
    };
    rows.push_back(std::move(row));
  }
  MenuRow reset;
  reset.label = "RESET KEYS";
  // Every keyboard bind, not only the rows above, back to the
  // driving-first keys (config/default_keys.h).
  reset.activate = [this] {
    for (const auto& key : config::kDefaultKeys) {
      config_.Set(key.name, config::Quote(key.keys));
      rex::cvar::SetFlagByName(key.name, key.keys);
    }
    Save();
  };
  rows.push_back(std::move(reset));
  return std::make_unique<MenuScreen>("CONTROLS", std::move(rows));
}

std::unique_ptr<MenuScreen> SettingsPages::ControllerButtons() {
  // One row per physical control, showing what the title receives from it;
  // swapping A and B is A SENDS B and B SENDS A. Menus here keep the
  // physical layout whatever is set.
  using rex::input::PadControl;
  std::vector<MenuRow> rows;
  for (size_t i = 0; i < rex::input::kPadControlCount; ++i) {
    MenuRow row;
    row.label = std::string(rex::input::PadControlName(PadControl(i))) + " SENDS";
    row.value = [this, i] {
      const auto remap = rex::input::ParsePadRemap(Unquote(Saved("pad_remap")));
      return std::string(rex::input::PadControlName(remap[i]));
    };
    row.adjust = [this, i](int direction) {
      auto remap = rex::input::ParsePadRemap(Unquote(Saved("pad_remap")));
      const size_t count = rex::input::kPadControlCount;
      remap[i] = PadControl((size_t(remap[i]) + count + (direction > 0 ? 1 : count - 1)) % count);
      const std::string text = rex::input::FormatPadRemap(remap);
      config_.Set("pad_remap", config::Quote(text));
      rex::cvar::SetFlagByName("pad_remap", text);
      Save();
    };
    rows.push_back(std::move(row));
  }
  rows.push_back(Toggle("INVERT LOOK", "pad_invert_right_stick_y"));
  // Buttons held together that toggle the performance panel (F3 on a
  // keyboard); the game does not see them while they are held.
  rows.push_back(Setting("PERFORMANCE PANEL",
                         {{"LS + RS", {{"pad_chord_debug_overlay", "\"LS+RS\""}}},
                          {"BACK + RS", {{"pad_chord_debug_overlay", "\"BACK+RS\""}}},
                          {"OFF", {{"pad_chord_debug_overlay", "\"\""}}}}));
  // Opens these settings from a controller alone (Steam Deck, handhelds).
  rows.push_back(Setting("SETTINGS MENU",
                         {{"BACK + START", {{"pad_chord_game_menu", "\"BACK+START\""}}},
                          {"LS + RS + START", {{"pad_chord_game_menu", "\"LS+RS+START\""}}},
                          {"OFF", {{"pad_chord_game_menu", "\"\""}}}}));
  MenuRow reset;
  reset.label = "RESET TO DEFAULT";
  reset.activate = [this] {
    config_.Set("pad_remap", config::Quote(""));
    rex::cvar::SetFlagByName("pad_remap", "");
    Save();
  };
  rows.push_back(std::move(reset));
  return std::make_unique<MenuScreen>("CONTROLLER", std::move(rows), [this] {
    return rex::input::FormatPadRemap(rex::input::ParsePadRemap(Unquote(Saved("pad_remap"))))
                   .empty()
               ? std::string("EVERY BUTTON SENDS ITSELF")
               : std::string("CHANGES APPLY AT ONCE; MENUS HERE KEEP THE PHYSICAL LAYOUT");
  });
}

std::unique_ptr<MenuScreen> SettingsPages::MapController() {
  std::vector<MenuRow> rows;
  for (auto& joystick : rex::input::sdl::ListJoysticks()) {
    MenuRow row;
    row.label = Upper(joystick.name);
    row.value = [user = joystick.user_mapping, mapped = !joystick.mapping.empty()] {
      return std::string(user ? "YOUR MAPPING" : mapped ? "MAPPED" : "NOT MAPPED");
    };
    row.activate = [self = shared_from_this(), joystick] {
      self->host_ui_.Push(self->MapControllerOptions(joystick));
    };
    rows.push_back(std::move(row));
  }
  auto screen = std::make_unique<MenuScreen>("MAP CONTROLLER", std::move(rows));
  screen->set_body(screen->rows().empty()
                       ? "No controller is connected. Connect one and open this page again."
                       : "Choose a controller. The keyboard works here too if the controller "
                         "does not move through menus yet.");
  return screen;
}

std::unique_ptr<MenuScreen> SettingsPages::MapControllerOptions(
    rex::input::sdl::JoystickInfo joystick) {
  auto user_mapping = std::make_shared<bool>(joystick.user_mapping);
  auto screen_ref = std::make_shared<MenuScreen*>(nullptr);
  std::vector<MenuRow> rows;
  MenuRow map;
  map.label = "MAP BUTTONS";
  map.activate = [self = shared_from_this(), joystick] {
    self->host_ui_.Push(self->MapControllerSteps(joystick));
  };
  rows.push_back(std::move(map));
  MenuRow reset;
  reset.label = "RESET TO DEFAULT MAPPING";
  reset.enabled = [user_mapping] { return *user_mapping; };
  reset.activate = [user_mapping, screen_ref, guid = joystick.guid] {
    *user_mapping = false;
    (*screen_ref)
        ->set_body(rex::input::sdl::RemoveUserMapping(guid)
                       ? "Your mapping is removed and the default one applies."
                       : "Your mapping is removed. The default one applies after a restart.");
  };
  rows.push_back(std::move(reset));
  // A wheel SDL does not know as one: its steering and pedals are reshaped by
  // the RACING WHEEL page once it is marked here.
  MenuRow wheel;
  wheel.label = "RACING WHEEL";
  wheel.value = [guid = joystick.guid, known = joystick.wheel_type] {
    if (known) return std::string("YES (DETECTED)");
    return std::string(rex::input::sdl::IsListedWheel(guid) ? "YES" : "NO");
  };
  wheel.enabled = [known = joystick.wheel_type] { return !known; };
  wheel.adjust = [this, guid = joystick.guid](int) {
    rex::input::sdl::SetListedWheel(guid, !rex::input::sdl::IsListedWheel(guid));
    config_.Set("hid_wheel_guids", config::Quote(rex::cvar::GetFlagByName("hid_wheel_guids")));
    diagnostics::RecordEvent("settings.changed",
                             {{"row", "RACING WHEEL"},
                              {"values", "hid_wheel_guids=" +
                                             rex::cvar::GetFlagByName("hid_wheel_guids")}});
    Save();
  };
  wheel.activate = [adjust = wheel.adjust] { adjust(1); };
  rows.push_back(std::move(wheel));
  auto screen = std::make_unique<MenuScreen>(Upper(joystick.name), std::move(rows));
  *screen_ref = screen.get();
  screen->set_body(joystick.user_mapping ? "This controller uses a mapping you made."
                   : joystick.mapping.empty()
                       ? "SDL does not know this controller. Map its buttons to use it."
                       : "This controller uses SDL's mapping for it.");
  return screen;
}

std::unique_ptr<MenuScreen> SettingsPages::MapControllerSteps(
    rex::input::sdl::JoystickInfo joystick) {
  struct Step {
    const char* prompt;
    const char* output;
    // The same control's name on a PlayStation pad, or null.
    const char* playstation = nullptr;
  };
  // SDL's names for the Xbox 360 controls; a leading sign is a half axis.
  static constexpr Step kSteps[] = {
      {"A", "a", "CROSS"},
      {"B", "b", "CIRCLE"},
      {"X", "x", "SQUARE"},
      {"Y", "y", "TRIANGLE"},
      {"LEFT BUMPER (LB)", "leftshoulder", "L1"},
      {"RIGHT BUMPER (RB)", "rightshoulder", "R1"},
      {"LEFT TRIGGER (LT)", "lefttrigger", "L2"},
      {"RIGHT TRIGGER (RT)", "righttrigger", "R2"},
      {"BACK", "back", "CREATE (SHARE)"},
      {"START", "start", "OPTIONS"},
      {"GUIDE (XBOX BUTTON)", "guide", "PS BUTTON"},
      {"D-PAD UP", "dpup"},
      {"D-PAD DOWN", "dpdown"},
      {"D-PAD LEFT", "dpleft"},
      {"D-PAD RIGHT", "dpright"},
      {"LEFT STICK LEFT", "-leftx"},
      {"LEFT STICK RIGHT", "+leftx"},
      {"LEFT STICK UP", "-lefty"},
      {"LEFT STICK DOWN", "+lefty"},
      {"LEFT STICK PRESS", "leftstick", "L3 (LEFT STICK PRESS)"},
      {"RIGHT STICK LEFT", "-rightx"},
      {"RIGHT STICK RIGHT", "+rightx"},
      {"RIGHT STICK UP", "-righty"},
      {"RIGHT STICK DOWN", "+righty"},
      {"RIGHT STICK PRESS", "rightstick", "R3 (RIGHT STICK PRESS)"},
  };
  static constexpr size_t kStepCount = std::size(kSteps);
  static constexpr auto kStepTime = std::chrono::seconds(8);
  static constexpr auto kHoldTime = std::chrono::seconds(2);
  enum class Phase { kCapture, kTest, kDone };
  struct Session {
    rex::input::sdl::JoystickInfo joystick;
    rex::input::sdl::JoystickCapture capture;
    rex::input::sdl::GamepadView view;
    // The captured input for each step, empty when skipped.
    std::vector<std::string> inputs = std::vector<std::string>(kStepCount);
    size_t step = 0;
    Phase phase = Phase::kCapture;
    std::string note;
    std::chrono::steady_clock::time_point step_started, phase_started;
    std::string held_control;
    std::chrono::steady_clock::time_point held_since;
    bool saved = false;
  };
  auto session = std::make_shared<Session>();
  session->joystick = std::move(joystick);
  const bool opened = session->capture.Begin(session->joystick.instance_id);
  session->step_started = std::chrono::steady_clock::now();

  // Prompts in the labels printed on the pad being mapped.
  const bool playstation = session->joystick.playstation;
  const auto prompt = [playstation](const Step& step) {
    return std::string(playstation && step.playstation ? step.playstation : step.prompt);
  };
  const auto control_name = [prompt](const std::string& output) {
    for (const Step& step : kSteps) {
      if (output == step.output) return prompt(step);
    }
    return Upper(output);
  };
  // Pairs of half axes on one input become a full axis ("leftx:a0").
  const auto mapping = [session] {
    std::vector<std::pair<std::string, std::string>> bindings;
    for (size_t i = 0; i < kStepCount; ++i) {
      const std::string output = kSteps[i].output;
      const std::string& input = session->inputs[i];
      if (input.empty()) continue;
      if (output[0] == '-' || output[0] == '+') {
        size_t other = 0;
        while (other < kStepCount &&
               (other == i ||
                std::string_view(kSteps[other].output).substr(1) != output.substr(1))) {
          ++other;
        }
        if (other < kStepCount) {
          const std::string& paired = session->inputs[other];
          if (input.size() > 1 && paired.size() > 1 && (input[0] == '+' || input[0] == '-') &&
              input.substr(1) == paired.substr(1) && input[0] != paired[0]) {
            if (output[0] == '+') {
              bindings.emplace_back(output.substr(1),
                                    input[0] == '+' ? input.substr(1) : input.substr(1) + "~");
            }
            continue;
          }
        }
      }
      bindings.emplace_back(output, input);
    }
    return rex::input::sdl::BuildMapping(session->joystick, bindings);
  };
  // Leaving or starting over while trying a mapping puts the old one back.
  const auto restore = [session] {
    if (session->phase == Phase::kTest && !session->joystick.mapping.empty()) {
      rex::input::sdl::ApplyMapping(session->joystick.mapping);
    }
  };
  const auto begin_test = [session, mapping] {
    session->capture.End();
    session->phase = Phase::kTest;
    session->phase_started = std::chrono::steady_clock::now();
    session->held_control.clear();
    if (!rex::input::sdl::ApplyMapping(mapping()) ||
        !session->view.Begin(session->joystick.instance_id)) {
      session->note = "The mapping could not be applied (see the log).";
    }
  };
  const auto restart = [session, restore] {
    restore();
    session->view.End();
    session->inputs.assign(kStepCount, std::string());
    session->step = 0;
    session->phase = Phase::kCapture;
    session->note.clear();
    session->capture.Begin(session->joystick.instance_id);
    session->step_started = std::chrono::steady_clock::now();
  };
  const auto save = [session, mapping] {
    session->view.End();
    session->saved = rex::input::sdl::SaveMapping(mapping());
    session->phase = Phase::kDone;
    session->phase_started = std::chrono::steady_clock::now();
  };
  const auto advance = [session, begin_test] {
    session->note.clear();
    if (++session->step >= kStepCount) {
      session->step = kStepCount - 1;
      begin_test();
    }
    session->step_started = std::chrono::steady_clock::now();
  };

  auto screen = std::make_unique<MenuScreen>(Upper(session->joystick.name), std::vector<MenuRow>{});
  MenuScreen* raw = screen.get();
  const auto show = [session, raw, control_name, prompt] {
    const auto now = std::chrono::steady_clock::now();
    const std::string note = session->note.empty() ? std::string() : session->note + "\n";
    std::string body;
    switch (session->phase) {
      case Phase::kCapture: {
        const auto left = std::chrono::duration_cast<std::chrono::seconds>(
            kStepTime - (now - session->step_started));
        body = "Press " + prompt(kSteps[session->step]) + " on the controller.\n" +
               std::to_string(session->step + 1) + " of " + std::to_string(kStepCount) +
               ". Skipped in " + std::to_string(std::max<int64_t>(0, left.count() + 1)) +
               " s if the controller has none.\n" + note +
               "Keyboard: any key skips, Backspace goes back, R starts over, Escape cancels.";
        break;
      }
      case Phase::kTest: {
        std::string held;
        for (const auto& control : session->view.Held()) {
          held += (held.empty() ? "" : ", ") + control_name(control);
        }
        body = "Try the controller. Held: " + (held.empty() ? std::string("nothing") : held) +
               "\n" + note +
               "Hold START for 2 s to save it, or BACK to map it again.\n"
               "Keyboard: Enter saves, R maps again, Escape cancels.";
        break;
      }
      case Phase::kDone:
        body = session->saved ? "Saved. The controller now works as an Xbox 360 controller."
                              : "The mapping could not be saved (see the log).";
        break;
    }
    raw->set_body(std::move(body));
  };
  if (!opened) {
    session->phase = Phase::kDone;
    raw->set_body("The controller could not be opened. Press any key to go back.");
  } else {
    show();
    screen->set_tick([self = shared_from_this(), session, raw, show, advance, restart, save, prompt] {
      const auto now = std::chrono::steady_clock::now();
      switch (session->phase) {
        case Phase::kCapture:
          if (auto input = session->capture.Poll()) {
            const auto used = std::find(session->inputs.begin(), session->inputs.end(), *input);
            if (used == session->inputs.end()) {
              session->inputs[session->step] = *input;
              advance();
            } else {
              session->note = "That is already " +
                              prompt(kSteps[used - session->inputs.begin()]) +
                              ". Press another control.";
            }
          } else if (now - session->step_started >= kStepTime) {
            advance();
          }
          break;
        case Phase::kTest: {
          // Holding START or BACK (through the new mapping) decides, so the
          // controller alone can finish.
          const auto held = session->view.Held();
          std::string control;
          for (const char* name : {"start", "back"}) {
            if (std::find(held.begin(), held.end(), name) != held.end()) control = name;
          }
          if (control != session->held_control) {
            session->held_control = control;
            session->held_since = now;
          } else if (!control.empty() && now - session->held_since >= kHoldTime) {
            if (control == "start") {
              save();
            } else {
              restart();
            }
          }
          break;
        }
        case Phase::kDone:
          // The result stays up for a few seconds, then the screen goes back
          // by itself, so a player with only the controller is not stuck.
          if (now - session->phase_started >= std::chrono::seconds(4)) {
            self->host_ui_.Finish(raw);
            return;
          }
          break;
      }
      show();
    });
  }
  screen->set_key_capture(
      [self = shared_from_this(), session, raw, show, advance, restart, save, restore](
          int virtual_key) {
        using rex::ui::VirtualKey;
        const auto key = VirtualKey(virtual_key);
        if (session->phase == Phase::kDone || key == VirtualKey::kEscape) {
          restore();
          session->capture.End();
          session->view.End();
          self->host_ui_.Finish(raw);
          return;
        }
        if (key == VirtualKey::kR) {
          restart();
        } else if (session->phase == Phase::kTest) {
          if (key == VirtualKey::kReturn) save();
        } else if (key == VirtualKey::kBack) {
          if (session->step > 0) {
            session->inputs[--session->step].clear();
            session->note.clear();
            session->step_started = std::chrono::steady_clock::now();
          }
        } else {
          advance();
        }
        show();
      });
  screen->set_on_back([session, restore] {
    restore();
    session->capture.End();
    session->view.End();
  });
  return screen;
}


std::unique_ptr<MenuScreen> SettingsPages::Wheel() {
  std::vector<MenuRow> rows;
  const auto percents = [](const char* name, std::initializer_list<int> values) {
    std::vector<Choice> choices;
    for (int value : values) {
      choices.push_back({std::to_string(value) + "%", {{name, std::to_string(value)}}});
    }
    return choices;
  };
  // Full lock at this share of the wheel's rotation: 50% on a 900-degree
  // wheel locks at 225 degrees each side.
  rows.push_back(Setting("STEERING SATURATION",
                         percents("hid_wheel_steering_saturation",
                                  {100, 90, 80, 70, 60, 50, 40, 30, 20})));
  // Skips the game's stick deadzone so the car answers the first degrees.
  rows.push_back(Setting("STEERING DEADZONE",
                         percents("hid_wheel_steering_deadzone", {0, 5, 10, 15, 20, 25, 30})));
  std::vector<Choice> curves;
  for (const auto& [label, value] : std::initializer_list<std::pair<const char*, int>>{
           {"LINEAR", 100}, {"SOFT CENTRE", 150}, {"SOFTER CENTRE", 200}, {"SHARP CENTRE", 75}}) {
    curves.push_back({label, {{"hid_wheel_steering_linearity", std::to_string(value)}}});
  }
  rows.push_back(Setting("STEERING CURVE", std::move(curves)));
  rows.push_back(
      Setting("PEDAL DEADZONE", percents("hid_wheel_pedal_deadzone", {0, 5, 10, 15, 20})));
  MenuRow map;
  map.label = "MAP A WHEEL";
  map.activate = [this] { host_ui_.Push(MapController()); };
  rows.push_back(std::move(map));
  auto screen = std::make_unique<MenuScreen>("RACING WHEEL", std::move(rows), [] {
    int wheels = 0;
    for (const auto& joystick : rex::input::sdl::ListJoysticks()) {
      if (joystick.wheel_type || rex::input::sdl::IsListedWheel(joystick.guid)) ++wheels;
    }
    return wheels == 0   ? std::string("NO WHEEL CONNECTED")
           : wheels == 1 ? std::string("1 WHEEL CONNECTED")
                         : std::to_string(wheels) + " WHEELS CONNECTED";
  });
  screen->set_body(
      "A wheel drives through its controller mapping: steering on the left stick, throttle on "
      "the right trigger and brake on the left trigger. If the game does not see it, choose MAP "
      "A WHEEL, then the wheel, and mark it as a racing wheel.");
  return screen;
}

std::unique_ptr<MenuScreen> SettingsPages::Gamertag() {
  // Edited one character at a time so the pad works as well as the
  // keyboard: LETTER cycles the character at POSITION, SAVE writes it.
  struct Draft {
    std::string name;
    size_t cursor = 0;
  };
  auto draft = std::make_shared<Draft>();
  draft->name = Unquote(Saved("user_name"));
  draft->cursor = draft->name.size() < kMaxGamertag ? draft->name.size() : kMaxGamertag - 1;
  static constexpr std::string_view kCharacters =
      "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789 ";
  std::vector<MenuRow> rows(5);
  rows[0].label = "NAME";
  rows[0].value = [draft] { return draft->name.empty() ? std::string("-") : draft->name; };
  rows[0].enabled = [] { return false; };
  rows[1].label = "LETTER";
  rows[1].value = [draft] {
    return draft->cursor < draft->name.size() ? std::string(1, draft->name[draft->cursor])
                                              : std::string("+");
  };
  rows[1].adjust = [draft](int direction) {
    const size_t count = kCharacters.size();
    if (draft->cursor >= draft->name.size()) {
      draft->name.push_back(direction > 0 ? kCharacters.front() : kCharacters.back());
      return;
    }
    const size_t index = kCharacters.find(draft->name[draft->cursor]);
    const size_t next = index == std::string_view::npos
                            ? 0
                            : (index + count + size_t(direction > 0 ? 1 : count - 1)) % count;
    draft->name[draft->cursor] = kCharacters[next];
  };
  rows[2].label = "POSITION";
  rows[2].value = [draft] {
    return std::to_string(draft->cursor + 1) + " OF " + std::to_string(kMaxGamertag);
  };
  rows[2].adjust = [draft](int direction) {
    const size_t last = std::min(draft->name.size(), kMaxGamertag - 1);
    draft->cursor = direction > 0 ? std::min(draft->cursor + 1, last)
                                  : (draft->cursor ? draft->cursor - 1 : 0);
  };
  rows[3].label = "DELETE LETTER";
  rows[3].activate = [draft] {
    if (draft->cursor < draft->name.size()) {
      draft->name.erase(draft->cursor, 1);
    } else if (!draft->name.empty()) {
      draft->name.pop_back();
      draft->cursor = draft->name.size();
    }
  };
  rows[4].label = "SAVE";
  rows[4].restart_required = true;
  rows[4].restart_pending = [this] {
    return !SameValue(Unquote(Saved("user_name")), Live("user_name"));
  };
  rows[4].activate = [this, draft] {
    config_.Set("user_name", config::Quote(draft->name));
    Save();
  };
  return std::make_unique<MenuScreen>("GAMERTAG", std::move(rows), [this] {
    return SameValue(Unquote(Saved("user_name")), Live("user_name"))
               ? std::string("LETTERS, DIGITS AND SPACES, UP TO 15")
               : std::string("RESTART THE GAME TO USE THE NEW GAMERTAG");
  });
}

std::unique_ptr<MenuScreen> SettingsPages::Profile() {
  std::vector<MenuRow> rows;
  {
    MenuRow gamertag;
    gamertag.label = "GAMERTAG";
    gamertag.value = [this] { return Unquote(Saved("user_name")); };
    gamertag.activate = [this] { host_ui_.Push(Gamertag()); };
    gamertag.restart_required = true;
    gamertag.restart_pending = [this] {
      return !SameValue(Unquote(Saved("user_name")), Live("user_name"));
    };
    rows.push_back(std::move(gamertag));
  }
  if (services_.save_backups) {
    MenuRow backups;
    backups.label = "SAVE BACKUPS";
    backups.activate = [this] { host_ui_.Push(Backups()); };
    rows.push_back(std::move(backups));
  }
  if (services_.save_sync) {
    MenuRow sync;
    sync.label = "SAVE SYNC";
    sync.activate = [this] { host_ui_.Push(Sync()); };
    rows.push_back(std::move(sync));
  }
  return std::make_unique<MenuScreen>("PROFILE", std::move(rows));
}

// "2026-11-14T18:02:11Z" as "2026-11-14 18:02".
std::string SyncTime(const std::string& utc) {
  if (utc.size() < 16) return utc.empty() ? std::string("NEVER") : Upper(utc);
  return utc.substr(0, 10) + " " + utc.substr(11, 5);
}

const char* RelationLabel(SaveSync::Relation relation) {
  switch (relation) {
    case SaveSync::Relation::kSame: return "SAME SAVE";
    case SaveSync::Relation::kRemoteAhead: return "NEWER";
    case SaveSync::Relation::kLocalAhead: return "OLDER";
    case SaveSync::Relation::kDiverged: return "DIFFERENT";
  }
  return "";
}

// The other devices sharing the sync folder and how their saves compare to
// this one's; a newer or different save can be chosen for the next start,
// or this device's kept over it.
std::unique_ptr<MenuScreen> SettingsPages::Sync() {
  SaveSync* sync = services_.save_sync;
  const auto remotes = sync->Remotes();
  std::vector<MenuRow> rows;
  if (sync->ImportPending()) {
    MenuRow cancel;
    cancel.label = "CANCEL LOADING THE CHOSEN SAVE";
    cancel.activate = [sync] { sync->CancelImport(); };
    rows.push_back(std::move(cancel));
  }
  for (const auto& remote : remotes) {
    MenuRow row;
    row.label = Upper(remote.device_name.empty() ? remote.device_id.substr(0, 8)
                                                 : remote.device_name);
    row.value = [relation = remote.relation] { return std::string(RelationLabel(relation)); };
    if (remote.relation == SaveSync::Relation::kRemoteAhead ||
        remote.relation == SaveSync::Relation::kDiverged) {
      row.activate = [this, remote] { host_ui_.Push(ConfirmSync(remote)); };
    } else {
      row.enabled = [] { return false; };
    }
    rows.push_back(std::move(row));
  }
  const bool empty = remotes.empty();
  auto screen = std::make_unique<MenuScreen>("SAVE SYNC", std::move(rows), [sync, empty] {
    if (sync->ImportPending()) return std::string("RESTART THE GAME TO LOAD THE CHOSEN SAVE");
    return std::string(empty ? "NO OTHER DEVICE HAS SHARED A SAVE IN THIS FOLDER YET"
                             : "UTC TIMES");
  });
  // The folder's name only: a whole path does not wrap.
  const std::string last = sync->LastExportUtc();
  screen->set_body("This device, " + sync->device_name() + ", shares its save through the folder " +
                   rex::path_to_utf8(sync->folder().filename()) + ". " +
                   (last.empty() ? std::string("It hasn't shared a save yet.")
                                 : "Last shared " + SyncTime(last) + " UTC."));
  return screen;
}

std::unique_ptr<MenuScreen> SettingsPages::ConfirmSync(SaveSync::Remote remote) {
  SaveSync* sync = services_.save_sync;
  auto self = std::make_shared<const MenuScreen*>(nullptr);
  const std::string name = Upper(remote.device_name);
  std::vector<MenuRow> rows(3);
  rows[0].label = "LOAD " + name + "'S SAVE AT NEXT START";
  rows[0].activate = [this, sync, id = remote.device_id, self] {
    sync->ScheduleImport(id);
    host_ui_.Finish(*self);
  };
  rows[1].label = "KEEP THIS DEVICE'S SAVE";
  rows[1].activate = [this, sync, id = remote.device_id, self] {
    sync->KeepLocal(id);
    host_ui_.Finish(*self);
  };
  rows[2].label = "CANCEL";
  rows[2].activate = [this, self] { host_ui_.Finish(*self); };
  auto screen = std::make_unique<MenuScreen>("CHOOSE A SAVE", std::move(rows));
  const bool diverged = remote.relation == SaveSync::Relation::kDiverged;
  screen->set_body(
      std::string(diverged ? "The save changed both here and on " + remote.device_name +
                                 " since they last had the same one."
                           : remote.device_name + " has a newer save that continued from this "
                                                  "one.") +
      " " + remote.device_name + "'s save is from " + SyncTime(remote.written_utc) + " UTC, with " +
      std::to_string(remote.achievements) +
      " achievements. Loading it backs up this device's save first (SAVE BACKUPS). Keeping "
      "this device's makes " + remote.device_name + " load it instead, next time it starts.");
  screen->SetFocus(2);
  *self = screen.get();
  return screen;
}

// "20260929T074240Z-session" as "2026-09-29 07:42 SESSION START".
std::string SlotLabel(const std::string& name) {
  if (name.size() < 16) {
    return Upper(name);
  }
  std::string label = name.substr(0, 4) + "-" + name.substr(4, 2) + "-" + name.substr(6, 2) +
                      " " + name.substr(9, 2) + ":" + name.substr(11, 2);
  std::string reason = name.size() > 17 ? name.substr(17) : std::string();
  // "-2": a second slot in the same second.
  if (const size_t dash = reason.rfind('-'); dash != std::string::npos &&
      reason.find_first_not_of("0123456789", dash + 1) == std::string::npos) {
    reason.resize(dash);
  }
  if (reason == "session") {
    label += " SESSION START";
  } else if (reason == "before-restore") {
    label += " BEFORE RESTORE";
  } else if (reason == "exit") {
    label += " EXIT";
  } else if (reason == "sync") {
    label += " FROM SAVE SYNC";
  }
  return label;
}

std::unique_ptr<MenuScreen> SettingsPages::Backups() {
  SaveBackups* backups = services_.save_backups;
  std::vector<MenuRow> rows;
  if (backups->RestorePending()) {
    MenuRow cancel;
    cancel.label = "CANCEL THE RESTORE";
    cancel.activate = [backups] { backups->CancelRestore(); };
    rows.push_back(std::move(cancel));
  }
  for (const auto& slot : backups->List()) {
    MenuRow row;
    row.label = SlotLabel(slot.name);
    row.value = [kilobytes = slot.bytes >> 10] { return std::to_string(kilobytes) + " KB"; };
    row.activate = [this, name = slot.name] { host_ui_.Push(ConfirmRestore(name)); };
    rows.push_back(std::move(row));
  }
  const bool empty = rows.empty();
  return std::make_unique<MenuScreen>("SAVE BACKUPS", std::move(rows), [backups, empty] {
    if (backups->RestorePending()) {
      return std::string("RESTART THE GAME TO RESTORE THE CHOSEN BACKUP");
    }
    return std::string(empty ? "A BACKUP IS TAKEN AFTER THE GAME SAVES" : "NEWEST FIRST, UTC TIMES");
  });
}

std::unique_ptr<MenuScreen> SettingsPages::ConfirmRestore(std::string slot) {
  SaveBackups* backups = services_.save_backups;
  auto self = std::make_shared<const MenuScreen*>(nullptr);
  std::vector<MenuRow> rows(2);
  rows[0].label = "RESTORE AT NEXT START";
  rows[0].activate = [this, backups, slot, self] {
    backups->ScheduleRestore(slot);
    host_ui_.Finish(*self);
  };
  rows[1].label = "CANCEL";
  rows[1].activate = [this, self] { host_ui_.Finish(*self); };
  auto screen = std::make_unique<MenuScreen>("RESTORE BACKUP", std::move(rows));
  screen->set_body("The game will restore the saves from " + SlotLabel(slot) +
                   " when it next starts. Your current saves are backed up first, so this can "
                   "be undone.");
  screen->SetFocus(1);
  *self = screen.get();
  return screen;
}

std::unique_ptr<MenuScreen> SettingsPages::Root() {
  std::vector<MenuRow> rows;
  MenuRow resume;
  resume.label = "RESUME";
  resume.activate = [self = shared_from_this()] { self->host_ui_.Close(); };
  rows.push_back(std::move(resume));
  // The title's own full save, run on the next simulation step.
  MenuRow save;
  save.label = "SAVE GAME";
  save.value = [] { return manual_save::Status(); };
  save.activate = [] { manual_save::Request(); };
  rows.push_back(std::move(save));
  rows.push_back(Page("DISPLAY", &SettingsPages::Display));
  rows.push_back(Page("GRAPHICS", &SettingsPages::Graphics));
  rows.push_back(Page("AUDIO", &SettingsPages::Audio));
  rows.push_back(Page("CONTROLS", &SettingsPages::Controls));
  rows.push_back(Page("GAMEPLAY", &SettingsPages::Gameplay));
  if (services_.achievements) {
    MenuRow ach;
    ach.label = "ACHIEVEMENTS";
    ach.activate = [self = shared_from_this()] {
      if (auto screen = self->services_.achievements()) {
        self->host_ui_.Push(std::move(screen));
      }
    };
    rows.push_back(std::move(ach));
  }
  rows.push_back(Page("CHEATS", &SettingsPages::Cheats));
  rows.push_back(Page("MODS", &SettingsPages::Mods));
  rows.push_back(Page("PROFILE", &SettingsPages::Profile));
  if (services_.save_photo) {
    MenuRow photo;
    photo.label = "SAVE PHOTO";
    // After the menu closes, so the photo is the game alone.
    photo.activate = [self = shared_from_this()] {
      self->host_ui_.Close();
      self->services_.save_photo();
    };
    rows.push_back(std::move(photo));
  }
  rows.push_back(Page("DEBUG", &SettingsPages::Debug));
  if (services_.return_to_launcher) {
    MenuRow launcher;
    launcher.label = "RETURN TO LAUNCHER";
    launcher.activate = [self = shared_from_this()] {
      self->host_ui_.Close();
      self->services_.return_to_launcher();
    };
    rows.push_back(std::move(launcher));
  }
  if (services_.quit) {
    MenuRow quit;
#if defined(__ANDROID__)
    quit.label = "EXIT APP";
#else
    quit.label = "QUIT GAME";
#endif
    quit.activate = [self = shared_from_this()] {
      self->host_ui_.Close();
      self->services_.quit();
    };
    rows.push_back(std::move(quit));
  }
  return std::make_unique<MenuScreen>("SETTINGS", std::move(rows));
}

}  // namespace

std::unique_ptr<hostui::MenuScreen> CreateSettingsMenu(hostui::HostUi& host_ui,
                                                       config::HostConfig& config,
                                                       SettingsServices services) {
  if (!config.Load()) {
    REXLOG_ERROR("Settings: cannot read {}; changes will not be saved",
                 rex::path_to_utf8(config.path()));
  }
  return std::make_shared<SettingsPages>(host_ui, config, std::move(services))->Root();
}

void ApplyMasterVolume() {
  const int volume = std::clamp(REXCVAR_GET(lavender_master_volume), 0, 100);
  // Squared so equal steps sound roughly even.
  const float linear = float(volume) / 100.0f;
  rex::audio::SetOutputGain(linear * linear);
}

}  // namespace lavender_shift::ui
