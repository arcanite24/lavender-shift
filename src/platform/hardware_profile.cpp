#include "platform/hardware_profile.h"

#include <algorithm>
#include <cctype>
#include <string>
#include <string_view>

#if defined(__ANDROID__)
#include <filesystem>
#include <fstream>
#include <sys/system_properties.h>
#endif

#include <rex/cvar.h>
#include <rex/logging.h>
#include <rex/ui/graphics_provider.h>
#include <rex/ui/upscaler.h>

#include "config/host_config.h"
#include "platform/hardware_preset_policy.h"

namespace lavender_shift::platform {

namespace {

std::string UnquoteLiteral(std::string_view literal) {
  if (literal.size() >= 2 && literal.front() == '"' && literal.back() == '"') {
    return std::string(literal.substr(1, literal.size() - 2));
  }
  return std::string(literal);
}

#if defined(__ANDROID__)
std::string ToLowerAscii(std::string_view s) {
  std::string out(s);
  std::transform(out.begin(), out.end(), out.begin(),
                 [](unsigned char c) { return char(std::tolower(c)); });
  return out;
}

bool ContainsAny(std::string_view hay, std::initializer_list<std::string_view> needles) {
  for (std::string_view n : needles) {
    if (hay.find(n) != std::string_view::npos) return true;
  }
  return false;
}
#endif

}  // namespace

bool IsAirCooledAndroidDevice() {
#if defined(__ANDROID__)
  static const bool detected = [] {
    auto read_small_lower = [](const std::string& path) -> std::string {
      std::ifstream in(path);
      if (!in) return {};
      std::string line;
      std::getline(in, line);
      return ToLowerAscii(line);
    };
    // 1. Direct sysfs active cooling / fan detection (works for built-in fans
    //    and attached active coolers whenever SELinux allows reading).
    for (int i = 0; i < 64; ++i) {
      const std::string type =
          read_small_lower("/sys/class/thermal/cooling_device" + std::to_string(i) + "/type");
      if (!type.empty() && type.find("fan") != std::string::npos) {
        return true;
      }
    }
    std::error_code ec;
    for (int i = 0; i < 16; ++i) {
      const std::string dir = "/sys/class/hwmon/hwmon" + std::to_string(i);
      if (std::filesystem::exists(dir + "/fan1_input", ec)) {
        return true;
      }
      const std::string name = read_small_lower(dir + "/name");
      if (!name.empty() && name.find("fan") != std::string::npos) {
        return true;
      }
    }
    if (std::filesystem::is_directory("/sys/class/leds", ec)) {
      for (const auto& entry : std::filesystem::directory_iterator("/sys/class/leds", ec)) {
        if (ec) break;
        const std::string name = ToLowerAscii(entry.path().filename().string());
        if (name.find("fan") != std::string::npos) {
          return true;
        }
      }
    }
    // 2. Android system properties for known active-fan gaming handhelds and
    //    fan-cooled gaming devices (SELinux may hide thermal/hwmon nodes).
    auto get_prop = [](const char* key) -> std::string {
      char buf[PROP_VALUE_MAX] = {};
      const int len = __system_property_get(key, buf);
      return len > 0 ? ToLowerAscii(std::string_view(buf, static_cast<size_t>(len)))
                     : std::string{};
    };
    const std::string id = get_prop("ro.product.manufacturer") + " " + get_prop("ro.product.brand") +
                           " " + get_prop("ro.product.model") + " " + get_prop("ro.product.device") +
                           " " + get_prop("ro.product.board");
    if (ContainsAny(id, {"ayn", "odin", "thor", "retroid", "rp4", "rp5", "pocket 4", "pocket 5",
                         "pocket mini", "pocket flip", "ayaneo", "redmagic", "nx709", "nx719",
                         "nx729", "nx769", "nx789", "np05j", "rg556", "rg557", "rg406", "rg cube",
                         "rgcube", "razer edge", "pimax", "abxylute", "onexplayer", "duel 2",
                         "l70081"})) {
      return true;
    }
    if (id.find("gpd") != std::string::npos && ContainsAny(id, {"xp", "q9"})) {
      return true;
    }
    return false;
  }();
  return detected;
#else
  return false;
#endif
}

HardwareGpuInfo ProbeActiveGpu(const rex::ui::GraphicsProvider* provider) {
  HardwareGpuInfo info;
#if defined(__ANDROID__)
  info.is_android = true;
#endif
  info.has_dlss = rex::ui::IsUpscalerAvailable("dlss");
  info.has_fsr3 = rex::ui::IsUpscalerAvailable("fsr3");

  if (!provider) {
    return info;
  }
  const auto dev = provider->GetGpuDeviceInfo();
  info.device_name = dev.device_name;
  info.vendor_id = dev.vendor_id;
  info.device_id = dev.device_id;
  info.is_discrete = dev.is_discrete;
  info.vram_bytes = dev.vram_bytes;
  return info;
}

HardwarePreset RecommendHardwarePreset(const HardwareGpuInfo& gpu) {
  return BuildRecommendedHardwarePreset(gpu, IsAirCooledAndroidDevice());
}

size_t ApplyRecommendedDefaultsIfUnset(const HardwarePreset& preset,
                                       config::HostConfig& config,
                                       bool config_created) {
  config.Load();
  size_t applied = 0;
  for (const auto& [name, literal] : preset.settings) {
    // Respect explicit CLI overrides (used by benchmarks, tests, and launch scripts).
    if (rex::cvar::GetFlagSource(name) == rex::cvar::Source::kCommandLine) {
      continue;
    }
    // On existing installs, never overwrite settings already present in lavender_shift.toml.
    if (!config_created && config.Get(name).has_value()) {
      continue;
    }
    const std::string unquoted = UnquoteLiteral(literal);
    rex::cvar::SetFlagByName(name, unquoted);
    config.Set(name, literal);
    ++applied;
  }
  if (applied > 0) {
    config.Save();
    REXLOG_INFO("HardwareProfile: applied {} recommended default(s) for tier '{}'", applied,
                preset.tier_id);
  }
  return applied;
}

void ApplyHardwarePresetNow(const HardwarePreset& preset, config::HostConfig& config) {
  config.Load();
  for (const auto& [name, literal] : preset.settings) {
    rex::cvar::SetFlagByName(name, UnquoteLiteral(literal));
    config.Set(name, literal);
  }
  // Reset Next-Gen granular overrides back to clean retail defaults so Recommended Defaults
  // clears any prior Custom/Next-Gen overrides cleanly in both live cvars and config.
  static constexpr std::pair<const char*, const char*> kNextGenReset[] = {
      {"lavender_native_weather", "0"},
      {"lavender_native_weather_preset", "1"},
      {"lavender_native_wetness_override", "-1.0"},
      {"lavender_native_atmosphere", "0"},
      {"lavender_native_cloud_shadows", "0"},
      {"lavender_native_pbr_ibl", "0"},
      {"lavender_native_foliage", "0"},
      {"lavender_native_hdr_aa", "0"},
      {"lavender_native_bloom_grading", "0"},
      {"lavender_native_headlight_shadows", "0"},
      {"lavender_native_water", "0"},
      {"lavender_native_xb1_sky_luts", "true"},
      {"lavender_native_xb1_car_pbr_vfx", "true"},
      {"lavender_native_xb1_world_textures", "true"},
      {"lavender_native_xb1_car_models", "true"},
      {"lavender_native_xb1_audio", "true"},
  };
  for (const auto& [name, literal] : kNextGenReset) {
    rex::cvar::SetFlagByName(name, literal);
    config.Set(name, literal);
  }
  config.Save();
  REXLOG_INFO("HardwareProfile: reset graphics settings to recommended tier '{}'", preset.tier_id);
}

}  // namespace lavender_shift::platform
