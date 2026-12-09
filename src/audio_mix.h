#pragma once

#include <array>
#include <cstdint>

namespace lavender_shift::audio_mix {

// Called on the simulation thread every step.
void Update();
// Reads the 9 active mixer snapshot IDs once the mixer table has been located.
bool CurrentSnapshots(std::array<int32_t, 9>& out);

}  // namespace lavender_shift::audio_mix
