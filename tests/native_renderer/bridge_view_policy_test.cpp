#include "native_renderer/forzatech_bridge/bridge_view_policy.h"

#include <cassert>
#include <cstdint>

using lavender_shift::native_renderer::forzatech_bridge::ShouldAllowNativeValid3d;
using lavender_shift::native_renderer::forzatech_bridge::ShouldCloseNativeFmv;
using lavender_shift::native_renderer::forzatech_bridge::ShouldDrawNativeHud;
using lavender_shift::native_renderer::forzatech_bridge::ShouldSkipXenosHudComposite;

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

}  // namespace

int main() {
  TestViewPolicyValid3dAndNegativeControls();
  TestNativeHudPolicyAndNegativeControls();
  TestNativeFmvClosePolicyAndNegativeControls();
  return 0;
}
