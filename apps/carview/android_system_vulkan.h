#pragma once

#include <dlfcn.h>
#include <volk.h>

#include <string>
#include <vector>

namespace carview {

struct AndroidSystemVulkan {
  VkPhysicalDeviceProperties gpu{};
  VkPhysicalDeviceDriverProperties driver{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES};
  VkPhysicalDeviceFeatures features{};
  bool driver_properties_queried = false;
  bool descriptor_indexing_queried = false;
  bool renderer_vulkan13_compatible = false;
  bool descriptor_indexing = false;
  bool runtime_descriptor_array = false;
  bool sampled_image_array_non_uniform_indexing = false;
  std::vector<std::string> extensions;
  bool bc1_sampled_upload = false;
  bool bc1_srgb_sampled_upload = false;
  bool bc2_sampled_upload = false;
  bool bc2_srgb_sampled_upload = false;
  bool bc3_sampled_upload = false;
  bool bc3_srgb_sampled_upload = false;
  bool bc4_sampled_upload = false;
  bool bc5_sampled_upload = false;
  bool bc6h_sampled_upload = false;
  bool bc7_sampled_upload = false;
  bool bc7_srgb_sampled_upload = false;
  bool etc2_rgba_sampled_upload = false;
  bool etc2_rgba_srgb_sampled_upload = false;
  bool astc_4x4_sampled_upload = false;
  bool astc_4x4_srgb_sampled_upload = false;
  bool rgba8_sampled_upload = false;
  bool rgba8_srgb_sampled_upload = false;
};

// Probe Android's system Vulkan loader with local dispatch, independently of
// the renderer's volk state or any previously selected custom Adreno driver.
inline AndroidSystemVulkan probe_android_system_vulkan() {
  AndroidSystemVulkan info;
  void* loader = dlopen("libvulkan.so", RTLD_NOW | RTLD_LOCAL);
  if (!loader) return info;
  const auto gipa = reinterpret_cast<PFN_vkGetInstanceProcAddr>(dlsym(loader, "vkGetInstanceProcAddr"));
  const auto create = gipa ? reinterpret_cast<PFN_vkCreateInstance>(gipa(nullptr, "vkCreateInstance")) : nullptr;
  const auto version = gipa ? reinterpret_cast<PFN_vkEnumerateInstanceVersion>(
                                  gipa(nullptr, "vkEnumerateInstanceVersion")) : nullptr;
  if (!create) {
    dlclose(loader);
    return info;
  }
  VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
  app.apiVersion = VK_API_VERSION_1_0;
  if (version) version(&app.apiVersion);
  VkInstanceCreateInfo request{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
  request.pApplicationInfo = &app;
  VkInstance instance = VK_NULL_HANDLE;
  if (create(&request, nullptr, &instance) == VK_SUCCESS && instance) {
    const auto enumerate = reinterpret_cast<PFN_vkEnumeratePhysicalDevices>(gipa(instance, "vkEnumeratePhysicalDevices"));
    const auto properties = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties>(gipa(instance, "vkGetPhysicalDeviceProperties"));
    const auto properties2 = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties2>(gipa(instance, "vkGetPhysicalDeviceProperties2"));
    const auto features = reinterpret_cast<PFN_vkGetPhysicalDeviceFeatures>(gipa(instance, "vkGetPhysicalDeviceFeatures"));
    const auto features2 = reinterpret_cast<PFN_vkGetPhysicalDeviceFeatures2>(gipa(instance, "vkGetPhysicalDeviceFeatures2"));
    VkPhysicalDevice gpu = VK_NULL_HANDLE;
    uint32_t count = 1;
    const VkResult result = enumerate ? enumerate(instance, &count, &gpu) : VK_ERROR_INITIALIZATION_FAILED;
    if ((result == VK_SUCCESS || result == VK_INCOMPLETE) && count && gpu && properties) {
      properties(gpu, &info.gpu);
      const auto enumerate_extensions = reinterpret_cast<PFN_vkEnumerateDeviceExtensionProperties>(
          gipa(instance, "vkEnumerateDeviceExtensionProperties"));
      if (enumerate_extensions) {
        uint32_t extension_count = 0;
        if (enumerate_extensions(gpu, nullptr, &extension_count, nullptr) == VK_SUCCESS && extension_count) {
          std::vector<VkExtensionProperties> extensions(extension_count);
          if (enumerate_extensions(gpu, nullptr, &extension_count, extensions.data()) == VK_SUCCESS) {
            info.extensions.reserve(extension_count);
            for (const auto& extension : extensions) info.extensions.emplace_back(extension.extensionName);
          }
        }
      }


      const auto has_extension = [&](const char* name) {
        for (const auto& extension : info.extensions) {
          if (extension == name) return true;
        }
        return false;
      };
      const bool driver_properties_available = info.gpu.apiVersion >= VK_API_VERSION_1_2 ||
                                              has_extension(VK_KHR_DRIVER_PROPERTIES_EXTENSION_NAME);
      if (properties2 && driver_properties_available) {
        VkPhysicalDeviceProperties2 props{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
        props.pNext = &info.driver;
        properties2(gpu, &props);
        info.driver_properties_queried = true;
      }
      if (features2 && info.gpu.apiVersion >= VK_API_VERSION_1_2) {
        VkPhysicalDeviceVulkan12Features v12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
        VkPhysicalDeviceFeatures2 f2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
        f2.pNext = &v12;
        features2(gpu, &f2);
        info.features = f2.features;
        info.descriptor_indexing = v12.descriptorIndexing == VK_TRUE;
        info.runtime_descriptor_array = v12.runtimeDescriptorArray == VK_TRUE;
        info.sampled_image_array_non_uniform_indexing = v12.shaderSampledImageArrayNonUniformIndexing == VK_TRUE;
        info.descriptor_indexing_queried = true;
      } else if (features2 && has_extension(VK_EXT_DESCRIPTOR_INDEXING_EXTENSION_NAME)) {
        VkPhysicalDeviceDescriptorIndexingFeatures indexing{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_INDEXING_FEATURES};
        VkPhysicalDeviceFeatures2 f2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
        f2.pNext = &indexing;
        features2(gpu, &f2);
        info.features = f2.features;
        // VK_EXT_descriptor_indexing exposes the individual capabilities but no aggregate bit.
        info.descriptor_indexing = true;
        info.runtime_descriptor_array = indexing.runtimeDescriptorArray == VK_TRUE;
        info.sampled_image_array_non_uniform_indexing =
            indexing.shaderSampledImageArrayNonUniformIndexing == VK_TRUE;
        info.descriptor_indexing_queried = true;
      } else if (features) {
        features(gpu, &info.features);
      }
      if (features2 && info.gpu.apiVersion >= VK_API_VERSION_1_3) {
        VkPhysicalDeviceVulkan13Features v13{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
        VkPhysicalDeviceFeatures2 f2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
        f2.pNext = &v13;
        features2(gpu, &f2);
        info.renderer_vulkan13_compatible = v13.dynamicRendering == VK_TRUE && v13.synchronization2 == VK_TRUE;
      }


      const auto get_format = reinterpret_cast<PFN_vkGetPhysicalDeviceFormatProperties>(
          gipa(instance, "vkGetPhysicalDeviceFormatProperties"));
      const auto get_image_format = reinterpret_cast<PFN_vkGetPhysicalDeviceImageFormatProperties>(
          gipa(instance, "vkGetPhysicalDeviceImageFormatProperties"));
      auto sampled_upload = [&](VkFormat format) {
        if (!get_format || !get_image_format) return false;
        VkFormatProperties fp{};
        get_format(gpu, format, &fp);
        if ((fp.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT) == 0) return false;
        VkImageFormatProperties ip{};
        return get_image_format(gpu, format, VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_OPTIMAL,
                                VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                                0, &ip) == VK_SUCCESS;
      };
      info.bc1_sampled_upload = info.features.textureCompressionBC && sampled_upload(VK_FORMAT_BC1_RGBA_UNORM_BLOCK);
      info.bc1_srgb_sampled_upload = info.features.textureCompressionBC && sampled_upload(VK_FORMAT_BC1_RGBA_SRGB_BLOCK);
      info.bc2_sampled_upload = info.features.textureCompressionBC && sampled_upload(VK_FORMAT_BC2_UNORM_BLOCK);
      info.bc2_srgb_sampled_upload = info.features.textureCompressionBC && sampled_upload(VK_FORMAT_BC2_SRGB_BLOCK);
      info.bc3_sampled_upload = info.features.textureCompressionBC && sampled_upload(VK_FORMAT_BC3_UNORM_BLOCK);
      info.bc3_srgb_sampled_upload = info.features.textureCompressionBC && sampled_upload(VK_FORMAT_BC3_SRGB_BLOCK);
      info.bc4_sampled_upload = info.features.textureCompressionBC && sampled_upload(VK_FORMAT_BC4_UNORM_BLOCK);
      info.bc5_sampled_upload = info.features.textureCompressionBC && sampled_upload(VK_FORMAT_BC5_UNORM_BLOCK);
      info.bc6h_sampled_upload = info.features.textureCompressionBC && sampled_upload(VK_FORMAT_BC6H_UFLOAT_BLOCK);
      info.bc7_sampled_upload = info.features.textureCompressionBC && sampled_upload(VK_FORMAT_BC7_UNORM_BLOCK);
      info.bc7_srgb_sampled_upload = info.features.textureCompressionBC && sampled_upload(VK_FORMAT_BC7_SRGB_BLOCK);
      info.etc2_rgba_sampled_upload = info.features.textureCompressionETC2 && sampled_upload(VK_FORMAT_ETC2_R8G8B8A8_UNORM_BLOCK);
      info.etc2_rgba_srgb_sampled_upload = info.features.textureCompressionETC2 && sampled_upload(VK_FORMAT_ETC2_R8G8B8A8_SRGB_BLOCK);
      info.astc_4x4_sampled_upload = info.features.textureCompressionASTC_LDR && sampled_upload(VK_FORMAT_ASTC_4x4_UNORM_BLOCK);
      info.astc_4x4_srgb_sampled_upload = info.features.textureCompressionASTC_LDR && sampled_upload(VK_FORMAT_ASTC_4x4_SRGB_BLOCK);
      info.rgba8_sampled_upload = sampled_upload(VK_FORMAT_R8G8B8A8_UNORM);
      info.rgba8_srgb_sampled_upload = sampled_upload(VK_FORMAT_R8G8B8A8_SRGB);
    }
    const auto destroy = reinterpret_cast<PFN_vkDestroyInstance>(gipa(instance, "vkDestroyInstance"));
    if (destroy) destroy(instance, nullptr);
  }
  dlclose(loader);
  return info;
}

}  // namespace carview
