#pragma once

#include <imgui.h>

#include <rex/ui/style.h>

namespace lavender_shift::ui {

// Interim player-facing look for the SDK's ImGui surfaces (XAM message box,
// virtual keyboard, achievement toast, achievement list) until the host UI
// layer draws them with the game's own assets.

// Adds a readable system font rasterized for `dpi_scale` and makes it the
// default. Keeps the SDK's debug font when no system font is found.
void ConfigureHostFonts(ImFontAtlas* atlas, float dpi_scale);

// Monospace font rasterized for the F3 debug HUD (nullptr if unavailable).
ImFont* DebugMonospaceFont();

// Applies the palette and spacing on top of the SDK defaults.
void ConfigureHostStyle(ImGuiStyle& imgui_style, rex::ui::Style& ui_style);

}  // namespace lavender_shift::ui
