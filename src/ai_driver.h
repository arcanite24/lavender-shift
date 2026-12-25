#pragma once

#include <cstdint>

namespace lavender_shift::ai_driver {

enum class AiDriverAction : uint8_t {
  kNone = 0,
  kEngage,
  kRelease,
};

// Pure state-machine decision for --lavender_ai_drives_player across TU2 spawn/intro/freeroam.
// Waits until gameplay_ready (LoadGame==24 && CGameControl==0) so AI never latches prematurely
// during loading/spawn intro, and re-engages automatically if TU2 resets car+15400 back to 0.
inline AiDriverAction EvaluateAiDriverStep(bool wanted, uint32_t car, uint32_t current_ai_car,
                                           uint32_t control_mode, uint32_t game_mode,
                                           bool gameplay_ready) {
  constexpr uint32_t kFreeRoam = 17u;
  if (!wanted) {
    return (current_ai_car != 0u) ? AiDriverAction::kRelease : AiDriverAction::kNone;
  }
  if (car == 0u || !gameplay_ready) {
    return AiDriverAction::kNone;
  }
  if (car == current_ai_car && control_mode == 1u) {
    return AiDriverAction::kNone;
  }
  if (game_mode != kFreeRoam && control_mode != 0u) {
    return AiDriverAction::kNone;
  }
  return AiDriverAction::kEngage;
}

// Called on the simulation thread every step: logs game-mode changes and
// applies the lavender_ai_drives_player diagnostic.
void Update();

// The last game mode read from the session (0xFFFFFFFF when none).
uint32_t GameMode();

}  // namespace lavender_shift::ai_driver
