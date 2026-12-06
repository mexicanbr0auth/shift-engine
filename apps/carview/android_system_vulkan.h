#pragma once

#include <dlfcn.h>
#include <volk.h>

namespace carview {

struct AndroidSystemVulkan {
  VkPhysicalDeviceProperties gpu{};
  VkPhysicalDeviceDriverProperties driver{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES};
  VkPhysicalDeviceFeatures features{};
};

// Probe Android's loader with local dispatch, independently of the renderer's
// volk state or any previously selected Adreno driver.
inline AndroidSystemVulkan probe_android_system_vulkan() {
  AndroidSystemVulkan info;
  void* loader = dlopen("libvulkan.so", RTLD_NOW | RTLD_LOCAL);
  if (!loader) return info;
  const auto gipa = reinterpret_cast<PFN_vkGetInstanceProcAddr>(dlsym(loader, "vkGetInstanceProcAddr"));
  const auto create = gipa ? reinterpret_cast<PFN_vkCreateInstance>(gipa(nullptr, "vkCreateInstance")) : nullptr;
  const auto version = gipa ? reinterpret_cast<PFN_vkEnumerateInstanceVersion>(
                                  gipa(nullptr, "vkEnumerateInstanceVersion")) : nullptr;
  VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
  app.apiVersion = VK_API_VERSION_1_0;
  if (version) version(&app.apiVersion);
  VkInstanceCreateInfo request{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
  request.pApplicationInfo = &app;
  VkInstance instance = VK_NULL_HANDLE;
  if (create && create(&request, nullptr, &instance) == VK_SUCCESS) {
    const auto enumerate = reinterpret_cast<PFN_vkEnumeratePhysicalDevices>(gipa(instance, "vkEnumeratePhysicalDevices"));
    const auto properties = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties>(gipa(instance, "vkGetPhysicalDeviceProperties"));
    const auto properties2 = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties2>(gipa(instance, "vkGetPhysicalDeviceProperties2"));
    const auto features = reinterpret_cast<PFN_vkGetPhysicalDeviceFeatures>(gipa(instance, "vkGetPhysicalDeviceFeatures"));
    VkPhysicalDevice gpu = VK_NULL_HANDLE;
    uint32_t count = 1;
    const VkResult result = enumerate(instance, &count, &gpu);
    if ((result == VK_SUCCESS || result == VK_INCOMPLETE) && count) {
      properties(gpu, &info.gpu);
      features(gpu, &info.features);
      if (properties2 && info.gpu.apiVersion >= VK_API_VERSION_1_2) {
        VkPhysicalDeviceProperties2 props{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
        props.pNext = &info.driver;
        properties2(gpu, &props);
      }
    }
    reinterpret_cast<PFN_vkDestroyInstance>(gipa(instance, "vkDestroyInstance"))(instance, nullptr);
  }
  dlclose(loader);
  return info;
}

}  // namespace carview
