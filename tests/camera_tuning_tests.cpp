#include "camera_tuning.h"

#include <cassert>
#include <cmath>
#include <cstdio>

int main() {
  using namespace lavender_shift::camera;

  // Verified FH2 16-float FollowLowCam / FollowHighCam tuning block.
  const Tuning data = {1.0f, 2.0f, 3.0f, 0.0f, 4.0f, 5.0f, 0.1f, 10000.0f,
                       60.0f, 8.0f, 4.0f, 1.0f, 2.0f, 16.0f, 10.0f, 8.0f};
  assert(Adjust(data, 1.0f, 1.0f) == data);

  const auto edited = Adjust(data, 1.2f, 2.0f);
  assert(std::fabs(edited[kFovIndex] - data[kFovIndex] * 1.2f) < 1e-5f);
  assert(std::fabs(edited[kYawSpringK] - 16.0f) < 1e-5f);
  assert(std::fabs(edited[kHeightSpringK] - 32.0f) < 1e-5f);
  // Damping ratio (d^2 / k) preserved for both yaw and height springs.
  assert(std::fabs(edited[kYawSpringD] * edited[kYawSpringD] / edited[kYawSpringK] -
                   data[kYawSpringD] * data[kYawSpringD] / data[kYawSpringK]) < 1e-5f);
  assert(std::fabs(edited[kHeightSpringD] * edited[kHeightSpringD] / edited[kHeightSpringK] -
                   data[kHeightSpringD] * data[kHeightSpringD] / data[kHeightSpringK]) < 1e-5f);
  // Height/radius/clip/auxiliary entries stay untouched (FH2 applies height and
  // distance offsets solely via Offset on +268/+276).
  for (const auto n : {0u, 1u, 2u, 3u, 4u, 5u, 6u, 7u, 11u, 12u, 14u}) {
    assert(edited[n] == data[n]);
  }

  // Arbitrary per-build data is the baseline, never hard-coded disc defaults.
  auto custom = data;
  custom[kFovIndex] = 53.0f;
  assert(Adjust(custom, 1.0f, 1.0f) == custom);

  Offset position;
  assert(position.Apply(0.9f, 1.0f) == 1.9f);
  assert(position.Apply(1.9f, 1.0f) == 1.9f);  // No accumulating the offset.
  assert(position.Apply(1.9f, 0.0f) == 0.9f);  // Exact restore.
  assert(position.Apply(2.5f, 1.0f) == 3.5f);  // A new car's own override.
  assert(position.Apply(3.5f, 0.0f) == 2.5f);

  std::puts("camera tuning tests passed");
  return 0;
}
