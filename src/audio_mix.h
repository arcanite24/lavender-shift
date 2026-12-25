#pragma once

#include <array>
#include <cstdint>

namespace lavender_shift::audio_mix {

// Called on the simulation thread every step.
void Update();
// Reads the 9 active mixer snapshot IDs once the mixer table has been located.
bool CurrentSnapshots(std::array<int32_t, 9>& out);
// Returns the live CAudioDynamics* guest address once located, else 0.
uint32_t MixerAddress();

}  // namespace lavender_shift::audio_mix
