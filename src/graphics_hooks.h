#pragma once

namespace lavender_shift::graphics {

// Applies disable_motion_blur to the blur strengths the scene stored.
void ApplyMotionBlur();
// Logs the settings hooks' call counts every 600 steps (lavender_log_hooks).
void LogHookCalls();

}  // namespace lavender_shift::graphics
