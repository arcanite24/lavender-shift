#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <string_view>

namespace rex {
struct RuntimeConfig;
namespace system {
class IGraphicsSystem;
struct NativeGuestOutputRenderContext;
}  // namespace system
namespace ui {
class Window;
class WindowedAppContext;
}  // namespace ui
}  // namespace rex

namespace lavender_shift::fh2_render_test {

// Loads the optional scripted FH2 render test and replaces physical input
// with its deterministic controller stream. Invalid requests fail the process.
void Configure(rex::RuntimeConfig& config);
bool Enabled();
std::filesystem::path OutputDirectory();

// Called at the final guest-output boundary. Returns false because validation
// observes the real output and never claims or modifies it.
bool ObserveOutput(const rex::system::NativeGuestOutputRenderContext& context);

// Records FH2's active vehicle presentation transform for timing validation.
void ObserveVehiclePose(float x, float y, float z);

// Records a guest movie (.wmv) open, for scripted waits on movie playback.
void ObserveMovieOpened(std::string_view guest_path);

// Records any guest file open, for scripted waits on assets a screen loads.
void ObserveFileOpened(std::string_view guest_path);

// Native world session mode (17 is free roam, 3 is an event in ForzaTech).
void ObserveGameMode(uint32_t mode);

uint64_t CurrentFrame();

void Start(rex::system::IGraphicsSystem* graphics_system,
           rex::ui::WindowedAppContext* app_context, rex::ui::Window* window,
           std::function<void()> before_close = {});
void Stop();

}  // namespace lavender_shift::fh2_render_test
