#pragma once

#include <volk.h>

namespace carview {

inline constexpr VkImageUsageFlags kTextureUploadUsage =
    VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;

inline bool sampled_texture_supported(VkPhysicalDevice physical, VkFormat format, uint32_t width, uint32_t height,
                                      uint32_t levels, VkImageCreateFlags flags = 0, uint32_t layers = 1) {
#ifdef __EMSCRIPTEN__
  // The WebGPU shim handles compressed texture capabilities and transcoding.
  (void)physical; (void)format; (void)width; (void)height; (void)levels; (void)flags; (void)layers;
  return true;
#else
  if (format == VK_FORMAT_UNDEFINED || !width || !height || !levels || !layers) return false;
  VkFormatProperties2 format_props{VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_2};
  vkGetPhysicalDeviceFormatProperties2(physical, format, &format_props);
  constexpr VkFormatFeatureFlags required = VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT |
                                             VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT |
                                             VK_FORMAT_FEATURE_TRANSFER_DST_BIT;

  VkPhysicalDeviceImageFormatInfo2 request{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_FORMAT_INFO_2};
  request.format = format;
  request.type = VK_IMAGE_TYPE_2D;
  request.tiling = VK_IMAGE_TILING_OPTIMAL;
  request.usage = kTextureUploadUsage;
  request.flags = flags;
  VkImageFormatProperties2 props{VK_STRUCTURE_TYPE_IMAGE_FORMAT_PROPERTIES_2};
  if (vkGetPhysicalDeviceImageFormatProperties2(physical, &request, &props) != VK_SUCCESS) return false;
  if ((format_props.formatProperties.optimalTilingFeatures & required) != required) return false;
  const auto& limits = props.imageFormatProperties;
  return width <= limits.maxExtent.width && height <= limits.maxExtent.height && levels <= limits.maxMipLevels &&
         layers <= limits.maxArrayLayers && (limits.sampleCounts & VK_SAMPLE_COUNT_1_BIT) != 0;
#endif
}

inline VkComponentSwizzle vk_swizzle(uint8_t s) {
  switch (s) {
    case 0: return VK_COMPONENT_SWIZZLE_R;
    case 1: return VK_COMPONENT_SWIZZLE_G;
    case 2: return VK_COMPONENT_SWIZZLE_B;
    case 3: return VK_COMPONENT_SWIZZLE_A;
    case 4: return VK_COMPONENT_SWIZZLE_ZERO;
    default: return VK_COMPONENT_SWIZZLE_ONE;
  }
}

}  // namespace carview
