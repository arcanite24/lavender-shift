#include "hud_toggle.h"

#include <cstdint>

#include <rex/cvar.h>
#include <rex/logging.h>

#include "diagnostics.h"
#include "guest_memory.h"

// Not saved: a hidden HUD at the next start would look like a bug.
REXCVAR_DEFINE_BOOL(hud_hidden, false, "Lavender Shift",
                    "Hide the game's HUD (minimap, speedometer, banners) for clean screenshots; "
                    "F2 flips it")
    .lifecycle(rex::cvar::Lifecycle::kHotReload);

// In FH2 TU2, all 12 HUD visibility updaters (e.g. sub_82950A50 / sub_82958348)
// hide the HUD element while the byte at 0x83449CA2 is set and show it again
// once cleared. The launch_options.nohud byte (+3209 on 0x83427B80) is only
// read when an element is first created, so writing it at run time has no
// immediate effect. The toggle holds 0x83449CA2 at 1 while hidden and restores
// the saved value when shown again.
namespace {

constexpr uint32_t kHudHidden = 0x83449CA2u;

bool g_applied = false;
uint8_t g_saved = 0;

}  // namespace

namespace lavender_shift::hud {

void Toggle() {
  rex::cvar::SetFlagByName("hud_hidden", REXCVAR_GET(hud_hidden) ? "false" : "true");
}

void Update() {
  const bool hidden = REXCVAR_GET(hud_hidden);
  if (hidden) {
    if (!g_applied) g_saved = guest::LoadU8(kHudHidden);
    guest::StoreU8(kHudHidden, 1);
  } else if (g_applied) {
    guest::StoreU8(kHudHidden, g_saved);
  }
  if (hidden != g_applied) {
    g_applied = hidden;
    REXLOG_INFO("HUD {}", hidden ? "hidden" : "shown");
    diagnostics::RecordEvent("hud.toggled", {{"hidden", hidden ? "1" : "0"}});
  }
}

}  // namespace lavender_shift::hud
