#pragma once

#include <array>
#include <cmath>
#include <cstdint>

namespace lavender_shift::camera {

// FH2 CameraSettings.ini FollowLowCam / FollowHighCam tuning block (16 floats,
// verified with lavender_camera_probe in free roam; +2 floats vs FH1's 14):
//   0 height, 1 radius, 2 target height, 3 (0),
//   4/5 min/max height above ground, 6/7 near/far clip, 8 FOV in degrees,
//   9/10 yaw spring K/D, 11 yaw damping scale, 12 yaw max speed,
//   13 height spring K, 14 (10), 15 height spring D.
using Tuning = std::array<float, 16>;

inline constexpr uint32_t kFovIndex = 8;
inline constexpr uint32_t kYawSpringK = 9;
inline constexpr uint32_t kYawSpringD = 10;
inline constexpr uint32_t kHeightSpringK = 13;
inline constexpr uint32_t kHeightSpringD = 15;

// An offset on a per-camera placement value (+268 height, +276 radius) that the
// title may replace on a car change or camera reset: any value other than the
// last one written becomes the new authored base.
struct Offset {
  float base = 0.0f;
  float written = 0.0f;
  bool initialized = false;

  float Apply(float current, float offset) {
    if (!initialized || current != written) base = current;
    initialized = true;
    written = base + offset;
    return written;
  }
};

// Scales FOV and yaw/height spring stiffness while preserving the damping ratio
// (d^2 / k = const). Unlike FH1, height/radius min/max entries ([0], [4], [5])
// are NOT edited here: in FH2 a camera starting after an edit of [4]/[5] bakes
// them into its own +268/+280 placement, causing double-counted offsets across
// resets. Height and distance are applied exclusively via Offset::Apply on the
// live camera's +268/+276 fields (see src/camera_editor.cpp).
inline Tuning Adjust(Tuning stock, float fov, float stiffness) {
  stock[kFovIndex] *= fov;
  const float damping_scale = std::sqrt(stiffness);
  stock[kYawSpringK] *= stiffness;
  stock[kYawSpringD] *= damping_scale;
  stock[kHeightSpringK] *= stiffness;
  stock[kHeightSpringD] *= damping_scale;
  return stock;
}

}  // namespace lavender_shift::camera
