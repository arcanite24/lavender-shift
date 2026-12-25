#pragma once

#include <array>
#include <cstdint>

namespace lavender_shift::audio_mix {

// Called on the simulation thread every step.
void Update();
// Reads the 9 active mixer snapshot IDs once the mixer table has been located.
bool CurrentSnapshots(std::array<int32_t, 9>& out);
// Reads the live 10x22 CAudioDynamics clamped category gains and 10 group snapshot IDs.
bool CurrentAuthMix(std::array<float, 22>& out_gains, std::array<int32_t, 10>& out_snaps);
// Returns the live CAudioDynamics* guest address once located, else 0.
uint32_t MixerAddress();

}  // namespace lavender_shift::audio_mix
