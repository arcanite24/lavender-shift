#pragma once

#include <filesystem>

namespace lavender_shift::mods {

// The immersive camera (docs/PINYON_PARITY.md LP-2.6), Pinyon Shift's extra
// camera-physics layers: G-forces, the throttle and brake jolt, corner lean,
// speed shake, braking vibration, breathing, head sway, and the 6 OpenTrack
// 6-DoF head-tracking axes (DriverCam & Hood). At start the game rebuilds
// the disc's media/camera.zip with the layers appended to CameraPhysics.xml
// into `cache_root`/immersive_camera, and serves it ahead of any mod through
// the overlay device. The archive is built again when the disc's changes.
// The IMMERSIVE CAMERA rows scale each effect group live
// (LavenderImmersiveCameraLayer); at 0 a group is off, and groups 5-10 follow
// head_tracking::Current().
//
// Returns the folder to serve as a game root (its media/camera.zip), or an
// empty path when both lavender_immersive_camera and head_tracking are off or
// the build failed.
std::filesystem::path BuildImmersiveCamera(const std::filesystem::path& game_data_root,
                                           const std::filesystem::path& cache_root);

}  // namespace lavender_shift::mods
