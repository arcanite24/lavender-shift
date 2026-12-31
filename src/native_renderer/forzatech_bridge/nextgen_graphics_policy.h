#pragma once

#include <algorithm>
#include <array>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace lavender_shift::native_renderer::forzatech_bridge {

// ABI v30 ShiftRenderQualityPreset extension (matches shift/forzatech_render_extras.h).
inline constexpr uint8_t kQualityRetailNextGen = 7u;

// ABI v30 ShiftXb1AssetMaskBits at byte offset 50 of ShiftNativeGraphicsDesc.
inline constexpr uint8_t kXb1AssetSkyLuts = 1u << 0;
inline constexpr uint8_t kXb1AssetCarPbrVfx = 1u << 1;
inline constexpr uint8_t kXb1AssetWorldTex = 1u << 2;
inline constexpr uint8_t kXb1AssetCarModels = 1u << 3;
inline constexpr uint8_t kXb1AssetAudio = 1u << 4;
inline constexpr uint8_t kXb1AssetAll = 0x1Fu;
inline constexpr uint8_t kXb1AssetsCustomMask = 1u << 7;

// ABI-safe byte-50 xb1_asset_mask accessors that work seamlessly against both
// legacy headers (nextgen_pad[2]) and ABI v30 leap-wt headers (xb1_asset_mask).
template <typename DescT>
inline uint8_t GetDescXb1AssetMask(const DescT& d) noexcept {
  static_assert(sizeof(DescT) == 56u, "ABI v30 ShiftNativeGraphicsDesc size must be 56 bytes");
  static_assert(offsetof(DescT, wetness_override) == 52u,
                "ABI v30 ShiftNativeGraphicsDesc layout mismatch before wetness_override");
  if constexpr (requires(const DescT& x) { x.xb1_asset_mask; }) {
    return d.xb1_asset_mask;
  } else {
    uint8_t mask = 0u;
    std::memcpy(&mask, reinterpret_cast<const uint8_t*>(&d) + 50u, 1u);
    return mask;
  }
}

template <typename DescT>
inline void SetDescXb1AssetMask(DescT& d, uint8_t mask) noexcept {
  static_assert(sizeof(DescT) == 56u, "ABI v30 ShiftNativeGraphicsDesc size must be 56 bytes");
  static_assert(offsetof(DescT, wetness_override) == 52u,
                "ABI v30 ShiftNativeGraphicsDesc layout mismatch before wetness_override");
  if constexpr (requires(DescT& x) { x.xb1_asset_mask; }) {
    d.xb1_asset_mask = mask;
  } else {
    std::memcpy(reinterpret_cast<uint8_t*>(&d) + 50u, &mask, 1u);
  }
}

template <typename DescT>
inline uint8_t GetDescTerrainCliffsQuality(const DescT& d) noexcept {
  static_assert(sizeof(DescT) == 56u, "ABI v30 ShiftNativeGraphicsDesc size must be 56 bytes");
  static_assert(offsetof(DescT, wetness_override) == 52u,
                "ABI v30 ShiftNativeGraphicsDesc layout mismatch before wetness_override");
  if constexpr (requires(const DescT& x) { x.terrain_cliffs_quality; }) {
    return d.terrain_cliffs_quality;
  } else {
    uint8_t val = 0u;
    std::memcpy(&val, reinterpret_cast<const uint8_t*>(&d) + 51u, 1u);
    return val;
  }
}

template <typename DescT>
inline void SetDescTerrainCliffsQuality(DescT& d, uint8_t val) noexcept {
  static_assert(sizeof(DescT) == 56u, "ABI v30 ShiftNativeGraphicsDesc size must be 56 bytes");
  static_assert(offsetof(DescT, wetness_override) == 52u,
                "ABI v30 ShiftNativeGraphicsDesc layout mismatch before wetness_override");
  if constexpr (requires(DescT& x) { x.terrain_cliffs_quality; }) {
    d.terrain_cliffs_quality = val;
  } else {
    std::memcpy(reinterpret_cast<uint8_t*>(&d) + 51u, &val, 1u);
  }
}

// Compute ABI v30 xb1_asset_mask for a quality preset:
// - Strictly 0u on Retail Pure (4) and Low..Ultra (0..3).
// - SHIFT_XB1_ASSETS_CUSTOM_MASK | bits(0..4) on Custom (5), Next-Gen (6), Retail Next-Gen (7).
inline uint8_t BuildXb1AssetMaskForPreset(uint8_t quality_preset, bool sky_luts, bool car_pbr_vfx,
                                          bool world_textures, bool car_models,
                                          bool audio) noexcept {
  if (quality_preset != 5u && quality_preset != 6u && quality_preset != 7u) {
    return 0u;
  }
  uint8_t mask = kXb1AssetsCustomMask;
  if (sky_luts) mask |= kXb1AssetSkyLuts;
  if (car_pbr_vfx) mask |= kXb1AssetCarPbrVfx;
  if (world_textures) mask |= kXb1AssetWorldTex;
  if (car_models) mask |= kXb1AssetCarModels;
  if (audio) mask |= kXb1AssetAudio;
  return mask;
}

// Compute quality preset passed to shift_audio_set_xb1_quality:
// - Returns 4u (Retail Pure / XB1 audio disabled) whenever strict_retail is active,
//   quality_preset == 4u, or xb1_audio_enabled is false.
// - Maps Custom (5u) with xb1_audio_enabled == true to 6u so the XB1 audio mixer activates.
// - Passes quality_preset verbatim otherwise (0..3 disable XB1 audio; 6/7 enable it).
inline uint32_t ResolveXb1AudioQualityPreset(uint32_t quality_preset, bool strict_retail,
                                             bool xb1_audio_enabled) noexcept {
  if (strict_retail || quality_preset == 4u || !xb1_audio_enabled) {
    return 4u;
  }
  if (quality_preset == 5u) {
    return 6u;
  }
  return quality_preset;
}

enum class NextGenToggleKind : uint8_t {
  // 10 shader/AO toggles: display effective preset value on q!=5; adjusting on q!=5 seeds CUSTOM(5).
  kShaderTier = 0,
  // 2 live weather controls (WEATHER PRESET, SURFACE WETNESS): live on q=5/6/7; auto-seed on q=0..4.
  kLiveWeather = 1,
  // 5 XB1 HD Asset Pack toggles: live on q=5/6/7; display OFF and auto-seed on q=0..4.
  kXb1Asset = 2,
};

struct NextGenChoice {
  const char* label;
  const char* literal;
};

struct NextGenToggleSpec {
  const char* label;
  const char* cvar;
  const char* description;
  NextGenToggleKind kind;
  const char* companion_cvar;
  const char* companion_literal_desktop;
  const char* companion_literal_mobile;
  std::vector<NextGenChoice> choices;
};

inline constexpr std::array<const char*, 5> kXb1AssetCvars = {
    "lavender_native_xb1_sky_luts",
    "lavender_native_xb1_car_pbr_vfx",
    "lavender_native_xb1_world_textures",
    "lavender_native_xb1_car_models",
    "lavender_native_xb1_audio",
};

inline const std::vector<NextGenToggleSpec>& NextGenToggleCatalog() {
  static const std::vector<NextGenToggleSpec> kCatalog = {
      // 1. AMBIENT OCCLUSION
      {"AMBIENT OCCLUSION",
       "lavender_native_ssao",
       "Screen-space ambient occlusion tier. VB-GTAO (SOTA) uses visibility-bitmask horizon "
       "integration (default on Next-Gen & Retail Next-Gen; OFF on Retail Pure).",
       NextGenToggleKind::kShaderTier,
       nullptr,
       nullptr,
       nullptr,
       {{"OFF", "0"},
        {"LOW", "1"},
        {"MEDIUM", "2"},
        {"HIGH", "3"},
        {"ULTRA", "4"},
        {"VB-GTAO (SOTA)", "5"}}},
      // 2. DYNAMIC WEATHER
      {"DYNAMIC WEATHER",
       "lavender_native_weather",
       "Dynamic FH2 XB1 weather pipeline: wet road darkening, puddles with pre-forward SSR, "
       "rain streaks, ripples, and car body/glass water beading.",
       NextGenToggleKind::kShaderTier,
       nullptr,
       nullptr,
       nullptr,
       {{"OFF (RETAIL)", "0"},
        {"WETNESS ONLY", "1"},
        {"PUDDLES + SSR", "2"},
        {"FULL (RAIN/BEADS)", "3"}}},
      // 3. WEATHER PRESET
      {"WEATHER PRESET",
       "lavender_native_weather_preset",
       "Active weather condition cycle (applies live on Next-Gen, Retail Next-Gen, and Custom).",
       NextGenToggleKind::kLiveWeather,
       "lavender_native_weather",
       "3",
       "2",
       {{"DRY", "0"}, {"DYNAMIC", "1"}, {"OVERCAST", "2"}, {"RAIN", "3"}, {"STORM", "4"}}},
      // 4. SURFACE WETNESS
      {"SURFACE WETNESS",
       "lavender_native_wetness_override",
       "Manual road & car wetness override, or AUTO to track the live weather cycle.",
       NextGenToggleKind::kLiveWeather,
       "lavender_native_weather",
       "3",
       "2",
       {{"AUTO (WEATHER)", "-1.0"},
        {"0% DRY", "0.0"},
        {"25% DAMP", "0.25"},
        {"50% WET", "0.5"},
        {"75% PUDDLES", "0.75"},
        {"100% SOAKED", "1.0"}}},
      // 5. ATMOSPHERE SKY
      {"ATMOSPHERE SKY",
       "lavender_native_atmosphere",
       "Physically-based Rayleigh & Mie atmospheric sky scattering, night airglow, moon halo, "
       "and rain rainbow arcs.",
       NextGenToggleKind::kShaderTier,
       nullptr,
       nullptr,
       nullptr,
       {{"RETAIL", "0"}, {"RAYLEIGH + MIE", "1"}, {"FULL (+AIRGLOW/BOW)", "2"}}},
      // 6. CLOUD SHADOWS
      {"CLOUD SHADOWS",
       "lavender_native_cloud_shadows",
       "World-anchored drifting cloud shadow projection across terrain, roads, and vehicles.",
       NextGenToggleKind::kShaderTier,
       nullptr,
       nullptr,
       nullptr,
       {{"OFF", "0"}, {"SINGLE LAYER", "1"}, {"DUAL LAYER", "2"}}},
      // 7. PBR / IBL UPGRADE
      {"PBR / IBL UPGRADE",
       "lavender_native_pbr_ibl",
       "Enhanced PBR lighting with shadow clamp, grazing Fresnel specular AA, and dual-layer "
       "automotive clearcoat response.",
       NextGenToggleKind::kShaderTier,
       nullptr,
       nullptr,
       nullptr,
       {{"RETAIL", "0"}, {"SHADOW CLAMP + FRESNEL", "1"}, {"FULL (DUAL CLEARCOAT)", "2"}}},
      // 8. FOLIAGE SSS & WIND
      {"FOLIAGE SSS & WIND",
       "lavender_native_foliage",
       "Backlit subsurface scattering and 4-harmonic wind sway on trees, palms, and Mediterranean "
       "foliage.",
       NextGenToggleKind::kShaderTier,
       nullptr,
       nullptr,
       nullptr,
       {{"RETAIL", "0"}, {"BACKLIT SSS", "1"}, {"SSS + 4-HARMONIC WIND", "2"}}},
      // 9. HDR AA RESOLVE
      {"HDR AA RESOLVE",
       "lavender_native_hdr_aa",
       "HDR anti-aliasing resolve path: retail linear MSAA, XB1 tonemapped MSAA resolve, native "
       "TAA, or temporal upscaler Native AA.",
       NextGenToggleKind::kShaderTier,
       nullptr,
       nullptr,
       nullptr,
       {{"LINEAR MSAA", "0"},
        {"TONEMAP MSAA (XB1)", "1"},
        {"TAA NATIVE", "2"},
        {"UPSCALER NATIVE AA", "3"}}},
      // 10. BLOOM & GRADING
      {"BLOOM & GRADING",
       "lavender_native_bloom_grading",
       "Dual-band hue-preserving bloom, wet weather colour grading, and cockpit auto-exposure "
       "adaptation.",
       NextGenToggleKind::kShaderTier,
       nullptr,
       nullptr,
       nullptr,
       {{"RETAIL", "0"}, {"DUAL-BAND HUE CAP", "1"}, {"FULL (+WET/COCKPIT)", "2"}}},
      // 11. HEADLIGHT SHADOWS
      {"HEADLIGHT SHADOWS",
       "lavender_native_headlight_shadows",
       "Dynamic night-time spot shadow maps cast by player and nearest opponent headlights.",
       NextGenToggleKind::kShaderTier,
       nullptr,
       nullptr,
       nullptr,
       {{"OFF", "0"}, {"PLAYER ONLY (2)", "1"}, {"PLAYER + NEAREST (4)", "2"}}},
      // 12. WATER SHADING
      {"WATER SHADING",
       "lavender_native_water",
       "Enhanced 4-octave Mediterranean water normals, depth absorption, and shoreline reflections.",
       NextGenToggleKind::kShaderTier,
       nullptr,
       nullptr,
       nullptr,
       {{"RETAIL", "0"}, {"ENHANCED (4-OCTAVE)", "1"}}},
      // 13. HD CLIFFS & HILLSIDES
      {"HD CLIFFS & HILLSIDES",
       "lavender_native_hd_cliffs",
       "Xbox One 2K BC7/BC5 cliff & hillside rock textures, extended 240-420m hillside normal "
       "relief, and Spire noise-modulated grass-to-rock cliff transitions.",
       NextGenToggleKind::kShaderTier,
       nullptr,
       nullptr,
       nullptr,
       {{"RETAIL", "0"}, {"HD CLIFFS (XB1)", "1"}}},
      // 13. XB1 SKY, LUTS & LENS FLARE
      {"XB1 SKY, LUTS & LENS FLARE",
       "lavender_native_xb1_sky_luts",
       "XB1 HD Asset Pack Tier 1: TimeOfDay/WeatherManager curves, 16^3 colour LUTs, 4K cloud "
       "sheets, moon phases, and anamorphic lens flare.",
       NextGenToggleKind::kXb1Asset,
       "lavender_native_atmosphere",
       "1",
       "1",
       {{"OFF", "false"}, {"ON", "true"}}},
      // 14. XB1 HD CAR PBR & PARTICLES
      {"XB1 HD CAR PBR & PARTICLES",
       "lavender_native_xb1_car_pbr_vfx",
       "XB1 HD Asset Pack Tiers 2/3A/3C: high-res car PBR materials, glass/water cubemaps, "
       "per-car HD textures, and Particles.zip VFX.",
       NextGenToggleKind::kXb1Asset,
       "lavender_native_pbr_ibl",
       "1",
       "1",
       {{"OFF", "false"}, {"ON", "true"}}},
      // 15. XB1 HD WORLD TEXTURES
      {"XB1 HD WORLD TEXTURES",
       "lavender_native_xb1_world_textures",
       "XB1 HD Asset Pack Tier 3B: mounted 1K-2K BC7/BC5 Southern Europe road, foliage, and "
       "architecture texture upgrades.",
       NextGenToggleKind::kXb1Asset,
       "lavender_native_pbr_ibl",
       "1",
       "1",
       {{"OFF", "false"}, {"ON", "true"}}},
      // 16. XB1 HIGH-POLY CAR MODELS
      {"XB1 HIGH-POLY CAR MODELS",
       "lavender_native_xb1_car_models",
       "XB1 HD Asset Pack Tier 4: high-polygon XB1 car exterior/cockpit .modelbin & .materialbin "
       "geometry.",
       NextGenToggleKind::kXb1Asset,
       "lavender_native_pbr_ibl",
       "1",
       "1",
       {{"OFF", "false"}, {"ON", "true"}}},
      // 17. XB1 HD WEATHER & TIRE AUDIO
      {"XB1 HD WEATHER & TIRE AUDIO",
       "lavender_native_xb1_audio",
       "XB1 HD Asset Pack Audio: FSB5 XMA2 rain/thunder, wet & dry tire roll/skid, and Southern "
       "Europe outdoor quad ambience.",
       NextGenToggleKind::kXb1Asset,
       nullptr,
       nullptr,
       nullptr,
       {{"OFF", "false"}, {"ON", "true"}}},
  };
  return kCatalog;
}

inline std::optional<double> ParsePolicyNumber(std::string_view text) {
  const std::string copy(text);
  char* end = nullptr;
  const double value = std::strtod(copy.c_str(), &end);
  if (copy.empty() || end != copy.c_str() + copy.size()) {
    return std::nullopt;
  }
  return value;
}

inline bool PolicySameValue(std::string_view a, std::string_view b) {
  const auto na = ParsePolicyNumber(a);
  const auto nb = ParsePolicyNumber(b);
  if (na && nb) {
    return *na == *nb;
  }
  return a.size() == b.size() &&
         std::equal(a.begin(), a.end(), b.begin(), [](char x, char y) {
           return std::tolower(static_cast<unsigned char>(x)) ==
                  std::tolower(static_cast<unsigned char>(y));
         });
}

inline int ParseQualityPresetInt(std::string_view text, int fallback = 4) {
  const auto num = ParsePolicyNumber(text);
  if (!num) return fallback;
  const int v = int(*num);
  return (v >= 0 && v <= 7) ? v : fallback;
}

// Compute the true effective string value displayed for any of the 17 Next-Gen toggles
// under the active quality preset (0..7).
inline std::string EffectiveNextGenToggleValue(const NextGenToggleSpec& spec, int quality_preset,
                                               bool mobile, std::string_view live_value) {
  if (quality_preset == 5) {
    return std::string(live_value);
  }
  const bool is_nextgen = (quality_preset == 6 || quality_preset == 7);
  if (spec.kind == NextGenToggleKind::kLiveWeather) {
    if (is_nextgen) {
      return std::string(live_value);
    }
    if (std::string_view(spec.cvar) == "lavender_native_wetness_override") {
      return "-1.0";
    }
    return "0";
  }
  if (spec.kind == NextGenToggleKind::kXb1Asset) {
    if (is_nextgen) {
      return std::string(live_value);
    }
    return "false";
  }
  // kShaderTier (10 shader/AO toggles):
  const std::string_view cvar(spec.cvar);
  if (cvar == "lavender_native_ssao") {
    if (is_nextgen) return "5";
    if (quality_preset == 3) return mobile ? "3" : "4";
    if (quality_preset == 2) return mobile ? "0" : "3";
    if (quality_preset == 1) return mobile ? "0" : "1";
    return "0";  // Low (0) & Retail Pure (4)
  }
  if (!is_nextgen) {
    return "0";
  }
  if (cvar == "lavender_native_weather") return mobile ? "2" : "3";
  if (cvar == "lavender_native_atmosphere") return "2";
  if (cvar == "lavender_native_cloud_shadows") return mobile ? "1" : "2";
  if (cvar == "lavender_native_pbr_ibl") return "2";
  if (cvar == "lavender_native_foliage") return "2";
  if (cvar == "lavender_native_hdr_aa") return "1";
  if (cvar == "lavender_native_bloom_grading") return "2";
  if (cvar == "lavender_native_headlight_shadows") return mobile ? "1" : "2";
  if (cvar == "lavender_native_water") return "1";
  if (cvar == "lavender_native_hd_cliffs") return "1";
  return "0";
}

inline int FindNextGenChoiceIndex(const NextGenToggleSpec& spec, std::string_view effective_value) {
  for (size_t i = 0; i < spec.choices.size(); ++i) {
    if (PolicySameValue(effective_value, spec.choices[i].literal)) {
      return int(i);
    }
  }
  return -1;
}

inline std::string EffectiveNextGenToggleLabel(const NextGenToggleSpec& spec, int quality_preset,
                                               bool mobile, std::string_view live_value) {
  const std::string eff = EffectiveNextGenToggleValue(spec, quality_preset, mobile, live_value);
  const int idx = FindNextGenChoiceIndex(spec, eff);
  return idx >= 0 ? std::string(spec.choices[size_t(idx)].label) : std::string("CUSTOM");
}

// Resolve tonemapper and max_lod fields for ShiftNativeGraphicsDesc:
// - Strictly 0u on Retail Pure (q=4) to guarantee authentic Xbox 360 retail parity.
// - Passed through live on all non-Retail Native presets (q=0..3, 5, 6, 7).
inline uint8_t ResolveNativeTonemapperForPreset(uint8_t quality_preset,
                                                uint8_t requested) noexcept {
  if (quality_preset == 4u) return 0u;
  return requested <= 3u ? requested : 0u;
}

inline uint8_t ResolveNativeMaxLodForPreset(uint8_t quality_preset, bool requested) noexcept {
  if (quality_preset == 4u) return 0u;
  return requested ? 1u : 0u;
}

inline bool IsNonRetailOverrideLocked(int quality_preset) noexcept {
  return quality_preset == 4;
}

inline std::string EffectiveTonemapperLabel(int quality_preset, std::string_view live_value) {
  static constexpr std::array<const char*, 4> kLabels = {
      "HABLE (RETAIL)",
      "AGX",
      "GT FILMIC",
      "PBR NEUTRAL",
  };
  if (quality_preset == 4) {
    return kLabels[0];
  }
  const auto num = ParsePolicyNumber(live_value);
  const int idx = (num && *num >= 0.0 && *num <= 3.0) ? int(*num) : 0;
  return kLabels[size_t(idx)];
}

inline std::string EffectiveMaxLodLabel(int quality_preset, std::string_view live_value) {
  if (quality_preset == 4) {
    return "OFF";
  }
  return (PolicySameValue(live_value, "true") || PolicySameValue(live_value, "1")) ? "ON" : "OFF";
}

// Seed all granular + Next-Gen + 5 XB1 Asset Pack CVARs when transitioning from `prev_q` -> CUSTOM(5).
inline std::vector<std::pair<const char*, const char*>> SeedCustomSettingsFromPreset(int prev_q,
                                                                                     bool mobile) {
  const bool is_ultra = (prev_q == 3 || prev_q == 6);
  const bool is_high = (prev_q == 2);
  const bool is_med = (prev_q == 1);
  const bool is_retail = (prev_q == 4);
  const bool is_retail_ng = (prev_q == 7);
  const bool is_retail_base = (is_retail || is_retail_ng);
  const bool is_nextgen = (prev_q == 6 || is_retail_ng);

  const char* ssao = is_nextgen         ? "5"
                     : (prev_q == 3)    ? (mobile ? "3" : "4")
                     : is_high          ? (mobile ? "0" : "3")
                     : (is_med && !mobile) ? "1"
                                        : "0";
  const char* xb1_seed = is_nextgen ? "true" : "false";

  std::vector<std::pair<const char*, const char*>> out = {
      {"lavender_native_ssao", ssao},
      {"lavender_native_contact_shadows",
       (is_ultra || (is_high && !mobile) || (is_med && !mobile)) ? "true" : "false"},
      {"lavender_native_ssr", mobile ? "0" : (prev_q == 3 ? "2" : is_high ? "1" : "0")},
      {"lavender_native_volumetric_fog",
       mobile ? (is_ultra ? "1" : "0") : (prev_q == 3 ? "2" : (prev_q == 6 || is_high) ? "1" : "0")},
      {"lavender_native_shadow_pcss",
       (is_ultra || is_high || (is_med && !mobile)) ? "true" : "false"},
      {"lavender_native_shadow_distance", is_ultra ? "2" : is_high ? "1" : "0"},
      {"lavender_native_vrs", (is_retail_base || is_ultra) ? "false" : "true"},
      {"lavender_native_hex_tiling", (!mobile && (is_ultra || is_high)) ? "true" : "false"},
      {"lavender_native_model_lod",
       (is_ultra || (is_retail_base && !mobile)) ? "3"
       : is_high                                 ? "2"
       : (is_med || is_retail_base)              ? "1"
                                                 : "0"},
      {"lavender_native_draw_distance",
       (is_ultra || (is_retail_base && !mobile)) ? "3"
       : is_high                                 ? "2"
       : (is_med || is_retail_base)              ? "1"
                                                 : "0"},
      {"lavender_native_car_detail",
       (is_ultra || (is_retail_base && !mobile) || (is_high && !mobile)) ? "true" : "false"},
      {"lavender_native_weather", is_nextgen ? (mobile ? "2" : "3") : "0"},
      {"lavender_native_atmosphere", is_nextgen ? "2" : "0"},
      {"lavender_native_cloud_shadows", is_nextgen ? (mobile ? "1" : "2") : "0"},
      {"lavender_native_pbr_ibl", is_nextgen ? "2" : "0"},
      {"lavender_native_foliage", is_nextgen ? "2" : "0"},
      {"lavender_native_hdr_aa", is_nextgen ? "1" : "0"},
      {"lavender_native_bloom_grading", is_nextgen ? "2" : "0"},
      {"lavender_native_headlight_shadows", is_nextgen ? (mobile ? "1" : "2") : "0"},
      {"lavender_native_water", is_nextgen ? "1" : "0"},
      {"lavender_native_hd_cliffs", is_nextgen ? "1" : "0"},
      {"lavender_native_xb1_sky_luts", xb1_seed},
      {"lavender_native_xb1_car_pbr_vfx", xb1_seed},
      {"lavender_native_xb1_world_textures", xb1_seed},
      {"lavender_native_xb1_car_models", xb1_seed},
      {"lavender_native_xb1_audio", xb1_seed},
  };
  if (is_retail) {
    // Retail Pure locks tonemapper=Hable and max_lod=OFF; seed those explicitly on q=4 -> CUSTOM.
    // Non-Retail presets expose TONEMAPPER and MAX LOD live, so preserve the user's live values.
    out.emplace_back("lavender_native_tonemapper", "0");
    out.emplace_back("lavender_native_max_lod", "false");
  }
  return out;
}

struct NextGenToggleStepResult {
  bool switched_to_custom = false;
  const char* chosen_label = "";
  const char* chosen_literal = "";
};

// Apply one left/right step on any of the 17 Next-Gen toggles:
// - Steps relative to the true effective value for the active preset (never stale 0!).
// - On q=6/q=7, WEATHER PRESET, SURFACE WETNESS, and all 5 XB1 * toggles apply LIVE directly
//   without leaving q=6/q=7.
// - On q!=5 for the 10 shader/AO toggles (and on q=0..4 for weather/XB1 toggles), seeds CUSTOM(5)
//   from prev_q first, applies the chosen value (plus companion Next-Gen enable when activating
//   weather/XB1 assets from q=0..4), and switches quality preset -> 5.
template <typename GetFn, typename SetFn>
inline NextGenToggleStepResult ApplyNextGenToggleAdjust(const NextGenToggleSpec& spec,
                                                        int direction, bool mobile,
                                                        GetFn&& get_live, SetFn&& set_both) {
  const int prev_q = ParseQualityPresetInt(get_live("lavender_native_renderer_quality"), 4);
  const std::string eff =
      EffectiveNextGenToggleValue(spec, prev_q, mobile, get_live(spec.cvar));
  const int count = int(spec.choices.size());
  const int current = FindNextGenChoiceIndex(spec, eff);
  const int next = current < 0 ? 0 : ((current + direction) % count + count) % count;
  const NextGenChoice& chosen = spec.choices[size_t(next)];

  const bool stay_on_preset =
      (prev_q == 5) ||
      ((spec.kind == NextGenToggleKind::kLiveWeather || spec.kind == NextGenToggleKind::kXb1Asset) &&
       (prev_q == 6 || prev_q == 7));

  NextGenToggleStepResult res{};
  res.chosen_label = chosen.label;
  res.chosen_literal = chosen.literal;

  if (!stay_on_preset) {
    for (const auto& [key, literal] : SeedCustomSettingsFromPreset(prev_q, mobile)) {
      set_both(key, literal);
    }
    if (spec.kind == NextGenToggleKind::kXb1Asset && PolicySameValue(chosen.literal, "true") &&
        spec.companion_cvar != nullptr) {
      const char* comp_lit =
          mobile ? spec.companion_literal_mobile : spec.companion_literal_desktop;
      if (comp_lit != nullptr) {
        set_both(spec.companion_cvar, comp_lit);
      }
    } else if (spec.kind == NextGenToggleKind::kLiveWeather && spec.companion_cvar != nullptr) {
      const char* comp_lit =
          mobile ? spec.companion_literal_mobile : spec.companion_literal_desktop;
      if (comp_lit != nullptr) {
        set_both(spec.companion_cvar, comp_lit);
      }
    }
    set_both(spec.cvar, chosen.literal);
    set_both("lavender_native_renderer_quality", "5");
    res.switched_to_custom = true;
    return res;
  }

  set_both(spec.cvar, chosen.literal);
  res.switched_to_custom = false;
  return res;
}

}  // namespace lavender_shift::native_renderer::forzatech_bridge
