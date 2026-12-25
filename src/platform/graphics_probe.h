#pragma once

#include <cstdint>

namespace lavender_shift::platform {

// Highest Vulkan API version of any physical device, as VK_MAKE_VERSION packs it,
// or 0 when there is no loader, no driver, or no device.
uint32_t BestVulkanDeviceApiVersion();

// True when a Direct3D 11 hardware device can be created at feature level 11_0.
// Always false off Windows.
bool HasDirect3D11FeatureLevel11();

}  // namespace lavender_shift::platform
