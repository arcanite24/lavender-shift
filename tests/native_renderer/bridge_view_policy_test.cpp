#include "native_renderer/forzatech_bridge/bridge_view_policy.h"

#include <cassert>
#include <cmath>
#include <cstdint>
#include <limits>

using lavender_shift::native_renderer::forzatech_bridge::HostUiBridgeFlags;
using lavender_shift::native_renderer::forzatech_bridge::ResolveCockpitSteerWheelRad;
using lavender_shift::native_renderer::forzatech_bridge::ResolveHostUiBridgeFlags;
using lavender_shift::native_renderer::forzatech_bridge::ResolveHudOnlyDiffMode;
using lavender_shift::native_renderer::forzatech_bridge::ShouldAllow2dUi4Only;
using lavender_shift::native_renderer::forzatech_bridge::ShouldAllowNativeValid3d;
using lavender_shift::native_renderer::forzatech_bridge::ShouldApplyPauseBlur;
using lavender_shift::native_renderer::forzatech_bridge::ShouldCloseNativeFmv;
using lavender_shift::native_renderer::forzatech_bridge::ShouldDrawNativeHud;
using lavender_shift::native_renderer::forzatech_bridge::ShouldEnableUi4ZeroXenosBypass;
using lavender_shift::native_renderer::forzatech_bridge::ShouldHoldLoadingScreenForPriming;
using lavender_shift::native_renderer::forzatech_bridge::ShouldRecordSeparateLegacyHudOverlay;
using lavender_shift::native_renderer::forzatech_bridge::ShouldSkipXenosHudComposite;
using lavender_shift::native_renderer::forzatech_bridge::ShouldSuppressGuestUi4ForHostUi;
using lavender_shift::native_renderer::forzatech_bridge::ShouldUseSeparateLegacyHudOverlay;

namespace {

void TestViewPolicyValid3dAndNegativeControls() {
  // Normal driving with active pass9 renders -> Native allowed.
  assert(ShouldAllowNativeValid3d(true, true, true, false, false, false, true, false, false, true,
                                  true, false));
  // Showroom, Pause, Rewind stay allowed even without recent pass9.
  assert(ShouldAllowNativeValid3d(true, true, true, true, false, false, false, true, false, true,
                                  false, false));
  assert(ShouldAllowNativeValid3d(true, true, true, false, true, false, false, true, false, true,
                                  false, false));
  assert(ShouldAllowNativeValid3d(true, true, true, false, false, true, false, true, false, true,
                                  false, false));
  // Hub/cutscene with narrow_view=true and active pass9 -> Native allowed.
  assert(ShouldAllowNativeValid3d(true, true, true, false, false, false, false, true, false, true,
                                  true, false));

  // Negative control: 2D full-screen unlock/map cinematic where pass9 stopped -> MUST yield.
  assert(!ShouldAllowNativeValid3d(true, true, true, false, false, false, false, true, false, true,
                                   false, false));
  // Negative control: stale game_view_active after pass9 stopped -> MUST yield.
  assert(!ShouldAllowNativeValid3d(true, true, true, false, false, false, true, false, false, true,
                                   false, false));
  // Negative control: map_active=true always yields even in showroom/pause.
  assert(!ShouldAllowNativeValid3d(true, true, true, true, true, true, true, false, false, true,
                                   true, true));
  // Negative control: missing player / load not ready / invalid camera -> MUST yield.
  assert(!ShouldAllowNativeValid3d(false, true, true, false, false, false, true, false, false, true,
                                   true, false));
  assert(!ShouldAllowNativeValid3d(true, false, true, false, false, false, true, false, false, true,
                                   true, false));
  assert(!ShouldAllowNativeValid3d(true, true, false, false, false, false, true, false, false, true,
                                   true, false));
  // Negative control: host_ui_open with narrow_view & !game_view yields.
  assert(!ShouldAllowNativeValid3d(true, true, true, false, false, false, false, true, true, true,
                                   true, false));
}

void TestNativeHudPolicyAndNegativeControls() {
  // Normal Stage 4 driving draws Native HUD when Xenos did not emit HUD.
  assert(ShouldDrawNativeHud(0u, false, 4u, true, false, true, false, true));
  // 1-frame Stage 4 exit hold keeps Native HUD while Xenos refreshes hud_trans_view.
  assert(ShouldDrawNativeHud(0u, false, 4u, false, true, true, false, true));
  // F12 dual capture (compare=3, dual_capture_active=true, Stage 4) MUST draw Native HUD.
  assert(ShouldDrawNativeHud(3u, true, 4u, false, false, true, true, true));
  // compare=4/5 always draw Native HUD when enabled.
  assert(ShouldDrawNativeHud(4u, false, 4u, false, false, false, true, true));
  assert(ShouldDrawNativeHud(5u, false, 4u, false, false, false, true, true));

  // Negative control: CLI --compare=3 (dual_capture_active=false) stays 3D-only for parity suites.
  assert(!ShouldDrawNativeHud(3u, false, 4u, false, false, true, true, true));
  // Negative control: F12 dual capture under Stage 3 stays 3D-only.
  assert(!ShouldDrawNativeHud(3u, true, 3u, false, false, true, true, true));
  // Negative control: HUD disabled suppresses Native HUD even in compare=4/5.
  assert(!ShouldDrawNativeHud(4u, false, 4u, false, false, true, true, false));
  assert(!ShouldDrawNativeHud(5u, false, 4u, false, false, true, true, false));
  // Negative control: Stage 4 driving when Xenos already provided HUD suppresses double-draw.
  assert(!ShouldDrawNativeHud(0u, false, 4u, true, false, true, true, true));
  // Wave P2-5: active native UI4 stream suppresses legacy ForzaTechHud in compare=0 playback,
  // while keeping compare=5 lockstep oracle intact.
  assert(!ShouldDrawNativeHud(0u, false, 4u, true, false, true, false, true, true));
  assert(ShouldDrawNativeHud(5u, false, 4u, false, false, false, true, true, true));

  // Wave P2-5: skip stale Xenos HUD composite when lavender_ui4_native_elide=true in compare=0,
  // negative control: NEVER skip when compare=5 oracle or elide=false (and !host_ui_open).
  assert(ShouldSkipXenosHudComposite(false, 0u, true));
  assert(ShouldSkipXenosHudComposite(true, 5u, false));
  assert(!ShouldSkipXenosHudComposite(false, 0u, false));
  assert(!ShouldSkipXenosHudComposite(false, 5u, true));
}

void TestAllow2dUi4OnlyAndZeroXenosBypassPolicies() {
  // Positive: under ui4_zero_xenos, valid_3d=true MUST NOT route to 2D-only black background.
  assert(ShouldEnableUi4ZeroXenosBypass(true, true, true, 0u, false, false));
  assert(!ShouldAllow2dUi4Only(true, true, 0u, true, true));
  assert(ResolveHudOnlyDiffMode(false, false, true) == 2u);

  // Positive: valid_3d=false under ui4_owns_hud routes to 2D-only UI4 (hud_only_diff_mode=1).
  assert(ShouldAllow2dUi4Only(false, true, 0u, true, true));
  assert(ShouldAllow2dUi4Only(false, true, 0u, true, false));
  assert(ResolveHudOnlyDiffMode(true, false, true) == 1u);

  // Positive: compare=4/5 with valid UI4 stream allows 2D-only when valid_3d=false.
  assert(ShouldAllow2dUi4Only(false, false, 4u, true, true));
  assert(ShouldAllow2dUi4Only(false, false, 5u, true, true));

  // Negative controls: no 2D-only when valid_3d=false without UI4 ownership or compare=4/5 stream.
  assert(!ShouldAllow2dUi4Only(false, false, 0u, true, true));
  assert(!ShouldAllow2dUi4Only(false, false, 3u, true, true));
  assert(!ShouldAllow2dUi4Only(false, false, 5u, true, false));
  assert(!ShouldAllow2dUi4Only(false, false, 5u, false, true));

  // Negative controls for ShouldEnableUi4ZeroXenosBypass: any non-native, unready, un-elided,
  // compare=1..5, dual-capture, or parity-force MUST keep Zero-Xenos bypass OFF.
  assert(!ShouldEnableUi4ZeroXenosBypass(false, true, true, 0u, false, false));
  assert(!ShouldEnableUi4ZeroXenosBypass(true, false, true, 0u, false, false));
  assert(!ShouldEnableUi4ZeroXenosBypass(true, true, false, 0u, false, false));
  for (uint32_t cmp = 1u; cmp <= 5u; ++cmp) {
    assert(!ShouldEnableUi4ZeroXenosBypass(true, true, true, cmp, false, false));
  }
  assert(!ShouldEnableUi4ZeroXenosBypass(true, true, true, 0u, true, false));
  assert(!ShouldEnableUi4ZeroXenosBypass(true, true, true, 0u, false, true));
}

void TestSeparateLegacyHudOverlayAndHudOnlyDiffMode() {
  // Positive: legacy separate HUD overlay active under upscaler/FG when UI4 does not own HUD.
  assert(ShouldUseSeparateLegacyHudOverlay(true, false, true, true, true, false));
  assert(ShouldRecordSeparateLegacyHudOverlay(true, false));

  // Regression guard: when UI4 owns HUD or stream submitted, suppress legacy HUD overlay.
  assert(!ShouldUseSeparateLegacyHudOverlay(true, false, true, true, true, true));
  assert(!ShouldRecordSeparateLegacyHudOverlay(true, true));

  // Negative controls: compare!=0, host UI open, draw_native_hud=false, missing API, no upscaler.
  assert(!ShouldUseSeparateLegacyHudOverlay(false, false, true, true, true, false));
  assert(!ShouldUseSeparateLegacyHudOverlay(true, true, true, true, true, false));
  assert(!ShouldUseSeparateLegacyHudOverlay(true, false, false, true, true, false));
  assert(!ShouldUseSeparateLegacyHudOverlay(true, false, true, false, true, false));
  assert(!ShouldUseSeparateLegacyHudOverlay(true, false, true, true, false, false));
  assert(!ShouldRecordSeparateLegacyHudOverlay(false, false));

  // ResolveHudOnlyDiffMode priority: 1 (hud_only_diff) > 2 (separate_hud_overlay || ui4_owns_hud) > 0.
  assert(ResolveHudOnlyDiffMode(true, false, false) == 1u);
  assert(ResolveHudOnlyDiffMode(true, true, true) == 1u);
  assert(ResolveHudOnlyDiffMode(false, true, false) == 2u);
  assert(ResolveHudOnlyDiffMode(false, false, true) == 2u);
  assert(ResolveHudOnlyDiffMode(false, false, false) == 0u);
}

void TestLoadingScreenHoldPolicy() {
  assert(ShouldHoldLoadingScreenForPriming(true, 0u, true));
  assert(ShouldHoldLoadingScreenForPriming(true, 3u, true));
  // Negative controls: UI4-only (4/5), bisect (1/2), non-native, or undecrypted save MUST NOT hold.
  assert(!ShouldHoldLoadingScreenForPriming(true, 1u, true));
  assert(!ShouldHoldLoadingScreenForPriming(true, 2u, true));
  assert(!ShouldHoldLoadingScreenForPriming(true, 4u, true));
  assert(!ShouldHoldLoadingScreenForPriming(true, 5u, true));
  assert(!ShouldHoldLoadingScreenForPriming(false, 0u, true));
  assert(!ShouldHoldLoadingScreenForPriming(false, 3u, true));
  assert(!ShouldHoldLoadingScreenForPriming(true, 0u, false));
  assert(!ShouldHoldLoadingScreenForPriming(true, 3u, false));
}

void TestCockpitSteerWheelPolicy() {
  constexpr float kHalfPi = 1.5707963f;
  assert(std::fabs(ResolveCockpitSteerWheelRad(1.0f, true, 0.04f) - kHalfPi) < 1e-4f);
  assert(std::fabs(ResolveCockpitSteerWheelRad(-1.0f, true, -0.04f) + kHalfPi) < 1e-4f);
  assert(std::fabs(ResolveCockpitSteerWheelRad(0.5f, true, 0.02f) - 0.5f * kHalfPi) < 1e-4f);
  assert(std::fabs(ResolveCockpitSteerWheelRad(2.5f, false, 0.0f) - kHalfPi) < 1e-4f);
  assert(std::fabs(ResolveCockpitSteerWheelRad(-2.5f, false, 0.0f) + kHalfPi) < 1e-4f);
  // Negative control: NaN steer_in falls back cleanly to clamped front_steer_rad * 2.4f.
  const float nan = std::numeric_limits<float>::quiet_NaN();
  assert(std::fabs(ResolveCockpitSteerWheelRad(nan, true, 0.25f) - 0.6f) < 1e-4f);
  assert(std::fabs(ResolveCockpitSteerWheelRad(nan, false, 0.25f)) < 1e-4f);
}

void TestNativeFmvClosePolicyAndNegativeControls() {
  // Active FMV with recent guest poll stays open.
  assert(!ShouldCloseNativeFmv(false, false, true, 1'200'000'000ull, 1'000'000'000ull));
  // Native FMV finished -> MUST close.
  assert(ShouldCloseNativeFmv(true, false, true, 1'200'000'000ull, 1'000'000'000ull));
  // Valid 3D scene active -> MUST close.
  assert(ShouldCloseNativeFmv(false, true, true, 1'200'000'000ull, 1'000'000'000ull));
  // Negative control: guest XMedia poll timed out (>= 400ms) -> MUST close.
  assert(ShouldCloseNativeFmv(false, false, true, 1'450'000'000ull, 1'000'000'000ull));
  // Before any guest poll seen, do not spuriously time out.
  assert(!ShouldCloseNativeFmv(false, false, false, 2'000'000'000ull, 0ull));
}

void TestLivePreviewPauseBlurSuppressionAndFinishCloseCleanup() {
  // Active Live World Preview MUST suppress pause blur (is_paused = false) even when
  // both guest pause menu (from XN_SYS_UI) and HostUi are open.
  assert(!ShouldApplyPauseBlur(/*pause_open=*/false, /*host_ui_open=*/true,
                               /*host_ui_live_preview=*/true));
  assert(!ShouldApplyPauseBlur(/*pause_open=*/true, /*host_ui_open=*/true,
                               /*host_ui_live_preview=*/true));
  assert(!ShouldApplyPauseBlur(/*pause_open=*/true, /*host_ui_open=*/false,
                               /*host_ui_live_preview=*/true));

  // Negative controls: without Live World Preview, pause blur stays active on Pause / HostUi.
  assert(ShouldApplyPauseBlur(/*pause_open=*/true, /*host_ui_open=*/false,
                              /*host_ui_live_preview=*/false));
  assert(ShouldApplyPauseBlur(/*pause_open=*/false, /*host_ui_open=*/true,
                              /*host_ui_live_preview=*/false));
  assert(ShouldApplyPauseBlur(/*pause_open=*/true, /*host_ui_open=*/true,
                              /*host_ui_live_preview=*/false));
  assert(!ShouldApplyPauseBlur(/*pause_open=*/false, /*host_ui_open=*/false,
                               /*host_ui_live_preview=*/false));

  // Guest UI4 suppression stays active during Live Preview even without ui4_menu_renderer_.
  assert(ShouldSuppressGuestUi4ForHostUi(false, true));
  assert(ShouldSuppressGuestUi4ForHostUi(true, true));
  assert(ShouldSuppressGuestUi4ForHostUi(true, false));
  assert(!ShouldSuppressGuestUi4ForHostUi(false, false));

  // HostUi bridge flags: open Graphics with Live Preview -> both flags true.
  const HostUiBridgeFlags split_flags =
      ResolveHostUiBridgeFlags(/*is_open=*/true, /*ui4_renderer_ready=*/true,
                               /*screen_painted=*/false, /*full_backdrop=*/true,
                               /*screen_live_preview=*/true);
  assert(split_flags.live_preview);
  assert(split_flags.suppress_guest_ui4);

  // Non-UI4 fallback with Live Preview -> STILL suppresses guest UI4 so pause menu never bleeds.
  const HostUiBridgeFlags fallback_flags =
      ResolveHostUiBridgeFlags(/*is_open=*/true, /*ui4_renderer_ready=*/false,
                               /*screen_painted=*/false, /*full_backdrop=*/true,
                               /*screen_live_preview=*/true);
  assert(fallback_flags.live_preview);
  assert(fallback_flags.suppress_guest_ui4);

  // Classic menu (kOff) -> live_preview false, full UI4 suppression stays true.
  const HostUiBridgeFlags classic_flags =
      ResolveHostUiBridgeFlags(/*is_open=*/true, /*ui4_renderer_ready=*/true,
                               /*screen_painted=*/false, /*full_backdrop=*/true,
                               /*screen_live_preview=*/false);
  assert(!classic_flags.live_preview);
  assert(classic_flags.suppress_guest_ui4);

  // FinishClose cleanup (`is_open == false`) -> BOTH flags MUST reset to false!
  const HostUiBridgeFlags closed_flags =
      ResolveHostUiBridgeFlags(/*is_open=*/false, /*ui4_renderer_ready=*/true,
                               /*screen_painted=*/false, /*full_backdrop=*/true,
                               /*screen_live_preview=*/true);
  assert(!closed_flags.live_preview);
  assert(!closed_flags.suppress_guest_ui4);
}

}  // namespace

int main() {
  TestViewPolicyValid3dAndNegativeControls();
  TestNativeHudPolicyAndNegativeControls();
  TestAllow2dUi4OnlyAndZeroXenosBypassPolicies();
  TestSeparateLegacyHudOverlayAndHudOnlyDiffMode();
  TestLoadingScreenHoldPolicy();
  TestCockpitSteerWheelPolicy();
  TestNativeFmvClosePolicyAndNegativeControls();
  TestLivePreviewPauseBlurSuppressionAndFinishCloseCleanup();
  return 0;
}
