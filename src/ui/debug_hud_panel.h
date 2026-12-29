#pragma once

#include <functional>

namespace lavender_shift::ui {

struct DebugHudCallbacks {
  std::function<void()> toggle_renderer;
  std::function<void()> capture_dual_pair;
  std::function<void()> capture_deep_bookmark;
  std::function<void()> capture_audio_bookmark;
};

void InstallDebugHudPanel(DebugHudCallbacks callbacks);
void UninstallDebugHudPanel();

}  // namespace lavender_shift::ui
