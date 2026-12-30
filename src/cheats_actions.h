#pragma once

namespace lavender_shift::cheats {

// Executes queued live cheats (Free Camera, Live Credits, Time of Day, Fame,
// Wristband, Skill Chain, Vehicle Actions) and active continuous cheats
// (No Damage, Always Clean, Endless Skill Chain, Freeze AI Cars, Freeze Player
// Car) safely on the simulation thread. Zero cost when nothing is active or
// queued.
void UpdateLiveActions(double delta_seconds = 0.0);

}  // namespace lavender_shift::cheats
