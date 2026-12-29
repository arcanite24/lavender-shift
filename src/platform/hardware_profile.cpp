#include "platform/hardware_profile.h"

#include <string>
#include <string_view>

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

}  // namespace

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
  return BuildRecommendedHardwarePreset(gpu);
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
  };
  for (const auto& [name, literal] : kNextGenReset) {
    rex::cvar::SetFlagByName(name, literal);
    config.Set(name, literal);
  }
  config.Save();
  REXLOG_INFO("HardwareProfile: reset graphics settings to recommended tier '{}'", preset.tier_id);
}

}  // namespace lavender_shift::platform
