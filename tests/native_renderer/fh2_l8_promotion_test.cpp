#include "ai_driver.h"
#include "native_renderer/forzatech_bridge/fh2_l8_promotion.h"
#include "platform/hardware_preset_policy.h"

#include <cassert>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace {

using namespace lavender_shift::native_renderer::forzatech_bridge;
using namespace lavender_shift::platform;

struct FakeGraphicsDesc {
  uint32_t quality_preset = 4u;
  uint32_t msaa = 4u;
  uint32_t shadow_size = 2048u;
};

std::optional<std::string_view> FindSetting(const HardwarePreset& preset, std::string_view key) {
  for (const auto& [k, v] : preset.settings) {
    if (k == key) return v;
  }
  return std::nullopt;
}

void TestGfxPresetDebouncer300Ms() {
  GfxPresetDebouncer<FakeGraphicsDesc> deb;
  const FakeGraphicsDesc base{4u, 4u, 2048u};
  // First apply before seeding succeeds immediately.
  assert(deb.ShouldApply(base, 1'000'000ull));
  deb.MarkApplied(base);
  assert(deb.HasApplied());
  assert(!deb.HasPending());

  // Rapid cycling through presets within < 300ms MUST coalesce (zero premature applies!).
  const FakeGraphicsDesc p_low{0u, 1u, 1024u};
  const FakeGraphicsDesc p_med{1u, 1u, 1024u};
  const FakeGraphicsDesc p_high{2u, 2u, 2048u};
  assert(!deb.ShouldApply(p_low, 10'000'000ull));
  assert(deb.HasPending());
  // NC-L8-1: 299 ms elapsed MUST NOT apply yet!
  assert(!deb.ShouldApply(p_low, 309'000'000ull));
  // Changing again resets the 300 ms debounce timer.
  assert(!deb.ShouldApply(p_med, 309'500'000ull));
  assert(!deb.ShouldApply(p_high, 400'000'000ull));
  assert(!deb.ShouldApply(p_high, 699'999'999ull));
  // Exactly 300 ms after last change -> ready to apply ONCE!
  assert(deb.ShouldApply(p_high, 700'000'000ull));
  deb.MarkApplied(p_high);
  assert(!deb.HasPending());

  // NC-L8-2: Reverting back to currently applied preset cancels pending apply.
  assert(!deb.ShouldApply(p_low, 800'000'000ull));
  assert(deb.HasPending());
  assert(!deb.ShouldApply(p_high, 900'000'000ull));
  assert(!deb.HasPending());
  assert(!deb.ShouldApply(p_high, 1'500'000'000ull));

  // Live preview 100 ms debounce applies snappily once 100 ms have elapsed.
  static_assert(Fh2PromotionDefaults::kLivePreviewGfxDebounceNs == 100'000'000ull);
  assert(!deb.ShouldApply(p_low, 2'000'000'000ull,
                          Fh2PromotionDefaults::kLivePreviewGfxDebounceNs));
  assert(!deb.ShouldApply(p_low, 2'099'999'999ull,
                          Fh2PromotionDefaults::kLivePreviewGfxDebounceNs));
  assert(deb.ShouldApply(p_low, 2'100'000'000ull,
                         Fh2PromotionDefaults::kLivePreviewGfxDebounceNs));
  deb.MarkApplied(p_low);
}

void TestHardwarePresetPromotionBehavior() {
  static_assert(Fh2PromotionDefaults::kDefaultRenderer == "native");
  static_assert(Fh2PromotionDefaults::kDefaultBypassStage == 4u);
  static_assert(Fh2PromotionDefaults::kGfxDebounceNs == 300'000'000ull);
  static_assert(Fh2PromotionDefaults::kAndroidHighTargetWidth == 1920u);
  static_assert(Fh2PromotionDefaults::kAndroidHighTargetHeight == 1080u);
  static_assert(Fh2PromotionDefaults::kAndroidHighUpscaler == "bilinear");
  static_assert(Fh2PromotionDefaults::kAndroidHighRenderScalePct == 100u);
  static_assert(Fh2PromotionDefaults::kAndroidHighMsaa == 2u);
  static_assert(Fh2PromotionDefaults::kAndroidHighQuality == 2u);
  static_assert(Fh2PromotionDefaults::kAndroidHighAnisotropy == 8u);
  static_assert(Fh2PromotionDefaults::kAndroidTargetFps == 60u);

  constexpr uint64_t kGiB = 1024ull * 1024ull * 1024ull;

  // 1. Android High-End (Odin 2 Portal / Snapdragon 8 Gen 2 Adreno 740):
  //    MUST select 1920x1080 100% native (bilinear), 2x MSAA, High LOD (2),
  //    8x AF, VRS, 60 fps, Native Stage 4, and android_gpu_turbo=true on air-cooled.
  HardwareGpuInfo odin2{};
  odin2.device_name = "Adreno (TM) 740";
  odin2.is_android = true;
  const HardwarePreset p_odin2 = BuildRecommendedHardwarePreset(odin2, /*air_cooled_android=*/true);
  assert(p_odin2.tier == HardwareTier::kAndroidHighEnd);
  assert(FindSetting(p_odin2, "lavender_native_renderer") == "\"native\"");
  assert(FindSetting(p_odin2, "lavender_native_renderer_bypass_stage") == "4");
  assert(FindSetting(p_odin2, "lavender_native_target_width") == "1920");
  assert(FindSetting(p_odin2, "lavender_native_target_height") == "1080");
  assert(FindSetting(p_odin2, "present_effect") == "\"bilinear\"");
  assert(FindSetting(p_odin2, "lavender_native_render_scale_pct") == "100");
  assert(FindSetting(p_odin2, "lavender_native_renderer_quality") == "2");
  assert(FindSetting(p_odin2, "lavender_native_renderer_msaa") == "2");
  assert(FindSetting(p_odin2, "lavender_native_anisotropy") == "8");
  assert(FindSetting(p_odin2, "lavender_frame_rate") == "\"60\"");
  assert(FindSetting(p_odin2, "lavender_native_vrs") == "true");
  assert(FindSetting(p_odin2, "android_gpu_turbo") == "true");

  // Passively cooled phone: android_gpu_turbo MUST default to false (KGSL DVFS).
  const HardwarePreset p_phone = BuildRecommendedHardwarePreset(odin2, /*air_cooled_android=*/false);
  assert(FindSetting(p_phone, "android_gpu_turbo") == "false");

  // 2. Android Flagship (Snapdragon 8 Elite Adreno 830): 1080p 100% native, 2x MSAA, High LOD, 8x AF, 60 fps.
  HardwareGpuInfo elite{};
  elite.device_name = "Adreno (TM) 830";
  elite.is_android = true;
  const HardwarePreset p_elite = BuildRecommendedHardwarePreset(elite, /*air_cooled_android=*/true);
  assert(p_elite.tier == HardwareTier::kAndroidFlagship8Elite);
  assert(FindSetting(p_elite, "lavender_native_target_width") == "1920");
  assert(FindSetting(p_elite, "lavender_native_target_height") == "1080");
  assert(FindSetting(p_elite, "present_effect") == "\"bilinear\"");
  assert(FindSetting(p_elite, "lavender_native_render_scale_pct") == "100");
  assert(FindSetting(p_elite, "lavender_native_renderer_quality") == "2");
  assert(FindSetting(p_elite, "lavender_native_renderer_msaa") == "2");
  assert(FindSetting(p_elite, "lavender_native_anisotropy") == "8");
  assert(FindSetting(p_elite, "lavender_frame_rate") == "\"60\"");
  assert(FindSetting(p_elite, "android_gpu_turbo") == "true");

  // 3. Android Mid/Low: 720p SGSR2 85% 60 fps.
  HardwareGpuInfo android_mid{};
  android_mid.device_name = "Mali-G610";
  android_mid.is_android = true;
  const HardwarePreset p_mid = BuildRecommendedHardwarePreset(android_mid);
  assert(p_mid.tier == HardwareTier::kAndroidMidLow);
  assert(FindSetting(p_mid, "lavender_native_target_width") == "1280");
  assert(FindSetting(p_mid, "lavender_native_target_height") == "720");
  assert(FindSetting(p_mid, "present_effect") == "\"sgsr2\"");

  // 4. Desktop Ultra (RTX 4090 with DLSS): Stage 4 Native, Retail Pure (4), 4x MSAA, DLSS.
  HardwareGpuInfo rtx4090{};
  rtx4090.device_name = "NVIDIA GeForce RTX 4090";
  rtx4090.is_discrete = true;
  rtx4090.vram_bytes = 24ull * kGiB;
  rtx4090.has_dlss = true;
  rtx4090.has_fsr3 = true;
  const HardwarePreset p_ultra = BuildRecommendedHardwarePreset(rtx4090);
  assert(p_ultra.tier == HardwareTier::kDesktopUltra);
  assert(FindSetting(p_ultra, "lavender_native_renderer_quality") == "4");
  assert(FindSetting(p_ultra, "lavender_native_renderer_msaa") == "4");
  assert(FindSetting(p_ultra, "present_effect") == "\"dlss\"");
  assert(FindSetting(p_ultra, "lavender_native_vrs") == "false");
  assert(FindSetting(p_ultra, "lavender_frame_rate") == "\"display\"");

  // 5. Desktop High (mid-tier discrete without DLSS, with FSR3).
  HardwareGpuInfo rx6700{};
  rx6700.device_name = "AMD Radeon RX 6700";
  rx6700.is_discrete = true;
  rx6700.vram_bytes = 8ull * kGiB;
  rx6700.has_fsr3 = true;
  const HardwarePreset p_high = BuildRecommendedHardwarePreset(rx6700);
  assert(p_high.tier == HardwareTier::kDesktopHigh);
  assert(FindSetting(p_high, "present_effect") == "\"fsr3\"");
  assert(FindSetting(p_high, "lavender_native_renderer_quality") == "2");

  // 6. PC Handheld (integrated GPU without FSR3 -> SGSR2 + VRS + 85% scale).
  HardwareGpuInfo handheld{};
  handheld.device_name = "AMD Radeon 780M Graphics";
  handheld.is_discrete = false;
  const HardwarePreset p_handheld = BuildRecommendedHardwarePreset(handheld);
  assert(p_handheld.tier == HardwareTier::kPcHandheld);
  assert(FindSetting(p_handheld, "present_effect") == "\"sgsr2\"");
  assert(FindSetting(p_handheld, "lavender_native_vrs") == "true");
  assert(FindSetting(p_handheld, "lavender_native_render_scale_pct") == "85");

  // NC-L8-3: Every single hardware tier MUST promote Native Stage 4 (never xenos or Stage < 4).
  for (const HardwarePreset* p : {&p_odin2, &p_elite, &p_mid, &p_ultra, &p_high, &p_handheld}) {
    assert(FindSetting(*p, "lavender_native_renderer") == "\"native\"");
    assert(FindSetting(*p, "lavender_native_renderer_bypass_stage") == "4");
    assert(FindSetting(*p, "lavender_native_renderer") != "\"xenos\"");
    assert(FindSetting(*p, "lavender_native_renderer_bypass_stage") != "3");
  }
}

void TestAiDriverAndroidFreeroamEngagement() {
  using namespace lavender_shift::ai_driver;
  constexpr uint32_t kCar = 0x430E0010u;
  constexpr uint32_t kFreeRoam = 17u;
  constexpr uint32_t kRace = 3u;

  // NC-L8-4: During loading/spawn intro (!gameplay_ready), MUST NOT prematurely engage/latch AI!
  assert(EvaluateAiDriverStep(true, kCar, 0u, 1u, kFreeRoam, false) == AiDriverAction::kNone);
  assert(EvaluateAiDriverStep(true, kCar, 0u, 0u, kFreeRoam, false) == AiDriverAction::kNone);

  // Positive: Once gameplay_ready (LoadGame==24 && CGameControl==0) in FreeRoam, engage AI!
  assert(EvaluateAiDriverStep(true, kCar, 0u, 0u, kFreeRoam, true) == AiDriverAction::kEngage);

  // Positive: Already actively controlled by AI (car == ai_car && control == 1) -> no redundant call.
  assert(EvaluateAiDriverStep(true, kCar, kCar, 1u, kFreeRoam, true) == AiDriverAction::kNone);

  // Positive (regression fix for Android spawn): if TU2 resets car+15400 back to 0 (player control)
  // after intro/hub/rewind while --lavender_ai_drives_player=true, MUST re-engage AI!
  assert(EvaluateAiDriverStep(true, kCar, kCar, 0u, kFreeRoam, true) == AiDriverAction::kEngage);

  // NC-L8-5: In a race (mode != 17), wait until TU2 hands control to player (control == 0).
  assert(EvaluateAiDriverStep(true, kCar, 0u, 1u, kRace, true) == AiDriverAction::kNone);
  assert(EvaluateAiDriverStep(true, kCar, 0u, 0u, kRace, true) == AiDriverAction::kEngage);

  // Positive: Turning off --lavender_ai_drives_player releases the AI car back to the player.
  assert(EvaluateAiDriverStep(false, kCar, kCar, 1u, kFreeRoam, true) == AiDriverAction::kRelease);
  assert(EvaluateAiDriverStep(false, kCar, 0u, 0u, kFreeRoam, true) == AiDriverAction::kNone);
}

}  // namespace

int main() {
  TestGfxPresetDebouncer300Ms();
  TestHardwarePresetPromotionBehavior();
  TestAiDriverAndroidFreeroamEngagement();
  return 0;
}
