#pragma once

#include <functional>

namespace lavender_shift::ui {

struct DebugHudCallbacks {
  std::function<void()> toggle_renderer;
  std::function<void()> capture_dual_pair;
};

void InstallDebugHudPanel(DebugHudCallbacks callbacks);
void UninstallDebugHudPanel();

}  // namespace lavender_shift::ui
