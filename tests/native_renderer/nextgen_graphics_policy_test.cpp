#include "native_renderer/forzatech_bridge/fh2_l8_promotion.h"
#include "native_renderer/forzatech_bridge/nextgen_graphics_policy.h"

#if defined(LAVENDER_SHIFT_HAS_FORZATECH_RENDER) && LAVENDER_SHIFT_HAS_FORZATECH_RENDER
#include <shift/forzatech_render_api.h>
#include "native_renderer/forzatech_bridge/parity_bundle_writer.h"
#endif

#include <array>
#include <cassert>
#include <cstdint>
#include <cstring>
#include <set>
#include <string>
#include <string_view>
#include <unordered_map>

namespace {

using namespace lavender_shift::native_renderer::forzatech_bridge;

const NextGenToggleSpec& FindSpec(std::string_view label) {
  for (const auto& spec : NextGenToggleCatalog()) {
    if (spec.label == label) return spec;
  }
  assert(false && "Missing expected Next-Gen toggle label in catalog");
  return NextGenToggleCatalog().front();
}

void TestCatalogExact17AndZeroDuplicates() {
  const auto& cat = NextGenToggleCatalog();
  assert(cat.size() == 18u);

  static constexpr std::array<const char*, 18> kExpectedLabels = {
      "AMBIENT OCCLUSION",
      "DYNAMIC WEATHER",
      "WEATHER PRESET",
      "SURFACE WETNESS",
      "ATMOSPHERE SKY",
      "CLOUD SHADOWS",
      "PBR / IBL UPGRADE",
      "FOLIAGE SSS & WIND",
      "HDR AA RESOLVE",
      "BLOOM & GRADING",
      "HEADLIGHT SHADOWS",
      "WATER SHADING",
      "HD CLIFFS & HILLSIDES",
      "XB1 SKY, LUTS & LENS FLARE",
      "XB1 HD CAR PBR & PARTICLES",
      "XB1 HD WORLD TEXTURES",
      "XB1 HIGH-POLY CAR MODELS",
      "XB1 HD WEATHER & TIRE AUDIO",
  };

  // Remaining CUSTOM-only granular labels in settings_menu.cpp (must not overlap with the 17;
  // TONEMAPPER and MAX LOD are exposed on all Native presets with zero duplicates on q=5).
  static constexpr std::array<const char*, 12> kCustomOnlyLabels = {
      "CONTACT SHADOWS",
      "SCREEN-SPACE REFLECTIONS",
      "VOLUMETRIC FOG",
      "VELOCITY MOTION BLUR",
      "VARIABLE RATE SHADING",
      "SOFT SHADOWS (PCSS)",
      "SHADOW DISTANCE",
      "MODEL LOD",
      "DRAW DISTANCE",
      "TEXTURE RESOLUTION CAP",
      "CAR DETAIL",
      "HEX TILING",
  };

  std::set<std::string> seen_labels;
  std::set<std::string> seen_cvars;
  size_t shader_count = 0u;
  size_t weather_count = 0u;
  size_t xb1_count = 0u;

  for (size_t i = 0; i < cat.size(); ++i) {
    assert(std::string_view(cat[i].label) == kExpectedLabels[i]);
    assert(cat[i].cvar != nullptr && cat[i].cvar[0] != '\0');
    assert(cat[i].description != nullptr && cat[i].description[0] != '\0');
    assert(!cat[i].choices.empty());
    assert(seen_labels.insert(cat[i].label).second);
    assert(seen_cvars.insert(cat[i].cvar).second);
    if (cat[i].kind == NextGenToggleKind::kShaderTier) ++shader_count;
    if (cat[i].kind == NextGenToggleKind::kLiveWeather) ++weather_count;
    if (cat[i].kind == NextGenToggleKind::kXb1Asset) ++xb1_count;
  }
  assert(shader_count == 11u);
  assert(weather_count == 2u);
  assert(xb1_count == 5u);

  for (const char* custom_label : kCustomOnlyLabels) {
    assert(seen_labels.count(custom_label) == 0u);
  }
}

void TestEffectiveDisplayAcrossPresets() {
  // Even when underlying CVARs hold stale values (e.g. XB1 bools = true, shaders = 2),
  // Retail Pure (q=4) and Low..Ultra (q=0..3) MUST display true effective values!
  const auto& ao = FindSpec("AMBIENT OCCLUSION");
  const auto& weather = FindSpec("DYNAMIC WEATHER");
  const auto& wpreset = FindSpec("WEATHER PRESET");
  const auto& wetness = FindSpec("SURFACE WETNESS");
  const auto& atmo = FindSpec("ATMOSPHERE SKY");
  const auto& clouds = FindSpec("CLOUD SHADOWS");
  const auto& pbr = FindSpec("PBR / IBL UPGRADE");
  const auto& foliage = FindSpec("FOLIAGE SSS & WIND");
  const auto& hdraa = FindSpec("HDR AA RESOLVE");
  const auto& bloom = FindSpec("BLOOM & GRADING");
  const auto& hl = FindSpec("HEADLIGHT SHADOWS");
  const auto& water = FindSpec("WATER SHADING");
  const auto& cliffs = FindSpec("HD CLIFFS & HILLSIDES");

  // Retail Pure (q=4): all 11 shader/AO toggles OFF/RETAIL, weather DRY/AUTO, all 5 XB1 OFF.
  assert(EffectiveNextGenToggleLabel(ao, 4, false, "5") == "OFF");
  assert(EffectiveNextGenToggleLabel(weather, 4, false, "3") == "OFF (RETAIL)");
  assert(EffectiveNextGenToggleLabel(wpreset, 4, false, "4") == "DRY");
  assert(EffectiveNextGenToggleLabel(wetness, 4, false, "1.0") == "AUTO (WEATHER)");
  assert(EffectiveNextGenToggleLabel(atmo, 4, false, "2") == "RETAIL");
  assert(EffectiveNextGenToggleLabel(clouds, 4, false, "2") == "OFF");
  assert(EffectiveNextGenToggleLabel(pbr, 4, false, "2") == "RETAIL");
  assert(EffectiveNextGenToggleLabel(foliage, 4, false, "2") == "RETAIL");
  assert(EffectiveNextGenToggleLabel(hdraa, 4, false, "1") == "LINEAR MSAA");
  assert(EffectiveNextGenToggleLabel(bloom, 4, false, "2") == "RETAIL");
  assert(EffectiveNextGenToggleLabel(hl, 4, false, "2") == "OFF");
  assert(EffectiveNextGenToggleLabel(water, 4, false, "1") == "RETAIL");
  assert(EffectiveNextGenToggleLabel(cliffs, 4, false, "1") == "RETAIL");
  assert(EffectiveNextGenToggleLabel(cliffs, 6, false, "0") == "HD CLIFFS (XB1)");
  assert(EffectiveNextGenToggleLabel(cliffs, 7, false, "0") == "HD CLIFFS (XB1)");
  for (const auto& spec : NextGenToggleCatalog()) {
    if (spec.kind == NextGenToggleKind::kXb1Asset) {
      for (int q : {0, 1, 2, 3, 4}) {
        assert(EffectiveNextGenToggleLabel(spec, q, false, "true") == "OFF");
      }
      // On q=6/q=7/q=5, XB1 toggles reflect live CVAR state!
      for (int q : {5, 6, 7}) {
        assert(EffectiveNextGenToggleLabel(spec, q, false, "true") == "ON");
        assert(EffectiveNextGenToggleLabel(spec, q, false, "false") == "OFF");
      }
    }
  }

  // Low..Ultra AO tiers (desktop vs mobile).
  assert(EffectiveNextGenToggleLabel(ao, 0, false, "5") == "OFF");
  assert(EffectiveNextGenToggleLabel(ao, 1, false, "5") == "LOW");
  assert(EffectiveNextGenToggleLabel(ao, 2, false, "5") == "HIGH");
  assert(EffectiveNextGenToggleLabel(ao, 3, false, "5") == "ULTRA");
  assert(EffectiveNextGenToggleLabel(ao, 1, true, "5") == "OFF");
  assert(EffectiveNextGenToggleLabel(ao, 2, true, "5") == "OFF");
  assert(EffectiveNextGenToggleLabel(ao, 3, true, "5") == "HIGH");

  // Next-Gen (q=6) and Retail Next-Gen (q=7): full Next-Gen values even with stale 0 CVARs!
  for (int q : {6, 7}) {
    assert(EffectiveNextGenToggleLabel(ao, q, false, "0") == "VB-GTAO (SOTA)");
    assert(EffectiveNextGenToggleLabel(weather, q, false, "0") == "FULL (RAIN/BEADS)");
    assert(EffectiveNextGenToggleLabel(weather, q, true, "0") == "PUDDLES + SSR");
    assert(EffectiveNextGenToggleLabel(wpreset, q, false, "4") == "STORM");
    assert(EffectiveNextGenToggleLabel(wetness, q, false, "0.75") == "75% PUDDLES");
    assert(EffectiveNextGenToggleLabel(atmo, q, false, "0") == "FULL (+AIRGLOW/BOW)");
    assert(EffectiveNextGenToggleLabel(clouds, q, false, "0") == "DUAL LAYER");
    assert(EffectiveNextGenToggleLabel(clouds, q, true, "0") == "SINGLE LAYER");
    assert(EffectiveNextGenToggleLabel(pbr, q, false, "0") == "FULL (DUAL CLEARCOAT)");
    assert(EffectiveNextGenToggleLabel(foliage, q, false, "0") == "SSS + 4-HARMONIC WIND");
    assert(EffectiveNextGenToggleLabel(hdraa, q, false, "0") == "TONEMAP MSAA (XB1)");
    assert(EffectiveNextGenToggleLabel(bloom, q, false, "0") == "FULL (+WET/COCKPIT)");
    assert(EffectiveNextGenToggleLabel(hl, q, false, "0") == "PLAYER + NEAREST (4)");
    assert(EffectiveNextGenToggleLabel(hl, q, true, "0") == "PLAYER ONLY (2)");
    assert(EffectiveNextGenToggleLabel(water, q, false, "0") == "ENHANCED (4-OCTAVE)");
  }
}

void TestAutoSeedQ7ToQ5AndRelativeStepping() {
  std::unordered_map<std::string, std::string> store = {
      {"lavender_native_renderer_quality", "7"},
      {"lavender_native_ssao", "0"},              // intentionally stale 0!
      {"lavender_native_weather", "0"},           // intentionally stale 0!
      {"lavender_native_weather_preset", "4"},    // STORM chosen on q=7
      {"lavender_native_wetness_override", "-1.0"},
      {"lavender_native_water", "0"},             // intentionally stale 0!
      {"lavender_native_xb1_sky_luts", "false"},  // intentionally stale false!
      {"lavender_native_xb1_car_pbr_vfx", "false"},
      {"lavender_native_xb1_world_textures", "false"},
      {"lavender_native_xb1_car_models", "false"},
      {"lavender_native_xb1_audio", "false"},
  };
  auto get_live = [&](const char* key) -> std::string {
    auto it = store.find(key);
    return it != store.end() ? it->second : std::string();
  };
  auto set_both = [&](const char* key, const char* lit) { store[key] = lit; };

  // Stepping AMBIENT OCCLUSION left (-1) on q=7 MUST step relative to effective 5 (VB-GTAO) -> 4 (ULTRA)!
  const auto res = ApplyNextGenToggleAdjust(FindSpec("AMBIENT OCCLUSION"), -1, false, get_live,
                                            set_both);
  assert(res.switched_to_custom);
  assert(std::string_view(res.chosen_label) == "ULTRA");
  assert(std::string_view(res.chosen_literal) == "4");
  assert(store["lavender_native_renderer_quality"] == "5");
  assert(store["lavender_native_ssao"] == "4");
  // All other Next-Gen tiers seeded cleanly from q=7 (not stale 0s!):
  assert(store["lavender_native_weather"] == "3");
  assert(store["lavender_native_atmosphere"] == "2");
  assert(store["lavender_native_cloud_shadows"] == "2");
  assert(store["lavender_native_pbr_ibl"] == "2");
  assert(store["lavender_native_foliage"] == "2");
  assert(store["lavender_native_hdr_aa"] == "1");
  assert(store["lavender_native_bloom_grading"] == "2");
  assert(store["lavender_native_headlight_shadows"] == "2");
  assert(store["lavender_native_water"] == "1");
  assert(store["lavender_native_hd_cliffs"] == "1");
  // Weather preset chosen on q=7 preserved:
  assert(store["lavender_native_weather_preset"] == "4");
  // All 5 XB1 asset CVARs seeded to "true" from q=7!
  for (const char* xb1_key : kXb1AssetCvars) {
    assert(store[xb1_key] == "true");
  }
}

void TestLiveTogglesStayOnQ6AndQ7() {
  for (const char* preset_str : {"6", "7"}) {
    std::unordered_map<std::string, std::string> store = {
        {"lavender_native_renderer_quality", preset_str},
        {"lavender_native_weather_preset", "1"},
        {"lavender_native_wetness_override", "-1.0"},
        {"lavender_native_xb1_sky_luts", "true"},
        {"lavender_native_xb1_car_pbr_vfx", "true"},
        {"lavender_native_xb1_world_textures", "true"},
        {"lavender_native_xb1_car_models", "true"},
        {"lavender_native_xb1_audio", "true"},
    };
    auto get_live = [&](const char* key) -> std::string { return store[key]; };
    auto set_both = [&](const char* key, const char* lit) { store[key] = lit; };

    // WEATHER PRESET applies live without leaving q=6 / q=7.
    auto r1 = ApplyNextGenToggleAdjust(FindSpec("WEATHER PRESET"), +1, false, get_live, set_both);
    assert(!r1.switched_to_custom);
    assert(store["lavender_native_renderer_quality"] == preset_str);
    assert(store["lavender_native_weather_preset"] == "2");

    // SURFACE WETNESS applies live without leaving q=6 / q=7.
    auto r2 = ApplyNextGenToggleAdjust(FindSpec("SURFACE WETNESS"), -1, false, get_live, set_both);
    assert(!r2.switched_to_custom);
    assert(store["lavender_native_renderer_quality"] == preset_str);
    assert(store["lavender_native_wetness_override"] == "1.0");

    // All 5 XB1 asset toggles apply live without leaving q=6 / q=7.
    for (const auto& spec : NextGenToggleCatalog()) {
      if (spec.kind != NextGenToggleKind::kXb1Asset) continue;
      auto r_off = ApplyNextGenToggleAdjust(spec, +1, false, get_live, set_both);
      assert(!r_off.switched_to_custom);
      assert(store["lavender_native_renderer_quality"] == preset_str);
      assert(store[spec.cvar] == "false");
      auto r_on = ApplyNextGenToggleAdjust(spec, +1, false, get_live, set_both);
      assert(!r_on.switched_to_custom);
      assert(store["lavender_native_renderer_quality"] == preset_str);
      assert(store[spec.cvar] == "true");
    }
  }
}

void TestRetailPureAutoSeedForXb1AndWeather() {
  // Adjusting an XB1 asset toggle from q=4 (Retail Pure) auto-seeds CUSTOM(5) cleanly:
  // all 5 XB1 assets seeded false, then chosen toggle set true + companion Next-Gen enabled.
  std::unordered_map<std::string, std::string> store = {
      {"lavender_native_renderer_quality", "4"},
      {"lavender_native_xb1_sky_luts", "true"},  // default true, but effective OFF on q=4!
      {"lavender_native_xb1_car_pbr_vfx", "true"},
      {"lavender_native_xb1_world_textures", "true"},
      {"lavender_native_xb1_car_models", "true"},
      {"lavender_native_xb1_audio", "true"},
  };
  auto get_live = [&](const char* key) -> std::string {
    auto it = store.find(key);
    return it != store.end() ? it->second : std::string();
  };
  auto set_both = [&](const char* key, const char* lit) { store[key] = lit; };

  const auto r = ApplyNextGenToggleAdjust(FindSpec("XB1 SKY, LUTS & LENS FLARE"), +1, false,
                                          get_live, set_both);
  assert(r.switched_to_custom);
  assert(std::string_view(r.chosen_label) == "ON");
  assert(store["lavender_native_renderer_quality"] == "5");
  assert(store["lavender_native_xb1_sky_luts"] == "true");
  assert(store["lavender_native_xb1_car_pbr_vfx"] == "false");
  assert(store["lavender_native_xb1_world_textures"] == "false");
  assert(store["lavender_native_xb1_car_models"] == "false");
  assert(store["lavender_native_xb1_audio"] == "false");
  assert(store["lavender_native_atmosphere"] == "1");
  assert(store["lavender_native_weather"] == "0");

  // Adjusting WEATHER PRESET from q=4 steps from effective DRY (0) -> DYNAMIC (1) into CUSTOM(5)
  // and activates Dynamic Weather so the preset takes visible effect.
  store.clear();
  store["lavender_native_renderer_quality"] = "4";
  store["lavender_native_weather_preset"] = "4";  // stale STORM, effective DRY on q=4!
  const auto rw =
      ApplyNextGenToggleAdjust(FindSpec("WEATHER PRESET"), +1, false, get_live, set_both);
  assert(rw.switched_to_custom);
  assert(std::string_view(rw.chosen_label) == "DYNAMIC");
  assert(store["lavender_native_renderer_quality"] == "5");
  assert(store["lavender_native_weather_preset"] == "1");
  assert(store["lavender_native_weather"] == "3");
}

void TestXb1AssetMaskAndAudioQualityIsolation() {
  // Strict Retail Pure (q=4) and Low..Ultra (q=0..3) MUST ALWAYS yield xb1_asset_mask == 0u!
  for (uint8_t q : {uint8_t(0), uint8_t(1), uint8_t(2), uint8_t(3), uint8_t(4)}) {
    assert(BuildXb1AssetMaskForPreset(q, true, true, true, true, true) == 0u);
    assert(BuildXb1AssetMaskForPreset(q, false, false, false, false, false) == 0u);
  }
  // Custom (5), Next-Gen (6), Retail Next-Gen (7) set bit 7 (CUSTOM_MASK) + exact bits 0..4!
  for (uint8_t q : {uint8_t(5), uint8_t(6), uint8_t(7)}) {
    assert(BuildXb1AssetMaskForPreset(q, true, true, true, true, true) ==
           uint8_t(kXb1AssetsCustomMask | kXb1AssetAll));
    assert(BuildXb1AssetMaskForPreset(q, false, false, false, false, false) ==
           kXb1AssetsCustomMask);
    assert(BuildXb1AssetMaskForPreset(q, true, false, false, false, false) ==
           uint8_t(kXb1AssetsCustomMask | kXb1AssetSkyLuts));
    assert(BuildXb1AssetMaskForPreset(q, false, true, false, false, false) ==
           uint8_t(kXb1AssetsCustomMask | kXb1AssetCarPbrVfx));
    assert(BuildXb1AssetMaskForPreset(q, false, false, true, false, false) ==
           uint8_t(kXb1AssetsCustomMask | kXb1AssetWorldTex));
    assert(BuildXb1AssetMaskForPreset(q, false, false, false, true, false) ==
           uint8_t(kXb1AssetsCustomMask | kXb1AssetCarModels));
    assert(BuildXb1AssetMaskForPreset(q, false, false, false, false, true) ==
           uint8_t(kXb1AssetsCustomMask | kXb1AssetAudio));
  }

  // Audio quality routing: q=4, strict_retail, or !xb1_audio -> 4u (disabled!).
  assert(ResolveXb1AudioQualityPreset(4u, false, true) == 4u);
  assert(ResolveXb1AudioQualityPreset(6u, true, true) == 4u);
  assert(ResolveXb1AudioQualityPreset(7u, true, true) == 4u);
  assert(ResolveXb1AudioQualityPreset(6u, false, false) == 4u);
  assert(ResolveXb1AudioQualityPreset(7u, false, false) == 4u);
  assert(ResolveXb1AudioQualityPreset(5u, false, false) == 4u);
  assert(ResolveXb1AudioQualityPreset(5u, false, true) == 6u);
  assert(ResolveXb1AudioQualityPreset(6u, false, true) == 6u);
  assert(ResolveXb1AudioQualityPreset(7u, false, true) == 7u);
  assert(ResolveXb1AudioQualityPreset(2u, false, true) == 2u);
}

void TestTonemapperAndMaxLodAcrossPresets() {
  // Retail Pure (q=4) strictly locks TONEMAPPER=HABLE (0) and MAX LOD=OFF (0).
  assert(IsNonRetailOverrideLocked(4));
  assert(ResolveNativeTonemapperForPreset(4u, 1u) == 0u);
  assert(ResolveNativeTonemapperForPreset(4u, 2u) == 0u);
  assert(ResolveNativeTonemapperForPreset(4u, 3u) == 0u);
  assert(ResolveNativeMaxLodForPreset(4u, true) == 0u);
  assert(EffectiveTonemapperLabel(4, "1") == "HABLE (RETAIL)");
  assert(EffectiveTonemapperLabel(4, "3") == "HABLE (RETAIL)");
  assert(EffectiveMaxLodLabel(4, "true") == "OFF");

  // All non-Retail Native presets (q=0..3, 5, 6, 7) pass TONEMAPPER & MAX LOD through live!
  for (uint8_t q : {uint8_t(0), uint8_t(1), uint8_t(2), uint8_t(3), uint8_t(5), uint8_t(6),
                    uint8_t(7)}) {
    assert(!IsNonRetailOverrideLocked(int(q)));
    assert(ResolveNativeTonemapperForPreset(q, 0u) == 0u);
    assert(ResolveNativeTonemapperForPreset(q, 1u) == 1u);
    assert(ResolveNativeTonemapperForPreset(q, 2u) == 2u);
    assert(ResolveNativeTonemapperForPreset(q, 3u) == 3u);
    assert(ResolveNativeMaxLodForPreset(q, false) == 0u);
    assert(ResolveNativeMaxLodForPreset(q, true) == 1u);
    assert(EffectiveTonemapperLabel(int(q), "0") == "HABLE (RETAIL)");
    assert(EffectiveTonemapperLabel(int(q), "1") == "AGX");
    assert(EffectiveTonemapperLabel(int(q), "2") == "GT FILMIC");
    assert(EffectiveTonemapperLabel(int(q), "3") == "PBR NEUTRAL");
    assert(EffectiveMaxLodLabel(int(q), "false") == "OFF");
    assert(EffectiveMaxLodLabel(int(q), "true") == "ON");
  }

  // Transitioning from q=4 -> CUSTOM seeds tonemapper=0 and max_lod=false; transitioning from
  // q=6/q=7 -> CUSTOM preserves the player's live tonemapper and max_lod choices.
  auto has_key = [](const std::vector<std::pair<const char*, const char*>>& kv,
                    std::string_view key) {
    for (const auto& [k, v] : kv) {
      if (key == k) return true;
    }
    return false;
  };
  const auto from_retail = SeedCustomSettingsFromPreset(4, false);
  assert(has_key(from_retail, "lavender_native_tonemapper"));
  assert(has_key(from_retail, "lavender_native_max_lod"));
  const auto from_ng = SeedCustomSettingsFromPreset(7, false);
  assert(!has_key(from_ng, "lavender_native_tonemapper"));
  assert(!has_key(from_ng, "lavender_native_max_lod"));
}

#if defined(LAVENDER_SHIFT_HAS_FORZATECH_RENDER) && LAVENDER_SHIFT_HAS_FORZATECH_RENDER
void TestShiftNativeGraphicsDescBinaryLayoutAndStrictRetail() {
  static_assert(sizeof(ShiftNativeGraphicsDesc) == 56u);
  static_assert(offsetof(ShiftNativeGraphicsDesc, water_quality) == 49u);
  static_assert(offsetof(ShiftNativeGraphicsDesc, wetness_override) == 52u);

  ShiftNativeGraphicsDesc d{};
  d.struct_size = sizeof(ShiftNativeGraphicsDesc);
  d.quality_preset = kQualityRetailNextGen;
  d.water_quality = 1u;
  d.wetness_override = 0.75f;
  const uint8_t mask = uint8_t(kXb1AssetsCustomMask | kXb1AssetSkyLuts | kXb1AssetCarModels);
  SetDescXb1AssetMask(d, mask);

  // Verify exact byte offset 50 without disturbing adjacent fields!
  const auto* raw = reinterpret_cast<const uint8_t*>(&d);
  assert(raw[49] == 1u);
  assert(raw[50] == mask);
  assert(raw[51] == 0u);
  assert(GetDescXb1AssetMask(d) == mask);
  assert(d.wetness_override == 0.75f);

  // GfxPresetDebouncer MUST detect toggling any single xb1_asset_mask bit LIVE!
  GfxPresetDebouncer<ShiftNativeGraphicsDesc> deb;
  deb.SeedApplied(d);
  ShiftNativeGraphicsDesc d2 = d;
  SetDescXb1AssetMask(d2, uint8_t(mask ^ kXb1AssetCarModels));
  assert(!deb.ShouldApply(d2, 100'000'000ull));
  assert(deb.HasPending());
  assert(!deb.ShouldApply(d2, 399'999'999ull));
  assert(deb.ShouldApply(d2, 400'000'000ull));

  // Negative control / Retail Pure isolation: ApplyStrictRetailGraphics MUST zero xb1_asset_mask,
  // tonemapper, max_lod, AND every Next-Gen field!
  d.tonemapper = 1u;
  d.max_lod = 1u;
  d.weather_quality = 3u;
  d.weather_preset = 4u;
  d.atmosphere_quality = 2u;
  d.cloud_shadows = 2u;
  d.pbr_ibl_quality = 2u;
  d.foliage_quality = 2u;
  d.hdr_aa_mode = 1u;
  d.bloom_grading_mode = 2u;
  d.headlight_shadows = 2u;
  d.water_quality = 1u;
  SetDescXb1AssetMask(d, uint8_t(kXb1AssetsCustomMask | kXb1AssetAll));
  ApplyStrictRetailGraphics(d);
  assert(d.quality_preset == SHIFT_RENDER_QUALITY_RETAIL);
  assert(d.tonemapper == 0u);
  assert(d.max_lod == 0u);
  assert(GetDescXb1AssetMask(d) == 0u);
  assert(raw[50] == 0u);
  assert(d.weather_quality == 0u);
  assert(d.weather_preset == 0u);
  assert(d.atmosphere_quality == 0u);
  assert(d.cloud_shadows == 0u);
  assert(d.pbr_ibl_quality == 0u);
  assert(d.foliage_quality == 0u);
  assert(d.hdr_aa_mode == 0u);
  assert(d.bloom_grading_mode == 0u);
  assert(d.headlight_shadows == 0u);
  assert(d.water_quality == 0u);
  assert(d.wetness_override == -1.0f);
}
#endif

}  // namespace

int main() {
  TestCatalogExact17AndZeroDuplicates();
  TestEffectiveDisplayAcrossPresets();
  TestAutoSeedQ7ToQ5AndRelativeStepping();
  TestLiveTogglesStayOnQ6AndQ7();
  TestRetailPureAutoSeedForXb1AndWeather();
  TestXb1AssetMaskAndAudioQualityIsolation();
  TestTonemapperAndMaxLodAcrossPresets();
#if defined(LAVENDER_SHIFT_HAS_FORZATECH_RENDER) && LAVENDER_SHIFT_HAS_FORZATECH_RENDER
  TestShiftNativeGraphicsDescBinaryLayoutAndStrictRetail();
#endif
  return 0;
}
