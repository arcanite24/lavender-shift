#pragma once

#include "telemetry/forza_dash.h"

namespace lavender_shift::telemetry {

// Whether telemetry_udp is on, so the per-frame car read runs for it.
bool Wanted();
// telemetry_udp_moving_only: send "race off" while the car stands still.
bool MovingOnly();

// Sends one sample as a Forza Data Out Dash/Horizon packet to
// telemetry_udp_target. Called once per simulation step from telemetry_probe.
void Send(const CarSample& sample);

}  // namespace lavender_shift::telemetry
