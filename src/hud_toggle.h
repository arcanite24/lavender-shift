#pragma once

namespace lavender_shift::hud {

// Flips the hud_hidden setting (the F2 HUD toggle key).
void Toggle();

// Applies hud_hidden to FH2 TU2's HUD hidden byte (0x83449CA2) when set or
// restored; called on the simulation thread each step. Writes nothing until
// the player toggles the HUD.
void Update();

}  // namespace lavender_shift::hud
