#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace lavender_shift::native_renderer::forzatech_bridge {

// Pure view-ownership policy deciding when Native 3D may take over the frame.
// Prevents Native from staying active over full-screen Xenos 2D screens where
// game_mode remains 17 and is_paused remains false and TU2 stops issuing
// pass_id == 9 world renders.
inline bool ShouldAllowNativeValid3d(bool has_player, bool load_game_ready, bool camera_valid,
                                     bool is_showroom, bool pause_open, bool rewind_active,
                                     bool game_view_active, bool narrow_view, bool host_ui_open,
                                     bool world_pass9_ever, bool world_pass9_recent,
                                     bool map_active) {
  if (map_active || !has_player || !load_game_ready || !camera_valid) return false;
  if (is_showroom || pause_open || rewind_active) return true;
  if (world_pass9_ever && !world_pass9_recent) return false;
  if (game_view_active) return true;
  return narrow_view && world_pass9_recent && !host_ui_open;
}

// Pure 2D-only UI4 swap routing policy: routes to hud_only_diff_mode=1 (black
// 2D background behind UI4) ONLY when valid_3d is false under UI4 ownership.
inline bool ShouldAllow2dUi4Only(bool valid_3d, bool ui4_owns_hud, uint32_t compare_mode,
                                 bool has_submit_ui4_stream, bool has_ui4_frame) {
  if (valid_3d) return false;
  return (ui4_owns_hud && compare_mode == 0u) ||
         (has_submit_ui4_stream &&
          (compare_mode == 4u || compare_mode == 5u || ui4_owns_hud) && has_ui4_frame);
}

// Pure HUD-ownership policy deciding when Native composites the Stage 4 HUD.
// Keeps CLI --compare=3 3D-only for run-global-parity.py suites 01..04 while
// enabling Stage 4 Native HUD inside user-initiated F12 dual captures.
inline bool ShouldDrawNativeHud(uint32_t compare_mode, bool dual_capture_active,
                                uint32_t bypass_stage, bool full_bypass_active,
                                bool holding_stage4_exit, bool pure_driving_stage4,
                                bool req_has_hud, bool hud_enabled,
                                bool ui4_native_stream_active = false) {
  if (!hud_enabled) return false;
  if (ui4_native_stream_active && compare_mode == 0u) return false;
  if (compare_mode == 4u || compare_mode == 5u) return true;
  if (dual_capture_active && compare_mode == 3u && bypass_stage >= 4u && pure_driving_stage4) {
    return true;
  }
  return compare_mode == 0u && (full_bypass_active || holding_stage4_exit) &&
         pure_driving_stage4 && !req_has_hud;
}

// Pure separate-HUD-overlay policy: never allocate/composite the legacy
// synthesized Stage 4 HUD overlay (`record_hud_overlay`) over the same frame
// when the guest-authoritative UI4 stream owns the HUD (ui4_native_elide=true
// with submit_ui4_stream available), preventing double-drawn tach/minimap
// under temporal upscalers such as SGSR2.
inline bool ShouldUseSeparateLegacyHudOverlay(bool compare_is_normal, bool host_ui_open,
                                              bool draw_native_hud,
                                              bool has_record_hud_overlay_api,
                                              bool upscaler_or_fg_active,
                                              bool ui4_owns_hud) {
  return compare_is_normal && !host_ui_open && draw_native_hud &&
         has_record_hud_overlay_api && upscaler_or_fg_active && !ui4_owns_hud;
}

inline bool ShouldRecordSeparateLegacyHudOverlay(bool separate_hud_overlay,
                                                 bool ui4_stream_submitted) {
  return separate_hud_overlay && !ui4_stream_submitted;
}

// Pure ShiftFrameDesc::hud_only_diff_mode policy:
//   1 = compare=4/5 HUD-only diff pass
//   2 = suppress legacy synthesized Stage 4 HUD (either because separate_hud_overlay
//       owns it, or because guest-authoritative UI4 native elision owns the HUD and
//       must NEVER fall back to game_hud_core's generic dial).
//   0 = normal legacy Stage 4 HUD inside record_frame.
inline uint32_t ResolveHudOnlyDiffMode(bool hud_only_diff, bool separate_hud_overlay,
                                       bool ui4_owns_hud) {
  if (hud_only_diff) return 1u;
  if (separate_hud_overlay || ui4_owns_hud) return 2u;
  return 0u;
}

// Pure Zero-Xenos UI4 bypass policy: keeps full Xenos bypass (3D + HUD + 2D)
// active across all game states when native UI4 elision owns the entire frame,
// while strictly disabling it for lockstep compare=1..5, F12 dual-capture, and
// parity-bundle captures.
inline bool ShouldEnableUi4ZeroXenosBypass(bool renderer_is_native, bool renderer_ready,
                                           bool ui4_elide_enabled, uint32_t compare_mode,
                                           bool dual_cap_active, bool parity_force) {
  return renderer_is_native && renderer_ready && ui4_elide_enabled && compare_mode == 0u &&
         !dual_cap_active && !parity_force;
}

// Pure Xenos HUD composite suppression policy: prevents stale/pre-elide Xenos
// HUD resolve textures from double-drawing over Native ShiftFixedFuncUiExecutor
// when lavender_ui4_native_elide is active in normal native playback (compare=0),
// while preserving compare=5 lockstep oracle compositing.
inline bool ShouldSkipXenosHudComposite(bool host_ui_open, uint32_t compare_mode,
                                        bool ui4_native_elide_active) {
  return host_ui_open || (compare_mode == 0u && ui4_native_elide_active);
}

// Pure loading-screen priming hold policy: hold loading transitions behind the
// retail loading screen while Native streams the destination world in both normal
// gameplay (compare=0) and 3D lockstep parity (compare=3), while leaving UI4-only
// (compare=4/5) and bisect (compare=1/2) runs unchanged.
inline bool ShouldHoldLoadingScreenForPriming(bool renderer_is_native, uint32_t compare_mode,
                                              bool save_decrypted) {
  if (!renderer_is_native || !save_decrypted) return false;
  return compare_mode == 0u || compare_mode == 3u;
}

// Pure cockpit steering-wheel angle policy (radians, +/-90 deg):
// Authoritative dynamics.controls.steer ([-1, +1]) provides full lock-to-lock
// cockpit wheel motion even at highway speed, falling back to front_steer_rad * 2.4f
// only if steer_in is non-finite.
inline float ResolveCockpitSteerWheelRad(float steer_in, bool has_front_steer,
                                         float front_steer_rad) {
  constexpr float kHalfPi = 1.5707963f;
  if (std::isfinite(steer_in)) {
    return std::clamp(steer_in, -1.0f, 1.0f) * kHalfPi;
  }
  if (has_front_steer && std::isfinite(front_steer_rad)) {
    return std::clamp(front_steer_rad * 2.4f, -kHalfPi, kHalfPi);
  }
  return 0.0f;
}

// Pure FMV-ownership termination policy preventing fullscreen splash/intro FMVs
// from remaining latched across menus or 3D gameplay when guest XMedia finishes
// first, is skipped, or native FMV reaches end-of-stream without a follow-up
// XMedia poll.
inline bool ShouldCloseNativeFmv(bool native_finished, bool valid_3d_active,
                                 bool guest_poll_seen, uint64_t now_ns,
                                 uint64_t last_guest_poll_ns,
                                 uint64_t poll_timeout_ns = 400'000'000ull) {
  if (native_finished || valid_3d_active) return true;
  if (guest_poll_seen && last_guest_poll_ns > 0u && now_ns > last_guest_poll_ns &&
      (now_ns - last_guest_poll_ns) >= poll_timeout_ns) {
    return true;
  }
  return false;
}

// Pure pause-blur policy for native 3D frames:
// Apply the pause Gaussian blur when the guest pause menu or HostUi is open,
// EXCEPT when HostUi Live World Preview (F6 -> Graphics Split View / Fullscreen
// Peek) is active so the live 3D world renders 100% crisp and unblurred.
inline bool ShouldApplyPauseBlur(bool pause_open, bool host_ui_open,
                                 bool host_ui_live_preview) noexcept {
  if (host_ui_live_preview) return false;
  return pause_open || host_ui_open;
}

// Pure guest UI4 suppression policy for HostUi:
// Suppress guest UI4 stream playback whenever HostUi displays a full UI4 menu
// OR Live World Preview (so guest pause menus never bleed over the 3D scene).
inline bool ShouldSuppressGuestUi4ForHostUi(bool full_ui4_menu_suppress,
                                            bool host_ui_live_preview) noexcept {
  return full_ui4_menu_suppress || host_ui_live_preview;
}

struct HostUiBridgeFlags {
  bool live_preview = false;
  bool suppress_guest_ui4 = false;
};

// Pure state-transition resolver for HostUi -> ForzaTech bridge flags
// (including FinishClose cleanup when `is_open == false`).
inline HostUiBridgeFlags ResolveHostUiBridgeFlags(bool is_open, bool ui4_renderer_ready,
                                                  bool screen_painted, bool full_backdrop,
                                                  bool screen_live_preview) noexcept {
  if (!is_open) {
    return {false, false};
  }
  const bool full_ui4_suppress = ui4_renderer_ready && !screen_painted && full_backdrop;
  return {screen_live_preview,
          ShouldSuppressGuestUi4ForHostUi(full_ui4_suppress, screen_live_preview)};
}

}  // namespace lavender_shift::native_renderer::forzatech_bridge
