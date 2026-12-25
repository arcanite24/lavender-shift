#include "ai_driver.h"
#include "native_renderer/forzatech_bridge/fh2_l8_promotion.h"

#include <cassert>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>

namespace {

using namespace lavender_shift::native_renderer::forzatech_bridge;

struct FakeGraphicsDesc {
  uint32_t quality_preset = 4u;
  uint32_t msaa = 4u;
  uint32_t shadow_size = 2048u;
};

std::string ReadWholeFile(const std::filesystem::path& path) {
  std::ifstream ifs(path);
  assert(ifs.is_open());
  std::stringstream ss;
  ss << ifs.rdbuf();
  return ss.str();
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
}

void TestPromotionDefaultsAndAndroidInvariants() {
  static_assert(Fh2PromotionDefaults::kDefaultRenderer == "native");
  static_assert(Fh2PromotionDefaults::kDefaultBypassStage == 4u);
  static_assert(Fh2PromotionDefaults::kGfxDebounceNs == 300'000'000ull);
  static_assert(Fh2PromotionDefaults::kAndroidHighTargetWidth == 1920u);
  static_assert(Fh2PromotionDefaults::kAndroidHighTargetHeight == 1080u);
  static_assert(Fh2PromotionDefaults::kAndroidHighUpscaler == "sgsr2");
  static_assert(Fh2PromotionDefaults::kAndroidHighRenderScalePct == 75u);
  static_assert(Fh2PromotionDefaults::kAndroidTargetFps == 60u);

  const std::filesystem::path root(LAVENDER_SOURCE_DIR);

  // Verify desktop Stage 4 promotion + VFS FMV + 300ms debounce in forzatech_bridge.cpp.
  const std::string bridge =
      ReadWholeFile(root / "src" / "native_renderer" / "forzatech_bridge" / "forzatech_bridge.cpp");
  assert(bridge.find("lavender_native_renderer, \"native\"") != std::string::npos);
  assert(bridge.find("lavender_native_renderer_bypass_stage, 4,") != std::string::npos);
  assert(bridge.find("fmv_open_vfs_") != std::string::npos);
  assert(bridge.find("gfx_debouncer_.ShouldApply") != std::string::npos);
  // NC-L8-3: Default renderer MUST NOT regress back to "xenos" or Stage 3!
  assert(bridge.find("lavender_native_renderer, \"xenos\"") == std::string::npos);
  assert(bridge.find("lavender_native_renderer_bypass_stage, 3,") == std::string::npos);

  // Verify readback preservation + HardwareProfile wiring in lavender_shift_app.cpp.
  const std::string app = ReadWholeFile(root / "src" / "lavender_shift_app.cpp");
  assert(app.find("2048x2048,1024x1024") != std::string::npos);
  assert(app.find("RecommendHardwarePreset") != std::string::npos);
  assert(app.find("forzatech_render") != std::string::npos);

  // Verify Android 1080p SGSR2 75% 60fps defaults in hardware_profile.cpp.
  const std::string hw = ReadWholeFile(root / "src" / "platform" / "hardware_profile.cpp");
  assert(hw.find("\"sgsr2\"") != std::string::npos);
  assert(hw.find("\"75\"") != std::string::npos);
  assert(hw.find("\"1920\"") != std::string::npos);
  assert(hw.find("\"1080\"") != std::string::npos);
  assert(hw.find("\"60\"") != std::string::npos);

  // Verify Android immersive WindowInsetsController + joystick clamp in LavenderShiftActivity.java.
  const std::string activity = ReadWholeFile(root / "android" / "java" / "studio" / "deimos" /
                                             "lavendershift" / "LavenderShiftActivity.java");
  assert(activity.find("WindowInsetsController") != std::string::npos);
  assert(activity.find("LAYOUT_IN_DISPLAY_CUTOUT_MODE_ALWAYS") != std::string::npos);
  assert(activity.find("dispatchGenericMotionEvent") != std::string::npos);
  assert(activity.find("handleJoystickMotionEvent") != std::string::npos);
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
  TestPromotionDefaultsAndAndroidInvariants();
  TestAiDriverAndroidFreeroamEngagement();
  return 0;
}
