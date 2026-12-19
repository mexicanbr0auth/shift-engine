// Android-only Vulkan 1.1 compatibility for the Vulkan 1.3 renderer.
//
// The normal Android path is untouched: this layer is installed only when the
// selected physical device cannot provide dynamic rendering + synchronization2
// through core Vulkan 1.3 or the KHR extensions.  It translates the small set
// of 1.3 commands used by carview to render passes/framebuffers and the
// pre-synchronization2 barrier/submit commands available in Vulkan 1.1.
#pragma once

#include <volk.h>

#include <cstdint>
#include <vector>

namespace carview::android_vk_compat {

struct Capabilities {
  uint32_t api_version = 0;
  bool dynamic_rendering = false;
  bool synchronization2 = false;
  bool legacy = false;
};

Capabilities evaluate(uint32_t api_version, bool dynamic_rendering, bool synchronization2);

// Installs wrappers in volk's device function table.  Must be called after
// volkLoadDevice() and before creating the VMA allocator or any pipelines.
bool install(VkDevice device, const Capabilities& caps);
bool active();

// Restores volk's table and destroys cached render passes/framebuffers.
// Call while the device is still alive and idle.
void shutdown(VkDevice device);

// Pure translations, exposed for host tests.
VkPipelineStageFlags legacy_stage_flags(VkPipelineStageFlags2 stages);
VkAccessFlags legacy_access_flags(VkAccessFlags2 access);

// Downgrades the shipped SPIR-V 1.6 modules used by the direct renderer to
// SPIR-V 1.3.  The only post-1.3 opcode in that set is
// OpTerminateInvocation, which maps to OpKill.  Returns false for malformed
// input; unsupported capabilities are deliberately left for the driver to
// reject instead of being silently stripped.
bool downgrade_spirv_for_vulkan11(const uint32_t* code, size_t code_size_bytes,
                                  std::vector<uint32_t>& out);

}  // namespace carview::android_vk_compat
