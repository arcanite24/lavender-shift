// The loading screen's minimum time on screen, after Pinyon Shift's
// src/guest_native/loading_screen.cpp (its docs/CONSOLE_ERA_RESEARCH.md,
// "Loading screen minimum time").
//
// When the title shows its tip loading screen, the renderer's show method
// (sub_8261C510; FH1 base sub_825A2CB8, an exact match) sets a deadline at
// renderer +2088: the render stopwatch plus a minimum time on screen (float
// +2072). The main thread's load step yields until the render frame clears
// that deadline (-1.0), so a load that finishes early still waits it out. On
// a disc the load outlasted it; from a modern drive it is pure waiting.
//
// With lavender_loading_screen_minimum off (the default), this wrapper runs
// the title's show method and then clears the deadline, as the render frame
// would once it passed. The loading screen still appears and fades; it
// leaves when loading is done.

#include <bit>
#include <cstdint>
#include <cstring>

#include <fmt/format.h>

#include <rex/cvar.h>
#include <rex/memory.h>
#include <rex/ppc/context.h>
#include <rex/ppc/func.h>

#include "diagnostics.h"
#include "guest_native/guest_native.h"
#include "native_renderer/forzatech_bridge/forzatech_bridge.h"
#include "oracle_trace.h"

REXCVAR_DEFINE_BOOL(lavender_loading_screen_minimum, false, "Lavender Shift",
                    "Keep the console's minimum time on screen for loading screens even when "
                    "loading finished sooner")
    .lifecycle(rex::cvar::Lifecycle::kHotReload);
REXCVAR_DEFINE_BOOL(lavender_skip_copyright_screen, true, "Lavender Shift",
                    "Skip the boot copyright and legal disclaimer screen (P_STA_Disclaimer.xds)")
    .lifecycle(rex::cvar::Lifecycle::kHotReload);

extern "C" REX_FUNC(__imp__sub_8261C510);
extern "C" REX_FUNC(__imp__sub_8260C010);

namespace lavender_shift::guest_native {
namespace {

constexpr uint32_t kMinimumOffset = 2072;
constexpr uint32_t kDeadlineOffset = 2088;
// -1.0 as a double: the render frame's "no deadline" value.
constexpr uint64_t kNoDeadline = 0xBFF0000000000000ull;
// CLoadingScreen::m_bShowBootDisclaimer (read by sub_82615BE8 at 0x82615C20,
// cleared by sub_8260C010 at 0x8260C034 when the path at 0x8335AA34 is empty).
constexpr uint32_t kDisclaimerActiveOffset = 3292;

bool SkipMinimum() { return !REXCVAR_GET(lavender_loading_screen_minimum); }

bool ShowWithoutMinimum(PPCContext& ctx, uint8_t* base) {
  const uint32_t renderer = ctx.r3.u32;
  __imp__sub_8261C510(ctx, base);
  auto* deadline = rex::memory::GuestPtr<rex::be_u64*>(base, renderer + kDeadlineOffset);
  if (lavender_shift::native_renderer::forzatech_bridge::ShouldHoldLoadingScreenForPriming()) {
    const uint64_t raw = *deadline;
    double d = 0.0;
    std::memcpy(&d, &raw, sizeof(d));
    if (d > 0.0 && d < 1e9) {
      d += 3.0;
      uint64_t ext = 0;
      std::memcpy(&ext, &d, sizeof(ext));
      *deadline = ext;
    }
    lavender_shift::native_renderer::forzatech_bridge::RegisterLoadingScreenDeadline(renderer);
    return true;
  }
  if (uint64_t(*deadline) != kNoDeadline) {
    const float minimum = std::bit_cast<float>(
        uint32_t(*rex::memory::GuestPtr<rex::be_u32*>(base, renderer + kMinimumOffset)));
    diagnostics::RecordEvent("loading_screen.minimum_skipped",
                             {{"seconds", fmt::format("{:.2f}", minimum)}});
    oracle_trace::NoteLoadingScreen(minimum);
  }
  *deadline = kNoDeadline;
  return true;
}

Replacement show_replacement = {
    .name = "render.loading_screen_minimum",
    .guest_address = 0x8261C510u,
    .guest_code_size = 132,
    .guest_code_fnv1a = 0x94732EF18E2D7012ull,
    .returns = kReturnNone,
    .enabled = SkipMinimum,
    .native = ShowWithoutMinimum,
    .written = nullptr,
};

bool SkipCopyrightScreenEnabled() {
  return REXCVAR_GET(lavender_skip_copyright_screen);
}

// Mirrors sub_8260C010's own empty-path early-out: clear the disclaimer active
// flag at renderer +3292 without loading P_STA_Disclaimer.xds.
bool SkipBootDisclaimer(PPCContext& ctx, uint8_t* base) {
  if (ctx.r3.u32 != 0u) {
    *rex::memory::GuestPtr<uint8_t*>(base, ctx.r3.u32 + kDisclaimerActiveOffset) = 0u;
  }
  return true;
}

Replacement boot_disclaimer_replacement = {
    .name = "render.boot_disclaimer",
    .guest_address = 0x8260C010u,
    .guest_code_size = 44,
    .guest_code_fnv1a = 0xEBC97BD0AFB4E3C8ull,
    .returns = kReturnNone,
    .enabled = SkipCopyrightScreenEnabled,
    .native = SkipBootDisclaimer,
    .written = nullptr,
};

}  // namespace
}  // namespace lavender_shift::guest_native

LAVENDER_GUEST_NATIVE(8261C510, ::lavender_shift::guest_native::show_replacement)
LAVENDER_GUEST_NATIVE(8260C010, ::lavender_shift::guest_native::boot_disclaimer_replacement)
