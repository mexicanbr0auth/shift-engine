// Headless capabilities regression on Android's Vulkan loader. No game data.
#include "vulkan_texture_formats.h"

#include <array>
#include <cstdio>
#include <dlfcn.h>
#include <vector>

int main() {
  void* loader = dlopen("/system/lib64/libvulkan.so", RTLD_NOW | RTLD_LOCAL);
  if (!loader) return 77;
  const auto gipa = reinterpret_cast<PFN_vkGetInstanceProcAddr>(dlsym(loader, "vkGetInstanceProcAddr"));
  if (!gipa) {
    dlclose(loader);
    return 77;
  }
  volkInitializeCustom(gipa);
  VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
  app.apiVersion = VK_API_VERSION_1_3;
  VkInstanceCreateInfo request{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
  request.pApplicationInfo = &app;
  VkInstance instance = VK_NULL_HANDLE;
  if (vkCreateInstance(&request, nullptr, &instance) != VK_SUCCESS) {
    dlclose(loader);
    return 77;
  }
  volkLoadInstanceOnly(instance);
  const auto cleanup = [&](int status) {
    vkDestroyInstance(instance, nullptr);
    dlclose(loader);
    return status;
  };

  uint32_t count = 0;
  if (vkEnumeratePhysicalDevices(instance, &count, nullptr) != VK_SUCCESS || count == 0) return cleanup(77);
  std::vector<VkPhysicalDevice> devices(count);
  if (vkEnumeratePhysicalDevices(instance, &count, devices.data()) != VK_SUCCESS) return cleanup(77);

  for (auto device : devices) {
    VkPhysicalDeviceDriverProperties driver{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES};
    VkPhysicalDeviceProperties2 props{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
    props.pNext = &driver;
    vkGetPhysicalDeviceProperties2(device, &props);
    if (props.properties.vendorID != 0x13b5 || driver.driverID != VK_DRIVER_ID_ARM_PROPRIETARY) continue;
    VkPhysicalDeviceFeatures features{};
    vkGetPhysicalDeviceFeatures(device, &features);
    std::printf("%s vendor=%#x device=%#x driver=%u (%s) BC=%u ETC2=%u ASTC=%u\n",
                props.properties.deviceName, props.properties.vendorID, props.properties.deviceID,
                unsigned(driver.driverID), driver.driverInfo, features.textureCompressionBC,
                features.textureCompressionETC2, features.textureCompressionASTC_LDR);

    bool valid = true;
    const std::array targets{VK_FORMAT_R8_UNORM, VK_FORMAT_R8G8_UNORM, VK_FORMAT_R8G8B8A8_UNORM,
                             VK_FORMAT_R8G8B8A8_SRGB, VK_FORMAT_R16G16B16A16_SFLOAT};
    for (VkFormat format : targets) {
      const bool image = carview::sampled_texture_supported(device, format, 128, 128, 8);
      const bool cube =
          carview::sampled_texture_supported(device, format, 128, 128, 8, VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT, 6);
      const bool oversized = carview::sampled_texture_supported(device, format, UINT32_MAX, 128, 8);
      std::printf("format=%d sampled2D=%d sampledCube=%d oversized=%d\n", int(format), image, cube, oversized);
      valid &= image && cube && !oversized;
    }
    if (!features.textureCompressionBC) {
      for (VkFormat format : {VK_FORMAT_BC1_RGBA_UNORM_BLOCK, VK_FORMAT_BC1_RGBA_SRGB_BLOCK, VK_FORMAT_BC2_UNORM_BLOCK,
                              VK_FORMAT_BC3_UNORM_BLOCK, VK_FORMAT_BC4_UNORM_BLOCK, VK_FORMAT_BC5_UNORM_BLOCK,
                              VK_FORMAT_BC6H_UFLOAT_BLOCK, VK_FORMAT_BC7_UNORM_BLOCK}) {
        const bool supported = carview::sampled_texture_supported(device, format, 128, 128, 8);
        std::printf("format=%d sampled2D=%d\n", int(format), supported);
        valid &= !supported;
      }
    }
    return cleanup(valid ? 0 : 1);
  }
  return cleanup(77);
}
