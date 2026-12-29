// User interface update at a lower rate, after Pinyon Shift's
// src/guest_native/ui_update.cpp (its #1071 P3).
//
// The simulation thread updates the user interface once a frame through
// CUserInterface4's update (sub_83000358; FH1 base sub_82E71F90, mapped by
// context and the same 150 instructions after masking addresses and
// offsets). It takes the frame time in f1 and walks the scene manager, the
// custom controls (the minimap renderer and its layers, the HUD stackers)
// and the HUD.
//
// lavender_ui_update_interval N > 1 runs that update on one frame in N and
// skips the others, passing the skipped frames' time to the next update so
// animations and timers keep their speed. The HUD then moves at 1/N of the
// frame rate.
//
// The custom renderer controls (CCustomRendererCtrl's submit, sub_829435A0;
// FH1 sub_827DAA40, aligned, the same 30 instructions) submit their drawing
// every frame from inside the update, and a frame without that submission
// shows garbage where the minimap goes. The submission reads only the
// control's own fields, so on skipped frames each control seen in the last
// full update is submitted again on its own.
//
// Pinyon measured one frame in two as 0.46-0.70 ms of CPU a frame off the
// simulation thread on the Steam Deck and within noise on the Odin 2, so
// every frame stays the default. GRAPHICS > HUD UPDATES sets it.

#include <array>
#include <cstdint>

#include <rex/cvar.h>
#include <rex/input/input_system.h>
#include <rex/platform.h>
#include <rex/ppc/context.h>
#include <rex/ppc/func.h>

#include "diagnostics/cpu_profiler.h"
#include "guest_native/guest_native.h"
#include "native_renderer/forzatech_bridge/forzatech_bridge.h"
#include "native_renderer/ui4_bridge/ui4_passive_hooks.h"

REXCVAR_DEFINE_UINT32(lavender_ui_update_interval,
                      1, "Lavender Shift",
                      "Run the user interface update on one frame in N, carrying the "
                      "skipped frames' time; custom renderer controls such as the minimap "
                      "still draw every frame (1 = every frame)")
    .lifecycle(rex::cvar::Lifecycle::kHotReload);
REXCVAR_DEFINE_UINT32(lavender_ui_update_max_hz,
                      (REX_PLATFORM_LINUX && !REX_PLATFORM_ANDROID) ? 30 : 60, "Lavender Shift",
                      "Cap CUserInterface4 per-frame update rate in Hz when running at high "
                      "frame rates (0 = uncapped; default 60 Hz saves ~1 ms/frame during 144 fps "
                      "driving with instant wake on any controller button press)")
    .range(0, 240)
    .lifecycle(rex::cvar::Lifecycle::kHotReload);

extern "C" REX_FUNC(__imp__sub_829435A0);

#include "manual_save.h"

namespace lavender_shift::guest_native {
namespace {

uint32_t Interval() { return REXCVAR_GET(lavender_ui_update_interval); }
uint32_t MaxHz() { return REXCVAR_GET(lavender_ui_update_max_hz); }
// Also on while SAVE GAME waits: the title's full save runs from here
// (src/manual_save.cpp).
bool Enabled() {
  return Interval() > 1 || MaxHz() > 0 || manual_save::Pending() ||
         lavender_shift::native_renderer::forzatech_bridge::IsNativeFullBypassActive();
}

// Only the simulation thread runs the update and the controls' submissions.
constexpr size_t kMaxControls = 16;
struct State {
  uint32_t ui_object = 0;
  uint32_t skipped = 0;
  double carried = 0.0;
  uint16_t last_buttons = 0u;
  // Controls submitted during the last full update, and the one running.
  std::array<uint32_t, kMaxControls> controls{};
  size_t control_count = 0;
  std::array<uint32_t, kMaxControls> recording{};
  size_t recording_count = 0;
  bool recording_open = false;
};
State state;

void CloseRecording() {
  if (!state.recording_open) return;
  state.recording_open = false;
  state.controls = state.recording;
  state.control_count = state.recording_count;
}

bool UiUpdateNative(PPCContext& ctx, uint8_t* base) {
  manual_save::Update();
  const uint32_t explicit_interval = Interval();
  const uint32_t max_hz = MaxHz();
  const bool stage4_hud =
      lavender_shift::native_renderer::forzatech_bridge::IsNativeFullBypassActive();
  if (explicit_interval <= 1 && max_hz == 0 && !stage4_hud) {
    return false;  // the original updates
  }
  CloseRecording();
  if (ctx.r3.u32 != state.ui_object) {
    state = State{};
    state.ui_object = ctx.r3.u32;
  }
  const double dt = ctx.f1.f64;
  uint16_t cur_buttons = 0u;
  if (auto* input = rex::input::InputSystem::Live()) {
    rex::input::X_INPUT_STATE st{};
    if (input->GetState(0u, &st) == 0u) {
      cur_buttons |= static_cast<uint16_t>(st.gamepad.buttons);
    }
    for (uint32_t port = 0u; port < 4u; ++port) {
      rex::input::X_INPUT_STATE pad{};
      if (input->GetHostPadState(port, &pad) == 0u) {
        cur_buttons |= static_cast<uint16_t>(pad.gamepad.buttons);
      }
    }
  }
  const bool button_activity = (cur_buttons != state.last_buttons);
  state.last_buttons = cur_buttons;
  const bool pure_driving =
      lavender_shift::native_renderer::forzatech_bridge::IsNativePureDrivingActive();
  const bool narrow_view =
      lavender_shift::native_renderer::forzatech_bridge::IsNarrowView();
  const bool native_ui4_elide =
      lavender_shift::native_renderer::ui4_bridge::Ui4PassiveBridge::Instance()
          .IsNativeElideEnabled();
  // Determine whether this frame should skip the full UI4 tree walk:
  // Only allow skipping during pure driving with no controller button edge so menus
  // (Garage, Autoshow, Pause, Map, Pre-Race) never drop rising-edge inputs,
  // and desktop max_hz=0 runs smoothly every frame without Period-3 CPU sawtooth.
  bool should_skip = false;
  if (native_ui4_elide) {
    if (pure_driving && !narrow_view && !button_activity) {
      if (explicit_interval > 1) {
        should_skip = (state.skipped + 1) < explicit_interval;
      } else if (max_hz > 0 && dt > 0.0 && dt < 0.05) {
        const double min_period = 0.92 / double(max_hz);
        should_skip = (state.carried + dt) < min_period && state.skipped < 7;
      }
    }
  } else if (stage4_hud && pure_driving && !narrow_view && !button_activity &&
             dt > 0.0 && dt < 0.05) {
    // During Stage 4 native driving HUD, keep guest UI4 tree walk at ~60 Hz
    // (<= 16 ms steps so Anark prompt Hide/Show timelines and [X] event activations
    // never miss a callback or hit CUserInterface4::Update's max_dt clamp, while
    // CustomRendererNative still skips minimap Xenos submissions).
    // Allow up to 7 skips so unlocked 250-500 FPS stays smoothly at ~60 Hz.
    should_skip = (state.carried + dt) < 0.015 && state.skipped < 7;
  } else if (state.control_count != 0 && !button_activity) {
    if (explicit_interval > 1) {
      should_skip = (state.skipped + 1) < explicit_interval;
    } else if (max_hz > 0 && !narrow_view && dt > 0.0 && dt < 0.05) {
      const double min_period = 0.92 / double(max_hz);
      should_skip = (state.carried + dt) < min_period && state.skipped < 3;
    }
  }
  if (should_skip) {
    ++state.skipped;
    state.carried += dt;
    if (!stage4_hud) {
      for (size_t i = 0; i < state.control_count; ++i) {
        PPCContext call = ctx;
        call.r3.u64 = state.controls[i];
        __imp__sub_829435A0(call, base);
      }
    }
    return true;  // the rest of the update waits for the next full frame
  }
  // A full update with the summed time; it records the custom renderers.
  ctx.f1.f64 += state.carried;
  state.skipped = 0;
  state.carried = 0.0;
  state.recording_count = 0;
  state.recording_open = true;
  return false;
}

bool CustomRendererNative(PPCContext& ctx, uint8_t* /*base*/) {
  if (state.recording_open && state.recording_count < kMaxControls) {
    const uint32_t control = ctx.r3.u32;
    bool seen = false;
    for (size_t i = 0; i < state.recording_count; ++i) seen |= state.recording[i] == control;
    if (!seen) state.recording[state.recording_count++] = control;
  }
  if (lavender_shift::native_renderer::forzatech_bridge::IsNativeFullBypassActive() &&
      !lavender_shift::native_renderer::ui4_bridge::Ui4PassiveBridge::Instance()
           .IsNativeElideEnabled()) {
    return true;
  }
  return false;  // the original submits
}

Replacement ui_update_replacement = {
    .name = "ui.update_interval",
    .guest_address = 0x83000358u,
    .guest_code_size = 600,
    .guest_code_fnv1a = 0xA238C3738F683233ull,
    .returns = kReturnNone,
    .enabled = Enabled,
    .native = UiUpdateNative,
    .written = nullptr,
    .verify = nullptr,
    .cpu_prof_stage = static_cast<uint8_t>(diagnostics::CpuStage::kUiUpdate) + 1u,
};

Replacement custom_renderer_replacement = {
    .name = "ui.custom_renderer_submit",
    .guest_address = 0x829435A0u,
    .guest_code_size = 120,
    .guest_code_fnv1a = 0x9499E9492C857248ull,
    .returns = kReturnNone,
    .enabled = Enabled,
    .native = CustomRendererNative,
    .written = nullptr,
    .verify = nullptr,
    .cpu_prof_stage = static_cast<uint8_t>(diagnostics::CpuStage::kUiUpdate) + 1u,
};

}  // namespace
}  // namespace lavender_shift::guest_native

LAVENDER_GUEST_NATIVE(83000358, ::lavender_shift::guest_native::ui_update_replacement)
LAVENDER_GUEST_NATIVE(829435A0, ::lavender_shift::guest_native::custom_renderer_replacement)
