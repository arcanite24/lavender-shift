#include "native_renderer/forzatech_bridge/fh2_world_markers.h"

#include <cassert>
#include <cmath>
#include <cstdint>
#include <limits>

namespace {

using namespace lavender_shift::native_renderer::forzatech_bridge;

bool Near(double a, double b, double eps = 1e-3) { return std::fabs(a - b) <= eps; }

void TestWorldMarkerClassificationAndVisibility() {
  const double player_pos[3] = {-4230.0, 65.0, -1735.0};
  const float hub_pos[3] = {-4260.0f, 64.5f, -1705.0f};
  Fh2WorldMarker wm{};

  // Positive: visible pink (H) Horizon Hub destination marker.
  assert(DecodeFh2WorldMarker(Fh2HudL6Layout::kVtActDestination0, hub_pos, 1u, 1u, 2u, true, 1u, 0u,
                              player_pos, Fh2WorldMarkerLayout::kDefaultMaxDistMeters, wm));
  assert(wm.marker_kind == FH2_WORLD_MARKER_HUB);
  assert(wm.poi_icon_id == 0u);
  assert(wm.color_rgba == 0xFFFF2A9Du);
  // Verified Xenos tod_noon oracle hub stem height (27.7 m; negative control rejects off-screen 42.0 m).
  assert(Near(wm.stem_height_m, 27.7, 0.1));
  assert(wm.stem_height_m < 35.0f);
  assert(wm.is_visible == 1u && wm.is_active == 1u && wm.is_completed == 0u);
  assert(Near(wm.world_pos[0], -4260.0) && Near(wm.world_pos[2], -1705.0));

  // Positive: visible blue race activation pin with completed badge from marker_obj + 44.
  assert(DecodeFh2WorldMarker(Fh2HudL6Layout::kVtActRaceActivation, hub_pos, 1u, 0u, 3u, true, 1u,
                              1u, player_pos, Fh2WorldMarkerLayout::kDefaultMaxDistMeters, wm));
  assert(wm.marker_kind == FH2_WORLD_MARKER_RACE);
  assert(wm.is_completed == 1u);

  // Positive: Bucket List & Speed Camera pins.
  assert(DecodeFh2WorldMarker(Fh2HudL6Layout::kVtActBucketlist0, hub_pos, 1u, 1u, 1u, false, 0u, 0u,
                              player_pos, Fh2WorldMarkerLayout::kDefaultMaxDistMeters, wm));
  assert(wm.marker_kind == FH2_WORLD_MARKER_BUCKET_LIST);

  assert(DecodeFh2WorldMarker(Fh2HudL6Layout::kVtActSpeedCamera0, hub_pos, 1u, 1u, 1u, false, 0u,
                              0u, player_pos, Fh2WorldMarkerLayout::kDefaultMaxDistMeters, wm));
  assert(wm.marker_kind == FH2_WORLD_MARKER_SPEED);

  // NC-R2-1: Hidden CActivity (act+8 == 0) MUST be rejected!
  assert(!DecodeFh2WorldMarker(Fh2HudL6Layout::kVtActDestination0, hub_pos, 0u, 1u, 2u, true, 1u,
                               0u, player_pos, Fh2WorldMarkerLayout::kDefaultMaxDistMeters, wm));

  // NC-R2-2: Hidden marker sub-object (marker_obj+40 == 0) MUST be rejected!
  assert(!DecodeFh2WorldMarker(Fh2HudL6Layout::kVtActDestination0, hub_pos, 1u, 1u, 2u, true, 0u,
                               0u, player_pos, Fh2WorldMarkerLayout::kDefaultMaxDistMeters, wm));

  // NC-R2-3: Unknown/unverified RTTI vtable MUST fail loudly (zero substring guessing)!
  assert(!DecodeFh2WorldMarker(0x82DEADBEEFu, hub_pos, 1u, 1u, 0u, false, 1u, 0u, player_pos,
                               Fh2WorldMarkerLayout::kDefaultMaxDistMeters, wm));

  // NC-R2-4: Origin [0, 0, 0], NaN, and out-of-range markers MUST be rejected!
  const float origin_pos[3] = {0.0f, 0.0f, 0.0f};
  assert(!DecodeFh2WorldMarker(Fh2HudL6Layout::kVtActDestination0, origin_pos, 1u, 1u, 0u, false,
                               1u, 0u, player_pos, Fh2WorldMarkerLayout::kDefaultMaxDistMeters,
                               wm));
  const float nan_pos[3] = {std::numeric_limits<float>::quiet_NaN(), 65.0f, -1705.0f};
  assert(!DecodeFh2WorldMarker(Fh2HudL6Layout::kVtActDestination0, nan_pos, 1u, 1u, 0u, false, 1u,
                               0u, player_pos, Fh2WorldMarkerLayout::kDefaultMaxDistMeters, wm));
  const float far_pos[3] = {5000.0f, 65.0f, 5000.0f};
  assert(!DecodeFh2WorldMarker(Fh2HudL6Layout::kVtActDestination0, far_pos, 1u, 1u, 0u, false, 1u,
                               0u, player_pos, Fh2WorldMarkerLayout::kDefaultMaxDistMeters, wm));
}

void TestAnthemBalloonEmitterClassification() {
  assert(IsFh2AnthemBalloonEmitterName("AMB_Balloons_Static_Low_Emission"));
  assert(IsFh2AnthemBalloonEmitterName("area_22_particles_1_AMB_Balloons_Static_Low_Emission_Instance4"));
  assert(!IsFh2AnthemBalloonEmitterName("AMB_FireworkTrailSmoke"));
  assert(!IsFh2AnthemBalloonEmitterName("Grass1"));
  assert(!IsFh2AnthemBalloonEmitterName(""));
}

void TestWorldMarkerAbiV27Conversion() {
  const double player_pos[3] = {-4230.0, 65.0, -1735.0};
  const float pin_pos[3] = {-4260.0f, 64.5f, -1705.0f};
  Fh2WorldMarker wm{};

  assert(DecodeFh2WorldMarker(Fh2HudL6Layout::kVtActDestination0, pin_pos, 1u, 1u, 2u, true, 1u, 0u,
                              player_pos, Fh2WorldMarkerLayout::kDefaultMaxDistMeters, wm));
  const ShiftWorldMarkerState hub = ConvertFh2WorldMarkerToAbi(wm);
  assert(hub.kind == 1u && hub.color_rgba == 0u && hub.is_active == 1u && hub.is_completed == 0u);
  assert(Near(hub.pos[0], -4260.0) && Near(hub.pos[2], -1705.0));

  // Regression test: live freeroam Festival Hub DestinationArea (0x82008014) has act_visible=1,
  // marker_visible=1, act_active=0 (player outside trigger zone) -> MUST emit ABI is_active=1!
  assert(DecodeFh2WorldMarker(Fh2HudL6Layout::kVtActDestinationArea, pin_pos, 1u, 0u, 0u, true, 1u,
                              0u, player_pos, Fh2WorldMarkerLayout::kDefaultMaxDistMeters, wm));
  assert(wm.is_visible == 1u && wm.is_active == 0u);
  const ShiftWorldMarkerState hub_far = ConvertFh2WorldMarkerToAbi(wm);
  assert(hub_far.kind == 1u && hub_far.color_rgba == 0u && hub_far.is_active == 1u);

  // Negative control: manually invisible marker MUST emit ABI is_active=0.
  wm.is_visible = 0u;
  assert(ConvertFh2WorldMarkerToAbi(wm).is_active == 0u);

  assert(DecodeFh2WorldMarker(Fh2HudL6Layout::kVtActBucketlist0, pin_pos, 1u, 1u, 1u, false, 0u, 0u,
                              player_pos, Fh2WorldMarkerLayout::kDefaultMaxDistMeters, wm));
  assert(ConvertFh2WorldMarkerToAbi(wm).kind == 4u);

  assert(DecodeFh2WorldMarker(Fh2HudL6Layout::kVtActSpeedCamera0, pin_pos, 1u, 1u, 1u, false, 0u, 0u,
                              player_pos, Fh2WorldMarkerLayout::kDefaultMaxDistMeters, wm));
  assert(ConvertFh2WorldMarkerToAbi(wm).kind == 3u);

  // Negative control: Garage ARGB 0xFFF2F4F8 MUST swap to RRGGBBAA 0xF2F4F8FF (never raw ARGB!).
  assert(DecodeFh2WorldMarker(Fh2HudL6Layout::kVtActAutoshow, pin_pos, 1u, 1u, 1u, false, 0u, 0u,
                              player_pos, Fh2WorldMarkerLayout::kDefaultMaxDistMeters, wm));
  const ShiftWorldMarkerState gar = ConvertFh2WorldMarkerToAbi(wm);
  assert(gar.kind == 0u);
  assert(gar.color_rgba == 0xF2F4F8FFu);
  assert(gar.color_rgba != 0xFFF2F4F8u);
}

}  // namespace

int main() {
  TestWorldMarkerClassificationAndVisibility();
  TestAnthemBalloonEmitterClassification();
  TestWorldMarkerAbiV27Conversion();
  return 0;
}
