#pragma once

#include <cstdint>
#include <string_view>

namespace lavender_shift::oracle_trace {

// Opt-in white-box runtime tracer controlled by --lavender_oracle_trace=<path.jsonl>.
// Zero overhead when the CVar is empty.
bool Enabled();
void NoteFileOpen(std::string_view guest_path);
void NoteLoadingScreen(float minimum_seconds);
void OnSimulationStep(double delta_seconds);
void Shutdown();

}  // namespace lavender_shift::oracle_trace
