#pragma once

#include <algorithm>
#include <cctype>
#include <initializer_list>
#include <string>
#include <string_view>

#include "platform/hardware_profile.h"

namespace lavender_shift::platform {
namespace detail {

inline std::string ToLowerAsciiPolicy(std::string_view s) {
  std::string out(s);
  std::transform(out.begin(), out.end(), out.begin(),
                 [](unsigned char c) { return char(std::tolower(c)); });
  return out;
}

inline bool ContainsAnyPolicy(std::string_view hay,
                              std::initializer_list<std::string_view> needles) {
  for (std::string_view n : needles) {
    if (hay.find(n) != std::string_view::npos) return true;
  }
  return false;
}

}  // namespace detail

inline HardwareTier ClassifyHardwareGpu(const HardwareGpuInfo& gpu) {
  const std::string name = detail::ToLowerAsciiPolicy(gpu.device_name);

  if (gpu.is_android) {
    // Snapdragon 8 Elite (Adreno 830 / 840 / 850)
    if (detail::ContainsAnyPolicy(name, {"adreno (tm) 8", "adreno 83", "adreno 84", "adreno 85",
                                         "a830", "a840", "a850", "830", "840", "850"}) &&
        detail::ContainsAnyPolicy(name, {"adreno", "turnip", "freedreno", "qualcomm"})) {
      return HardwareTier::kAndroidFlagship8Elite;
    }
    // Snapdragon 8 Gen 2 / 8 Gen 3 / 8s Gen 3 (Adreno 730/735/740/750) or flagship Mali/Xclipse
    if (detail::ContainsAnyPolicy(name,
                                  {"adreno (tm) 74", "adreno (tm) 75", "adreno (tm) 73",
                                   "adreno 74", "adreno 75", "adreno 73", "740", "750", "735",
                                   "730", "immortalis-g720", "immortalis-g925", "xclipse 940",
                                   "xclipse 950"})) {
      return HardwareTier::kAndroidHighEnd;
    }
    return HardwareTier::kAndroidMidLow;
  }

  // Desktop / PC Handheld classification.
  constexpr uint64_t kGiB = 1024ull * 1024ull * 1024ull;
  if (gpu.is_discrete) {
    const bool flagship_name = detail::ContainsAnyPolicy(
        name, {"rtx 4070", "rtx 4080", "rtx 4090", "rtx 5070", "rtx 5080", "rtx 5090",
               "rx 7800", "rx 7900", "rx 9070", "rx 9080", "rx 6800", "rx 6900", "rx 6950",
               "rtx 3080", "rtx 3090"});
    if (flagship_name || gpu.vram_bytes >= 11ull * kGiB) {
      return HardwareTier::kDesktopUltra;
    }
    return HardwareTier::kDesktopHigh;
  }

  // Integrated GPU: ROG Ally / Ally X (780M/890M), Steam Deck (VanGogh), Intel Arc/Iris iGPU.
  return HardwareTier::kPcHandheld;
}

inline HardwarePreset BuildRecommendedHardwarePreset(const HardwareGpuInfo& gpu,
                                                     bool air_cooled_android = false) {
  HardwarePreset p;
  p.tier = ClassifyHardwareGpu(gpu);

  switch (p.tier) {
    case HardwareTier::kAndroidFlagship8Elite:
      p.tier_id = "android_8elite";
      p.tier_label = "ANDROID FLAGSHIP (8 ELITE)";
      p.settings = {
          {"lavender_native_renderer", "\"native\""},
          {"lavender_native_renderer_bypass_stage", "4"},
          {"lavender_native_target_width", "1920"},
          {"lavender_native_target_height", "1080"},
          {"lavender_native_aspect", "\"auto\""},
          {"present_effect", "\"bilinear\""},
          {"present_fsr_quality_mode", "\"nativeaa\""},
          {"lavender_native_render_scale_pct", "100"},
          {"present_fsr_sharpness_reduction", "0.5"},
          {"present_frame_generation", "\"off\""},
          {"lavender_native_renderer_quality", "2"},
          {"lavender_native_renderer_msaa", "2"},
          {"lavender_native_model_lod", "2"},
          {"lavender_native_draw_distance", "2"},
          {"lavender_native_max_lod", "false"},
          {"swap_post_effect", "\"none\""},
          {"lavender_native_anisotropy", "8"},
          {"lavender_native_renderer_shadow_size", "2048"},
          {"lavender_native_renderer_shadow_cascades", "2"},
          {"lavender_native_vrs", "true"},
          {"lavender_frame_rate", "\"60\""},
          {"host_present_fps_limit", "0"},
          {"android_gpu_turbo", air_cooled_android ? "true" : "false"},
      };
      break;

    case HardwareTier::kAndroidHighEnd:
      p.tier_id = "android_high";
      p.tier_label = "ANDROID HIGH (8 GEN 2/3)";
      p.settings = {
          {"lavender_native_renderer", "\"native\""},
          {"lavender_native_renderer_bypass_stage", "4"},
          {"lavender_native_target_width", "1920"},
          {"lavender_native_target_height", "1080"},
          {"lavender_native_aspect", "\"auto\""},
          {"present_effect", "\"bilinear\""},
          {"present_fsr_quality_mode", "\"nativeaa\""},
          {"lavender_native_render_scale_pct", "100"},
          {"present_fsr_sharpness_reduction", "0.5"},
          {"present_frame_generation", "\"off\""},
          {"lavender_native_renderer_quality", "2"},
          {"lavender_native_renderer_msaa", "2"},
          {"lavender_native_model_lod", "2"},
          {"lavender_native_draw_distance", "2"},
          {"lavender_native_max_lod", "false"},
          {"swap_post_effect", "\"none\""},
          {"lavender_native_anisotropy", "8"},
          {"lavender_native_renderer_shadow_size", "1024"},
          {"lavender_native_renderer_shadow_cascades", "2"},
          {"lavender_native_vrs", "true"},
          {"lavender_frame_rate", "\"60\""},
          {"host_present_fps_limit", "0"},
          {"android_gpu_turbo", air_cooled_android ? "true" : "false"},
      };
      break;

    case HardwareTier::kAndroidMidLow:
      p.tier_id = "android_balanced";
      p.tier_label = "ANDROID BALANCED";
      p.settings = {
          {"lavender_native_renderer", "\"native\""},
          {"lavender_native_renderer_bypass_stage", "4"},
          {"lavender_native_target_width", "1280"},
          {"lavender_native_target_height", "720"},
          {"lavender_native_aspect", "\"auto\""},
          {"present_effect", "\"sgsr2\""},
          {"present_fsr_quality_mode", "\"auto\""},
          {"lavender_native_render_scale_pct", "85"},
          {"present_fsr_sharpness_reduction", "0.5"},
          {"present_frame_generation", "\"off\""},
          {"lavender_native_renderer_quality", "0"},
          {"lavender_native_renderer_msaa", "1"},
          {"lavender_native_model_lod", "0"},
          {"lavender_native_draw_distance", "0"},
          {"lavender_native_max_lod", "false"},
          {"swap_post_effect", "\"none\""},
          {"lavender_native_anisotropy", "2"},
          {"lavender_native_renderer_shadow_size", "1024"},
          {"lavender_native_renderer_shadow_cascades", "2"},
          {"lavender_native_vrs", "true"},
          {"lavender_frame_rate", "\"60\""},
          {"host_present_fps_limit", "0"},
          {"android_gpu_turbo", air_cooled_android ? "true" : "false"},
      };
      break;

    case HardwareTier::kDesktopUltra: {
      p.tier_id = "desktop_ultra";
      p.tier_label = "DESKTOP ULTRA";
      const char* upscaler = gpu.has_dlss ? "\"dlss\"" : (gpu.has_fsr3 ? "\"fsr3\"" : "\"taa\"");
      p.settings = {
          {"lavender_native_renderer", "\"native\""},
          {"lavender_native_renderer_bypass_stage", "4"},
          {"lavender_native_target_width", "0"},
          {"lavender_native_target_height", "0"},
          {"lavender_native_aspect", "\"auto\""},
          {"present_effect", upscaler},
          {"present_fsr_quality_mode", "\"nativeaa\""},
          {"lavender_native_render_scale_pct", "100"},
          {"present_fsr_sharpness_reduction", "0.5"},
          {"present_frame_generation", "\"off\""},
          {"lavender_native_renderer_quality", "4"},
          {"lavender_native_renderer_msaa", "4"},
          {"lavender_native_model_lod", "3"},
          {"lavender_native_draw_distance", "3"},
          {"lavender_native_max_lod", "false"},
          {"swap_post_effect", "\"none\""},
          {"lavender_native_anisotropy", "16"},
          {"lavender_native_renderer_shadow_size", "2048"},
          {"lavender_native_renderer_shadow_cascades", "3"},
          {"lavender_native_vrs", "false"},
          {"lavender_frame_rate", "\"display\""},
          {"host_present_fps_limit", "0"},
      };
      break;
    }

    case HardwareTier::kDesktopHigh: {
      p.tier_id = "desktop_high";
      p.tier_label = "DESKTOP HIGH";
      const char* upscaler = gpu.has_dlss ? "\"dlss\"" : (gpu.has_fsr3 ? "\"fsr3\"" : "\"taa\"");
      p.settings = {
          {"lavender_native_renderer", "\"native\""},
          {"lavender_native_renderer_bypass_stage", "4"},
          {"lavender_native_target_width", "0"},
          {"lavender_native_target_height", "0"},
          {"lavender_native_aspect", "\"auto\""},
          {"present_effect", upscaler},
          {"present_fsr_quality_mode", "\"quality\""},
          {"lavender_native_render_scale_pct", "100"},
          {"present_fsr_sharpness_reduction", "0.5"},
          {"present_frame_generation", "\"off\""},
          {"lavender_native_renderer_quality", "2"},
          {"lavender_native_renderer_msaa", "1"},
          {"lavender_native_model_lod", "2"},
          {"lavender_native_draw_distance", "2"},
          {"lavender_native_max_lod", "false"},
          {"swap_post_effect", "\"none\""},
          {"lavender_native_anisotropy", "8"},
          {"lavender_native_renderer_shadow_size", "2048"},
          {"lavender_native_renderer_shadow_cascades", "2"},
          {"lavender_native_vrs", "false"},
          {"lavender_frame_rate", "\"display\""},
          {"host_present_fps_limit", "0"},
      };
      break;
    }

    case HardwareTier::kPcHandheld: {
      p.tier_id = "pc_handheld";
      p.tier_label = "PC HANDHELD";
      const char* upscaler = gpu.has_fsr3 ? "\"fsr3\"" : "\"sgsr2\"";
      p.settings = {
          {"lavender_native_renderer", "\"native\""},
          {"lavender_native_renderer_bypass_stage", "4"},
          {"lavender_native_target_width", "0"},
          {"lavender_native_target_height", "0"},
          {"lavender_native_aspect", "\"auto\""},
          {"present_effect", upscaler},
          {"present_fsr_quality_mode", "\"auto\""},
          {"lavender_native_render_scale_pct", "85"},
          {"present_fsr_sharpness_reduction", "0.5"},
          {"present_frame_generation", "\"off\""},
          {"lavender_native_renderer_quality", "1"},
          {"lavender_native_renderer_msaa", "1"},
          {"lavender_native_model_lod", "1"},
          {"lavender_native_draw_distance", "1"},
          {"lavender_native_max_lod", "false"},
          {"swap_post_effect", "\"none\""},
          {"lavender_native_anisotropy", "4"},
          {"lavender_native_renderer_shadow_size", "1024"},
          {"lavender_native_renderer_shadow_cascades", "2"},
          {"lavender_native_vrs", "true"},
          {"lavender_frame_rate", "\"display\""},
          {"host_present_fps_limit", "0"},
      };
      break;
    }
  }

  return p;
}

}  // namespace lavender_shift::platform
