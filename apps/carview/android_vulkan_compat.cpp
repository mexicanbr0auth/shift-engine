#include "android_vulkan_compat.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <map>
#include <mutex>
#include <unordered_map>
#include <utility>
#include <vector>

namespace carview::android_vk_compat {
namespace {

struct Originals {
  PFN_vkGetDeviceProcAddr get_device_proc_addr = nullptr;
  PFN_vkCreateImage create_image = nullptr;
  PFN_vkDestroyImage destroy_image = nullptr;
  PFN_vkCreateImageView create_image_view = nullptr;
  PFN_vkDestroyImageView destroy_image_view = nullptr;
  PFN_vkCreateSwapchainKHR create_swapchain = nullptr;
  PFN_vkDestroySwapchainKHR destroy_swapchain = nullptr;
  PFN_vkGetSwapchainImagesKHR get_swapchain_images = nullptr;
  PFN_vkCreateGraphicsPipelines create_graphics_pipelines = nullptr;
  PFN_vkCreateShaderModule create_shader_module = nullptr;
  PFN_vkCmdBeginRendering cmd_begin_rendering = nullptr;
  PFN_vkCmdEndRendering cmd_end_rendering = nullptr;
  PFN_vkCmdPipelineBarrier2 cmd_pipeline_barrier2 = nullptr;
  PFN_vkCmdWriteTimestamp2 cmd_write_timestamp2 = nullptr;
  PFN_vkQueueSubmit2 queue_submit2 = nullptr;
  PFN_vkCreateRenderPass create_render_pass = nullptr;
  PFN_vkDestroyRenderPass destroy_render_pass = nullptr;
  PFN_vkCreateFramebuffer create_framebuffer = nullptr;
  PFN_vkDestroyFramebuffer destroy_framebuffer = nullptr;
  PFN_vkCmdBeginRenderPass cmd_begin_render_pass = nullptr;
  PFN_vkCmdEndRenderPass cmd_end_render_pass = nullptr;
  PFN_vkCmdPipelineBarrier cmd_pipeline_barrier = nullptr;
  PFN_vkCmdWriteTimestamp cmd_write_timestamp = nullptr;
  PFN_vkQueueSubmit queue_submit = nullptr;
  PFN_vkUpdateDescriptorSets update_descriptor_sets = nullptr;
};

struct ImageInfo {
  VkFormat format = VK_FORMAT_UNDEFINED;
  VkSampleCountFlagBits samples = VK_SAMPLE_COUNT_1_BIT;
  VkExtent3D extent{0, 0, 0};
  uint32_t layers = 1;
  uint32_t mip_levels = 1;
};

struct ViewInfo {
  VkImage image = VK_NULL_HANDLE;
  VkFormat format = VK_FORMAT_UNDEFINED;
  VkSampleCountFlagBits samples = VK_SAMPLE_COUNT_1_BIT;
  uint32_t layers = 1;
  VkExtent2D extent{0, 0};
};

struct SwapchainInfo {
  VkFormat format = VK_FORMAT_UNDEFINED;
  VkExtent2D extent{0, 0};
  uint32_t layers = 1;
};

struct AttachmentKey {
  VkFormat format = VK_FORMAT_UNDEFINED;
  VkSampleCountFlagBits samples = VK_SAMPLE_COUNT_1_BIT;
  VkAttachmentLoadOp load = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
  VkAttachmentStoreOp store = VK_ATTACHMENT_STORE_OP_DONT_CARE;
  VkAttachmentLoadOp stencil_load = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
  VkAttachmentStoreOp stencil_store = VK_ATTACHMENT_STORE_OP_DONT_CARE;
  VkImageLayout initial = VK_IMAGE_LAYOUT_UNDEFINED;
  VkImageLayout final = VK_IMAGE_LAYOUT_UNDEFINED;
  VkImageLayout subpass = VK_IMAGE_LAYOUT_UNDEFINED;
  bool operator<(const AttachmentKey& o) const {
    return std::tie(format, samples, load, store, stencil_load, stencil_store, initial, final,
                    subpass) <
           std::tie(o.format, o.samples, o.load, o.store, o.stencil_load, o.stencil_store,
                    o.initial, o.final, o.subpass);
  }
};

struct RenderPassKey {
  std::vector<AttachmentKey> attachments;
  std::vector<int32_t> color_refs;
  std::vector<int32_t> resolve_refs;
  int32_t depth_ref = -1;
  bool operator<(const RenderPassKey& o) const {
    return std::tie(attachments, color_refs, resolve_refs, depth_ref) <
           std::tie(o.attachments, o.color_refs, o.resolve_refs, o.depth_ref);
  }
};

struct FramebufferKey {
  VkRenderPass render_pass = VK_NULL_HANDLE;
  std::vector<VkImageView> views;
  uint32_t width = 0;
  uint32_t height = 0;
  uint32_t layers = 1;
  bool operator<(const FramebufferKey& o) const {
    return std::tie(render_pass, views, width, height, layers) <
           std::tie(o.render_pass, o.views, o.width, o.height, o.layers);
  }
};

struct State {
  std::mutex mutex;
  bool installed = false;
  VkDevice device = VK_NULL_HANDLE;
  Originals original;
  std::unordered_map<VkImage, ImageInfo> images;
  std::unordered_map<VkImageView, ViewInfo> views;
  std::unordered_map<VkSwapchainKHR, SwapchainInfo> swapchains;
  std::map<RenderPassKey, VkRenderPass> render_passes;
  std::map<FramebufferKey, VkFramebuffer> framebuffers;
  std::unordered_map<VkCommandBuffer, bool> active_render_pass;
};

State& state() {
  static State s;
  return s;
}

bool is_depth_format(VkFormat f) {
  switch (f) {
    case VK_FORMAT_D16_UNORM:
    case VK_FORMAT_X8_D24_UNORM_PACK32:
    case VK_FORMAT_D32_SFLOAT:
    case VK_FORMAT_D16_UNORM_S8_UINT:
    case VK_FORMAT_D24_UNORM_S8_UINT:
    case VK_FORMAT_D32_SFLOAT_S8_UINT:
      return true;
    default:
      return false;
  }
}

VkImageLayout legacy_layout(VkImageLayout layout) {
  switch (layout) {
    case VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL:
    case VK_IMAGE_LAYOUT_STENCIL_ATTACHMENT_OPTIMAL:
      return VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
    case VK_IMAGE_LAYOUT_DEPTH_READ_ONLY_OPTIMAL:
    case VK_IMAGE_LAYOUT_STENCIL_READ_ONLY_OPTIMAL:
      return VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL;
    default:
      return layout;
  }
}

bool has_stencil(VkFormat f) {
  return f == VK_FORMAT_D16_UNORM_S8_UINT || f == VK_FORMAT_D24_UNORM_S8_UINT ||
         f == VK_FORMAT_D32_SFLOAT_S8_UINT || f == VK_FORMAT_S8_UINT;
}

VkRenderPass get_render_pass_locked(State& s, const RenderPassKey& key) {
  auto it = s.render_passes.find(key);
  if (it != s.render_passes.end()) return it->second;
  if (!s.original.create_render_pass) return VK_NULL_HANDLE;

  std::vector<VkAttachmentDescription> attachments;
  attachments.reserve(key.attachments.size());
  for (const auto& a : key.attachments) {
    VkAttachmentDescription d{};
    d.format = a.format;
    d.samples = a.samples;
    d.loadOp = a.load;
    d.storeOp = a.store;
    d.stencilLoadOp = a.stencil_load;
    d.stencilStoreOp = a.stencil_store;
    d.initialLayout = a.initial;
    d.finalLayout = a.final;
    attachments.push_back(d);
  }
  std::vector<VkAttachmentReference> color_refs;
  std::vector<VkAttachmentReference> resolve_refs;
  color_refs.reserve(key.color_refs.size());
  resolve_refs.reserve(key.resolve_refs.size());
  for (int32_t ref : key.color_refs) {
    if (ref < 0)
      color_refs.push_back({VK_ATTACHMENT_UNUSED, VK_IMAGE_LAYOUT_UNDEFINED});
    else
      color_refs.push_back({static_cast<uint32_t>(ref), key.attachments[ref].subpass});
  }
  for (int32_t ref : key.resolve_refs) {
    if (ref < 0)
      resolve_refs.push_back({VK_ATTACHMENT_UNUSED, VK_IMAGE_LAYOUT_UNDEFINED});
    else
      resolve_refs.push_back({static_cast<uint32_t>(ref), key.attachments[ref].subpass});
  }
  VkAttachmentReference depth_ref{};
  VkSubpassDescription subpass{};
  subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
  subpass.colorAttachmentCount = static_cast<uint32_t>(color_refs.size());
  subpass.pColorAttachments = color_refs.empty() ? nullptr : color_refs.data();
  const bool any_resolve = std::any_of(key.resolve_refs.begin(), key.resolve_refs.end(),
                                       [](int32_t r) { return r >= 0; });
  subpass.pResolveAttachments = any_resolve ? resolve_refs.data() : nullptr;
  if (key.depth_ref >= 0) {
    depth_ref = {static_cast<uint32_t>(key.depth_ref), key.attachments[key.depth_ref].subpass};
    subpass.pDepthStencilAttachment = &depth_ref;
  }

  // Dynamic rendering callers perform their own barriers.  Keep these
  // dependencies as narrow as a legacy render pass allows so Mali TBDR does
  // not gain an ALL_COMMANDS serialization point at every pass boundary.
  VkAccessFlags attachment_access = 0;
  for (const auto& a : key.attachments) {
    if (is_depth_format(a.format) || a.format == VK_FORMAT_S8_UINT) {
      attachment_access |= a.subpass == VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL
                               ? VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT
                               : VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    } else {
      attachment_access |= VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
      if (a.load == VK_ATTACHMENT_LOAD_OP_LOAD)
        attachment_access |= VK_ACCESS_COLOR_ATTACHMENT_READ_BIT;
    }
  }
  VkSubpassDependency deps[2]{};
  deps[0].srcSubpass = VK_SUBPASS_EXTERNAL;
  deps[0].dstSubpass = 0;
  deps[0].srcStageMask = VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT;
  deps[0].dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT |
                         VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT;
  deps[0].srcAccessMask = 0;
  deps[0].dstAccessMask = attachment_access;
  deps[1].srcSubpass = 0;
  deps[1].dstSubpass = VK_SUBPASS_EXTERNAL;
  deps[1].srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT |
                         VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
  deps[1].dstStageMask = VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT;
  deps[1].srcAccessMask = attachment_access;
  deps[1].dstAccessMask = 0;

  VkRenderPassCreateInfo info{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
  info.attachmentCount = static_cast<uint32_t>(attachments.size());
  info.pAttachments = attachments.empty() ? nullptr : attachments.data();
  info.subpassCount = 1;
  info.pSubpasses = &subpass;
  info.dependencyCount = 2;
  info.pDependencies = deps;
  VkRenderPass rp = VK_NULL_HANDLE;
  if (s.original.create_render_pass(s.device, &info, nullptr, &rp) != VK_SUCCESS)
    return VK_NULL_HANDLE;
  s.render_passes.emplace(key, rp);
  return rp;
}

VkFramebuffer get_framebuffer_locked(State& s, VkRenderPass rp,
                                     const std::vector<VkImageView>& views, uint32_t width,
                                     uint32_t height, uint32_t layers) {
  FramebufferKey key{rp, views, width, height, layers};
  auto it = s.framebuffers.find(key);
  if (it != s.framebuffers.end()) return it->second;
  if (!s.original.create_framebuffer) return VK_NULL_HANDLE;
  VkFramebufferCreateInfo info{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
  info.renderPass = rp;
  info.attachmentCount = static_cast<uint32_t>(views.size());
  info.pAttachments = views.empty() ? nullptr : views.data();
  info.width = width;
  info.height = height;
  info.layers = layers;
  VkFramebuffer fb = VK_NULL_HANDLE;
  if (s.original.create_framebuffer(s.device, &info, nullptr, &fb) != VK_SUCCESS)
    return VK_NULL_HANDLE;
  // Framebuffers are cached by view handles and invalidated when a view is
  // destroyed, so a recycled handle cannot reuse a stale framebuffer.
  s.framebuffers.emplace(std::move(key), fb);
  return fb;
}

AttachmentKey attachment_key(State& s, const VkRenderingAttachmentInfo& a, bool depth) {
  AttachmentKey key;
  auto it = s.views.find(a.imageView);
  key.format = it == s.views.end() ? VK_FORMAT_UNDEFINED : it->second.format;
  key.samples = it == s.views.end() ? VK_SAMPLE_COUNT_1_BIT : it->second.samples;
  // VK_ATTACHMENT_LOAD_OP_NONE / STORE_OP_NONE are not legacy render-pass
  // ops.  Preserve contents with LOAD/STORE; this is the depth read-only
  // particle pass and must not become DONT_CARE.
  key.load = a.loadOp == VK_ATTACHMENT_LOAD_OP_NONE ? VK_ATTACHMENT_LOAD_OP_LOAD : a.loadOp;
  key.store = a.storeOp == VK_ATTACHMENT_STORE_OP_NONE ? VK_ATTACHMENT_STORE_OP_STORE : a.storeOp;
  key.stencil_load = has_stencil(key.format) ? key.load : VK_ATTACHMENT_LOAD_OP_DONT_CARE;
  key.stencil_store = has_stencil(key.format) ? key.store : VK_ATTACHMENT_STORE_OP_DONT_CARE;
  key.initial = legacy_layout(a.imageLayout);
  key.final = legacy_layout(a.imageLayout);
  key.subpass = key.initial;
  (void)depth;
  return key;
}

VKAPI_ATTR VkResult VKAPI_CALL create_image(VkDevice device, const VkImageCreateInfo* info,
                                            const VkAllocationCallbacks* alloc, VkImage* image) {
  State& s = state();
  VkResult r = s.original.create_image(device, info, alloc, image);
  if (r == VK_SUCCESS && info && image && *image) {
    std::lock_guard<std::mutex> lock(s.mutex);
    s.images[*image] = {info->format, info->samples, info->extent, info->arrayLayers, info->mipLevels};
  }
  return r;
}

VKAPI_ATTR void VKAPI_CALL destroy_image(VkDevice device, VkImage image,
                                         const VkAllocationCallbacks* alloc) {
  State& s = state();
  {
    std::lock_guard<std::mutex> lock(s.mutex);
    s.images.erase(image);
  }
  s.original.destroy_image(device, image, alloc);
}

VKAPI_ATTR VkResult VKAPI_CALL create_image_view(VkDevice device,
                                                 const VkImageViewCreateInfo* info,
                                                 const VkAllocationCallbacks* alloc,
                                                 VkImageView* view) {
  State& s = state();
  VkResult r = s.original.create_image_view(device, info, alloc, view);
  if (r == VK_SUCCESS && info && view && *view) {
    std::lock_guard<std::mutex> lock(s.mutex);
    ViewInfo vi;
    vi.image = info->image;
    vi.format = info->format;
    vi.layers = info->subresourceRange.layerCount == VK_REMAINING_ARRAY_LAYERS
                    ? 1
                    : std::max(1u, info->subresourceRange.layerCount);
    auto it = s.images.find(info->image);
    if (it != s.images.end()) {
      vi.samples = it->second.samples;
      if (vi.format == VK_FORMAT_UNDEFINED) vi.format = it->second.format;
      if (info->subresourceRange.layerCount == VK_REMAINING_ARRAY_LAYERS) {
        const uint32_t base = info->subresourceRange.baseArrayLayer;
        vi.layers = it->second.layers > base ? it->second.layers - base : 1;
      }
      const uint32_t mip = info->subresourceRange.baseMipLevel;
      vi.extent = {std::max(1u, it->second.extent.width >> mip),
                   std::max(1u, it->second.extent.height >> mip)};
    }
    s.views[*view] = vi;
  }
  return r;
}

VKAPI_ATTR void VKAPI_CALL destroy_image_view(VkDevice device, VkImageView view,
                                              const VkAllocationCallbacks* alloc) {
  State& s = state();
  {
    std::lock_guard<std::mutex> lock(s.mutex);
    s.views.erase(view);
    for (auto it = s.framebuffers.begin(); it != s.framebuffers.end();) {
      if (std::find(it->first.views.begin(), it->first.views.end(), view) != it->first.views.end()) {
        if (it->second) s.original.destroy_framebuffer(device, it->second, nullptr);
        it = s.framebuffers.erase(it);
      } else {
        ++it;
      }
    }
  }
  s.original.destroy_image_view(device, view, alloc);
}

VKAPI_ATTR VkResult VKAPI_CALL create_swapchain(VkDevice device,
                                                const VkSwapchainCreateInfoKHR* info,
                                                const VkAllocationCallbacks* alloc,
                                                VkSwapchainKHR* swapchain) {
  State& s = state();
  VkResult r = s.original.create_swapchain(device, info, alloc, swapchain);
  if (r == VK_SUCCESS && info && swapchain && *swapchain) {
    std::lock_guard<std::mutex> lock(s.mutex);
    s.swapchains[*swapchain] = {info->imageFormat, info->imageExtent,
                                std::max(1u, info->imageArrayLayers)};
  }
  return r;
}

VKAPI_ATTR void VKAPI_CALL destroy_swapchain(VkDevice device, VkSwapchainKHR swapchain,
                                             const VkAllocationCallbacks* alloc) {
  State& s = state();
  {
    std::lock_guard<std::mutex> lock(s.mutex);
    s.swapchains.erase(swapchain);
  }
  s.original.destroy_swapchain(device, swapchain, alloc);
}

VKAPI_ATTR VkResult VKAPI_CALL get_swapchain_images(VkDevice device, VkSwapchainKHR swapchain,
                                                    uint32_t* count, VkImage* images) {
  State& s = state();
  VkResult r = s.original.get_swapchain_images(device, swapchain, count, images);
  if ((r == VK_SUCCESS || r == VK_INCOMPLETE) && count && images) {
    std::lock_guard<std::mutex> lock(s.mutex);
    auto it = s.swapchains.find(swapchain);
    if (it != s.swapchains.end()) {
      for (uint32_t i = 0; i < *count; ++i) {
        s.images[images[i]] = {it->second.format,
                               VK_SAMPLE_COUNT_1_BIT,
                               {it->second.extent.width, it->second.extent.height, 1},
                               it->second.layers, 1};
      }
    }
  }
  return r;
}

VKAPI_ATTR VkResult VKAPI_CALL create_shader_module(VkDevice device,
                                                    const VkShaderModuleCreateInfo* info,
                                                    const VkAllocationCallbacks* alloc,
                                                    VkShaderModule* module) {
  State& s = state();
  if (!info || !info->pCode || info->codeSize == 0)
    return s.original.create_shader_module(device, info, alloc, module);
  std::vector<uint32_t> downgraded;
  if (!downgrade_spirv_for_vulkan11(info->pCode, info->codeSize, downgraded))
    return s.original.create_shader_module(device, info, alloc, module);
  VkShaderModuleCreateInfo copy = *info;
  copy.codeSize = downgraded.size() * sizeof(uint32_t);
  copy.pCode = downgraded.data();
  return s.original.create_shader_module(device, &copy, alloc, module);
}

VKAPI_ATTR VkResult VKAPI_CALL create_graphics_pipelines(
    VkDevice device, VkPipelineCache cache, uint32_t count,
    const VkGraphicsPipelineCreateInfo* infos, const VkAllocationCallbacks* alloc,
    VkPipeline* pipelines) {
  State& s = state();
  std::vector<VkGraphicsPipelineCreateInfo> copies(infos, infos + count);
  {
    std::lock_guard<std::mutex> lock(s.mutex);
    for (auto& copy : copies) {
      const VkPipelineRenderingCreateInfo* rendering = nullptr;
      const void* node = copy.pNext;
      bool first_node = true;
      while (node) {
        const auto* base = static_cast<const VkBaseInStructure*>(node);
        if (base->sType == VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO) {
          if (!first_node) {
            // Removing a later node would require mutating the caller's
            // pNext chain.  carview always puts rendering first; fail
            // closed instead of corrupting caller-owned structs.
            std::fprintf(stderr, "[android-vk11] pipeline rendering info is not first pNext\n");
            return VK_ERROR_FEATURE_NOT_PRESENT;
          }
          rendering = reinterpret_cast<const VkPipelineRenderingCreateInfo*>(base);
          copy.pNext = base->pNext;
          break;
        }
        node = base->pNext;
        first_node = false;
      }
      if (!rendering) continue;
      RenderPassKey key;
      for (uint32_t i = 0; i < rendering->colorAttachmentCount; ++i) {
        AttachmentKey a;
        a.format = rendering->pColorAttachmentFormats[i];
        a.samples = copy.pMultisampleState ? copy.pMultisampleState->rasterizationSamples
                                           : VK_SAMPLE_COUNT_1_BIT;
        a.initial = a.final = a.subpass = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        key.color_refs.push_back(static_cast<int32_t>(key.attachments.size()));
        key.resolve_refs.push_back(-1);
        key.attachments.push_back(a);
      }
      if (rendering->depthAttachmentFormat != VK_FORMAT_UNDEFINED ||
          rendering->stencilAttachmentFormat != VK_FORMAT_UNDEFINED) {
        AttachmentKey a;
        a.format = rendering->depthAttachmentFormat != VK_FORMAT_UNDEFINED
                       ? rendering->depthAttachmentFormat
                       : rendering->stencilAttachmentFormat;
        a.samples = copy.pMultisampleState ? copy.pMultisampleState->rasterizationSamples
                                           : VK_SAMPLE_COUNT_1_BIT;
        a.initial = a.final = a.subpass = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
        key.depth_ref = static_cast<int32_t>(key.attachments.size());
        key.attachments.push_back(a);
      }
      copy.renderPass = get_render_pass_locked(s, key);
      copy.subpass = 0;
      if (!copy.renderPass) return VK_ERROR_INITIALIZATION_FAILED;
    }
  }
  return s.original.create_graphics_pipelines(device, cache, count, copies.data(), alloc,
                                              pipelines);
}

VKAPI_ATTR void VKAPI_CALL cmd_begin_rendering(VkCommandBuffer cmd,
                                               const VkRenderingInfo* info) {
  State& s = state();
  if (!info) return;
  if (info->pNext || info->flags != 0 || info->viewMask != 0 || info->layerCount > 1 ||
      (info->pStencilAttachment && info->pStencilAttachment->imageView)) {
    std::fprintf(stderr,
                 "[android-vk11] unsupported dynamic rendering request "
                 "(pNext/flags/viewMask/layers/stencil)\n");
    return;
  }
  RenderPassKey key;
  std::vector<VkImageView> views;
  std::vector<VkClearValue> clears;
  {
    std::lock_guard<std::mutex> lock(s.mutex);
    for (uint32_t i = 0; i < info->colorAttachmentCount; ++i) {
      const auto& a = info->pColorAttachments[i];
      if (!a.imageView) {
        key.color_refs.push_back(-1);
        key.resolve_refs.push_back(-1);
        continue;
      }
      if (s.views.find(a.imageView) == s.views.end()) {
        std::fprintf(stderr, "[android-vk11] unknown color attachment view\n");
        return;
      }
      key.color_refs.push_back(static_cast<int32_t>(key.attachments.size()));
      key.attachments.push_back(attachment_key(s, a, false));
      views.push_back(a.imageView);
      clears.push_back(a.clearValue);
      if (a.resolveMode != VK_RESOLVE_MODE_NONE && a.resolveImageView) {
        // MSAA is disabled on the legacy path because a pipeline created
        // from VkPipelineRenderingCreateInfo cannot know whether the real
        // pass will contain a resolve attachment.  Never create an
        // incompatible resolve render pass silently.
        std::fprintf(stderr, "[android-vk11] color resolve ignored; MSAA must stay off\n");
        key.attachments.back().store = VK_ATTACHMENT_STORE_OP_STORE;
      }
      key.resolve_refs.push_back(-1);
    }
    // Legacy render passes cannot express a separate stencil attachment.
    // carview uses combined depth formats; if a separate stencil view ever
    // appears, prefer depth and let validation/device testing expose it
    // rather than silently creating an invalid framebuffer.
    const VkRenderingAttachmentInfo* depth = info->pDepthAttachment;
    if (depth && depth->imageView && s.views.find(depth->imageView) == s.views.end()) {
      std::fprintf(stderr, "[android-vk11] unknown depth attachment view\n");
      return;
    }
    if (depth && depth->imageView) {
      key.depth_ref = static_cast<int32_t>(key.attachments.size());
      key.attachments.push_back(attachment_key(s, *depth, true));
      views.push_back(depth->imageView);
      clears.push_back(depth->clearValue);
      if (depth->resolveMode != VK_RESOLVE_MODE_NONE && depth->resolveImageView)
        std::fprintf(stderr, "[android-vk11] depth resolve ignored; MSAA must stay off\n");
    }
    VkRenderPass rp = get_render_pass_locked(s, key);
    const uint32_t fb_width = static_cast<uint32_t>(std::max(0, info->renderArea.offset.x)) +
                              info->renderArea.extent.width;
    const uint32_t fb_height = static_cast<uint32_t>(std::max(0, info->renderArea.offset.y)) +
                               info->renderArea.extent.height;
    VkFramebuffer fb = get_framebuffer_locked(s, rp, views, fb_width, fb_height,
                                              std::max(1u, info->layerCount));
    if (!rp || !fb) {
      std::fprintf(stderr, "[android-vk11] failed to create legacy render pass/framebuffer\n");
      return;
    }
    VkRenderPassBeginInfo begin{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    begin.renderPass = rp;
    begin.framebuffer = fb;
    begin.renderArea = info->renderArea;
    begin.clearValueCount = static_cast<uint32_t>(clears.size());
    begin.pClearValues = clears.empty() ? nullptr : clears.data();
    s.original.cmd_begin_render_pass(cmd, &begin, VK_SUBPASS_CONTENTS_INLINE);
    s.active_render_pass[cmd] = true;
  }
}

VKAPI_ATTR void VKAPI_CALL cmd_end_rendering(VkCommandBuffer cmd) {
  State& s = state();
  std::lock_guard<std::mutex> lock(s.mutex);
  auto it = s.active_render_pass.find(cmd);
  if (it != s.active_render_pass.end() && it->second) {
    s.original.cmd_end_render_pass(cmd);
    it->second = false;
  }
}

VKAPI_ATTR void VKAPI_CALL cmd_pipeline_barrier2(VkCommandBuffer cmd,
                                                 const VkDependencyInfo* info) {
  State& s = state();
  if (!info) return;
  VkPipelineStageFlags src_stage = 0;
  VkPipelineStageFlags dst_stage = 0;
  std::vector<VkMemoryBarrier> memory;
  std::vector<VkBufferMemoryBarrier> buffers;
  std::vector<VkImageMemoryBarrier> images;
  memory.reserve(info->memoryBarrierCount);
  buffers.reserve(info->bufferMemoryBarrierCount);
  images.reserve(info->imageMemoryBarrierCount);
  for (uint32_t i = 0; i < info->memoryBarrierCount; ++i) {
    const auto& b = info->pMemoryBarriers[i];
    src_stage |= legacy_stage_flags(b.srcStageMask);
    dst_stage |= legacy_stage_flags(b.dstStageMask);
    memory.push_back({VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr,
                      legacy_access_flags(b.srcAccessMask),
                      legacy_access_flags(b.dstAccessMask)});
  }
  for (uint32_t i = 0; i < info->bufferMemoryBarrierCount; ++i) {
    const auto& b = info->pBufferMemoryBarriers[i];
    src_stage |= legacy_stage_flags(b.srcStageMask);
    dst_stage |= legacy_stage_flags(b.dstStageMask);
    VkBufferMemoryBarrier out{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER};
    out.srcAccessMask = legacy_access_flags(b.srcAccessMask);
    out.dstAccessMask = legacy_access_flags(b.dstAccessMask);
    out.srcQueueFamilyIndex = b.srcQueueFamilyIndex;
    out.dstQueueFamilyIndex = b.dstQueueFamilyIndex;
    out.buffer = b.buffer;
    out.offset = b.offset;
    out.size = b.size;
    buffers.push_back(out);
  }
  for (uint32_t i = 0; i < info->imageMemoryBarrierCount; ++i) {
    const auto& b = info->pImageMemoryBarriers[i];
    src_stage |= legacy_stage_flags(b.srcStageMask);
    dst_stage |= legacy_stage_flags(b.dstStageMask);
    VkImageMemoryBarrier out{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    out.srcAccessMask = legacy_access_flags(b.srcAccessMask);
    out.dstAccessMask = legacy_access_flags(b.dstAccessMask);
    out.oldLayout = legacy_layout(b.oldLayout);
    out.newLayout = legacy_layout(b.newLayout);
    out.srcQueueFamilyIndex = b.srcQueueFamilyIndex;
    out.dstQueueFamilyIndex = b.dstQueueFamilyIndex;
    out.image = b.image;
    out.subresourceRange = b.subresourceRange;
    images.push_back(out);
  }
  if (src_stage == 0) src_stage = VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT;
  if (dst_stage == 0) dst_stage = VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT;
  s.original.cmd_pipeline_barrier(
      cmd, src_stage, dst_stage, info->dependencyFlags,
      static_cast<uint32_t>(memory.size()), memory.empty() ? nullptr : memory.data(),
      static_cast<uint32_t>(buffers.size()), buffers.empty() ? nullptr : buffers.data(),
      static_cast<uint32_t>(images.size()), images.empty() ? nullptr : images.data());
}

VKAPI_ATTR void VKAPI_CALL cmd_write_timestamp2(VkCommandBuffer cmd,
                                                VkPipelineStageFlags2 stage,
                                                VkQueryPool pool, uint32_t query) {
  State& s = state();
  VkPipelineStageFlags legacy = legacy_stage_flags(stage);
  // vkCmdWriteTimestamp takes one stage.  Preserve the earliest useful stage
  // when a synchronization2 mask contains several.
  constexpr VkPipelineStageFlagBits order[] = {
      VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT,
      VK_PIPELINE_STAGE_VERTEX_INPUT_BIT, VK_PIPELINE_STAGE_VERTEX_SHADER_BIT,
      VK_PIPELINE_STAGE_TESSELLATION_CONTROL_SHADER_BIT,
      VK_PIPELINE_STAGE_TESSELLATION_EVALUATION_SHADER_BIT,
      VK_PIPELINE_STAGE_GEOMETRY_SHADER_BIT,
      VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT,
      VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
      VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT,
      VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
      VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
      VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, VK_PIPELINE_STAGE_HOST_BIT,
      VK_PIPELINE_STAGE_ALL_GRAPHICS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT};
  for (auto bit : order) {
    if (legacy & bit) {
      s.original.cmd_write_timestamp(cmd, bit, pool, query);
      return;
    }
  }
  s.original.cmd_write_timestamp(cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, pool, query);
}

VKAPI_ATTR VkResult VKAPI_CALL queue_submit2(VkQueue queue, uint32_t count,
                                             const VkSubmitInfo2* infos, VkFence fence) {
  State& s = state();
  struct Owned {
    std::vector<VkSemaphore> wait_semaphores;
    std::vector<VkPipelineStageFlags> wait_stages;
    std::vector<VkCommandBuffer> commands;
    std::vector<VkSemaphore> signal_semaphores;
  };
  std::vector<Owned> owned(count);
  std::vector<VkSubmitInfo> submits(count);
  for (uint32_t i = 0; i < count; ++i) {
    const auto& in = infos[i];
    auto& o = owned[i];
    for (uint32_t j = 0; j < in.waitSemaphoreInfoCount; ++j) {
      if (in.pWaitSemaphoreInfos[j].value != 0) return VK_ERROR_FEATURE_NOT_PRESENT;
      o.wait_semaphores.push_back(in.pWaitSemaphoreInfos[j].semaphore);
      VkPipelineStageFlags stage = legacy_stage_flags(in.pWaitSemaphoreInfos[j].stageMask);
      o.wait_stages.push_back(stage ? stage : VkPipelineStageFlags(VK_PIPELINE_STAGE_ALL_COMMANDS_BIT));
    }
    for (uint32_t j = 0; j < in.commandBufferInfoCount; ++j)
      o.commands.push_back(in.pCommandBufferInfos[j].commandBuffer);
    for (uint32_t j = 0; j < in.signalSemaphoreInfoCount; ++j) {
      if (in.pSignalSemaphoreInfos[j].value != 0) return VK_ERROR_FEATURE_NOT_PRESENT;
      o.signal_semaphores.push_back(in.pSignalSemaphoreInfos[j].semaphore);
    }
    VkSubmitInfo out{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    out.waitSemaphoreCount = static_cast<uint32_t>(o.wait_semaphores.size());
    out.pWaitSemaphores = o.wait_semaphores.empty() ? nullptr : o.wait_semaphores.data();
    out.pWaitDstStageMask = o.wait_stages.empty() ? nullptr : o.wait_stages.data();
    out.commandBufferCount = static_cast<uint32_t>(o.commands.size());
    out.pCommandBuffers = o.commands.empty() ? nullptr : o.commands.data();
    out.signalSemaphoreCount = static_cast<uint32_t>(o.signal_semaphores.size());
    out.pSignalSemaphores = o.signal_semaphores.empty() ? nullptr : o.signal_semaphores.data();
    submits[i] = out;
  }
  return s.original.queue_submit(queue, count, submits.data(), fence);
}

VKAPI_ATTR void VKAPI_CALL update_descriptor_sets(VkDevice device, uint32_t write_count,
                                                  const VkWriteDescriptorSet* writes,
                                                  uint32_t copy_count,
                                                  const VkCopyDescriptorSet* copies) {
  State& s = state();
  std::vector<VkWriteDescriptorSet> write_copies;
  std::vector<std::vector<VkDescriptorImageInfo>> image_copies(write_count);
  write_copies.reserve(write_count);
  for (uint32_t i = 0; i < write_count; ++i) {
    VkWriteDescriptorSet copy = writes[i];
    if (copy.pImageInfo && copy.descriptorCount) {
      image_copies[i].assign(copy.pImageInfo, copy.pImageInfo + copy.descriptorCount);
      for (auto& image : image_copies[i]) image.imageLayout = legacy_layout(image.imageLayout);
      copy.pImageInfo = image_copies[i].data();
    }
    write_copies.push_back(copy);
  }
  s.original.update_descriptor_sets(device, write_count,
                                    write_copies.empty() ? nullptr : write_copies.data(),
                                    copy_count, copies);
}

VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL get_device_proc_addr(VkDevice device,
                                                              const char* name) {
  State& s = state();
  if (!name) return nullptr;
  // VMA resolves functions through vkGetDeviceProcAddr.  Return wrappers for
  // image creation so attachment samples/formats are tracked even though VMA
  // does not call volk's globals directly.
  if (std::strcmp(name, "vkCreateImage") == 0)
    return reinterpret_cast<PFN_vkVoidFunction>(&create_image);
  if (std::strcmp(name, "vkDestroyImage") == 0)
    return reinterpret_cast<PFN_vkVoidFunction>(&destroy_image);
  if (std::strcmp(name, "vkCreateImageView") == 0)
    return reinterpret_cast<PFN_vkVoidFunction>(&create_image_view);
  if (std::strcmp(name, "vkDestroyImageView") == 0)
    return reinterpret_cast<PFN_vkVoidFunction>(&destroy_image_view);
  if (std::strcmp(name, "vkCmdBeginRendering") == 0 ||
      std::strcmp(name, "vkCmdBeginRenderingKHR") == 0)
    return reinterpret_cast<PFN_vkVoidFunction>(&cmd_begin_rendering);
  if (std::strcmp(name, "vkCmdEndRendering") == 0 ||
      std::strcmp(name, "vkCmdEndRenderingKHR") == 0)
    return reinterpret_cast<PFN_vkVoidFunction>(&cmd_end_rendering);
  if (std::strcmp(name, "vkCmdPipelineBarrier2") == 0 ||
      std::strcmp(name, "vkCmdPipelineBarrier2KHR") == 0)
    return reinterpret_cast<PFN_vkVoidFunction>(&cmd_pipeline_barrier2);
  if (std::strcmp(name, "vkQueueSubmit2") == 0 ||
      std::strcmp(name, "vkQueueSubmit2KHR") == 0)
    return reinterpret_cast<PFN_vkVoidFunction>(&queue_submit2);
  if (std::strcmp(name, "vkCreateGraphicsPipelines") == 0)
    return reinterpret_cast<PFN_vkVoidFunction>(&create_graphics_pipelines);
  if (std::strcmp(name, "vkCreateShaderModule") == 0)
    return reinterpret_cast<PFN_vkVoidFunction>(&create_shader_module);
  if (std::strcmp(name, "vkCmdWriteTimestamp2") == 0 ||
      std::strcmp(name, "vkCmdWriteTimestamp2KHR") == 0)
    return reinterpret_cast<PFN_vkVoidFunction>(&cmd_write_timestamp2);
  if (std::strcmp(name, "vkCreateSwapchainKHR") == 0)
    return reinterpret_cast<PFN_vkVoidFunction>(&create_swapchain);
  if (std::strcmp(name, "vkDestroySwapchainKHR") == 0)
    return reinterpret_cast<PFN_vkVoidFunction>(&destroy_swapchain);
  if (std::strcmp(name, "vkGetSwapchainImagesKHR") == 0)
    return reinterpret_cast<PFN_vkVoidFunction>(&get_swapchain_images);
  if (std::strcmp(name, "vkUpdateDescriptorSets") == 0)
    return reinterpret_cast<PFN_vkVoidFunction>(&update_descriptor_sets);
  return s.original.get_device_proc_addr(device, name);
}

}  // namespace

Capabilities evaluate(uint32_t api_version, bool dynamic_rendering, bool synchronization2) {
  Capabilities caps;
  caps.api_version = api_version;
  caps.dynamic_rendering = dynamic_rendering;
  caps.synchronization2 = synchronization2;
  caps.legacy = api_version >= VK_API_VERSION_1_1 &&
                !(dynamic_rendering && synchronization2);
  return caps;
}

bool install(VkDevice device, const Capabilities& caps) {
  State& s = state();
  std::lock_guard<std::mutex> lock(s.mutex);
  if (s.installed) return s.device == device;
  if (!caps.legacy || !device) return false;
  s.device = device;
  s.original.get_device_proc_addr = vkGetDeviceProcAddr;
  s.original.create_image = vkCreateImage;
  s.original.destroy_image = vkDestroyImage;
  s.original.create_image_view = vkCreateImageView;
  s.original.destroy_image_view = vkDestroyImageView;
  s.original.create_swapchain = vkCreateSwapchainKHR;
  s.original.destroy_swapchain = vkDestroySwapchainKHR;
  s.original.get_swapchain_images = vkGetSwapchainImagesKHR;
  s.original.create_graphics_pipelines = vkCreateGraphicsPipelines;
  s.original.create_shader_module = vkCreateShaderModule;
  s.original.cmd_begin_rendering = vkCmdBeginRendering;
  s.original.cmd_end_rendering = vkCmdEndRendering;
  s.original.cmd_pipeline_barrier2 = vkCmdPipelineBarrier2;
  s.original.cmd_write_timestamp2 = vkCmdWriteTimestamp2;
  s.original.queue_submit2 = vkQueueSubmit2;
  s.original.create_render_pass = vkCreateRenderPass;
  s.original.destroy_render_pass = vkDestroyRenderPass;
  s.original.create_framebuffer = vkCreateFramebuffer;
  s.original.destroy_framebuffer = vkDestroyFramebuffer;
  s.original.cmd_begin_render_pass = vkCmdBeginRenderPass;
  s.original.cmd_end_render_pass = vkCmdEndRenderPass;
  s.original.cmd_pipeline_barrier = vkCmdPipelineBarrier;
  s.original.cmd_write_timestamp = vkCmdWriteTimestamp;
  s.original.queue_submit = vkQueueSubmit;
  s.original.update_descriptor_sets = vkUpdateDescriptorSets;
  if (!s.original.create_image || !s.original.create_image_view ||
      !s.original.create_graphics_pipelines || !s.original.create_shader_module ||
      !s.original.create_render_pass || !s.original.create_framebuffer ||
      !s.original.cmd_begin_render_pass || !s.original.cmd_end_render_pass ||
      !s.original.cmd_pipeline_barrier || !s.original.queue_submit) {
    std::fprintf(stderr, "[android-vk11] missing core Vulkan 1.1 entry points\n");
    return false;
  }

  vkGetDeviceProcAddr = &get_device_proc_addr;
  vkCreateImage = &create_image;
  vkDestroyImage = &destroy_image;
  vkCreateImageView = &create_image_view;
  vkDestroyImageView = &destroy_image_view;
  if (s.original.create_swapchain) vkCreateSwapchainKHR = &create_swapchain;
  if (s.original.destroy_swapchain) vkDestroySwapchainKHR = &destroy_swapchain;
  if (s.original.get_swapchain_images) vkGetSwapchainImagesKHR = &get_swapchain_images;
  vkCreateGraphicsPipelines = &create_graphics_pipelines;
  vkCreateShaderModule = &create_shader_module;
  vkCmdBeginRendering = &cmd_begin_rendering;
  vkCmdEndRendering = &cmd_end_rendering;
  vkCmdPipelineBarrier2 = &cmd_pipeline_barrier2;
  vkCmdWriteTimestamp2 = &cmd_write_timestamp2;
  vkQueueSubmit2 = &queue_submit2;
  vkUpdateDescriptorSets = &update_descriptor_sets;
  s.installed = true;
  std::fprintf(stderr, "[android-vk11] legacy render-pass/sync translation installed\n");
  return true;
}

bool active() {
  State& s = state();
  std::lock_guard<std::mutex> lock(s.mutex);
  return s.installed;
}

void shutdown(VkDevice device) {
  State& s = state();
  std::lock_guard<std::mutex> lock(s.mutex);
  if (!s.installed || s.device != device) return;
  for (auto& [key, fb] : s.framebuffers)
    if (fb) s.original.destroy_framebuffer(device, fb, nullptr);
  for (auto& [key, rp] : s.render_passes)
    if (rp) s.original.destroy_render_pass(device, rp, nullptr);
  s.framebuffers.clear();
  s.render_passes.clear();
  s.images.clear();
  s.views.clear();
  s.swapchains.clear();
  s.active_render_pass.clear();

  vkGetDeviceProcAddr = s.original.get_device_proc_addr;
  vkCreateImage = s.original.create_image;
  vkDestroyImage = s.original.destroy_image;
  vkCreateImageView = s.original.create_image_view;
  vkDestroyImageView = s.original.destroy_image_view;
  vkCreateSwapchainKHR = s.original.create_swapchain;
  vkDestroySwapchainKHR = s.original.destroy_swapchain;
  vkGetSwapchainImagesKHR = s.original.get_swapchain_images;
  vkCreateGraphicsPipelines = s.original.create_graphics_pipelines;
  vkCreateShaderModule = s.original.create_shader_module;
  vkCmdBeginRendering = s.original.cmd_begin_rendering;
  vkCmdEndRendering = s.original.cmd_end_rendering;
  vkCmdPipelineBarrier2 = s.original.cmd_pipeline_barrier2;
  vkCmdWriteTimestamp2 = s.original.cmd_write_timestamp2;
  vkQueueSubmit2 = s.original.queue_submit2;
  vkUpdateDescriptorSets = s.original.update_descriptor_sets;
  s.installed = false;
  s.device = VK_NULL_HANDLE;
}

VkPipelineStageFlags legacy_stage_flags(VkPipelineStageFlags2 stages) {
  VkPipelineStageFlags out = 0;
  auto map = [&](VkPipelineStageFlags2 bit, VkPipelineStageFlags legacy) {
    if (stages & bit) out |= legacy;
  };
  map(VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT);
  map(VK_PIPELINE_STAGE_2_DRAW_INDIRECT_BIT, VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT);
  map(VK_PIPELINE_STAGE_2_VERTEX_INPUT_BIT, VK_PIPELINE_STAGE_VERTEX_INPUT_BIT);
  map(VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT, VK_PIPELINE_STAGE_VERTEX_SHADER_BIT);
  map(VK_PIPELINE_STAGE_2_TESSELLATION_CONTROL_SHADER_BIT,
      VK_PIPELINE_STAGE_TESSELLATION_CONTROL_SHADER_BIT);
  map(VK_PIPELINE_STAGE_2_TESSELLATION_EVALUATION_SHADER_BIT,
      VK_PIPELINE_STAGE_TESSELLATION_EVALUATION_SHADER_BIT);
  map(VK_PIPELINE_STAGE_2_GEOMETRY_SHADER_BIT, VK_PIPELINE_STAGE_GEOMETRY_SHADER_BIT);
  map(VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
  map(VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT, VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT);
  map(VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT, VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT);
  map(VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
      VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);
  map(VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
  map(VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
  map(VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT);
  map(VK_PIPELINE_STAGE_2_HOST_BIT, VK_PIPELINE_STAGE_HOST_BIT);
  map(VK_PIPELINE_STAGE_2_ALL_GRAPHICS_BIT, VK_PIPELINE_STAGE_ALL_GRAPHICS_BIT);
  map(VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT);
  map(VK_PIPELINE_STAGE_2_COPY_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
  map(VK_PIPELINE_STAGE_2_RESOLVE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
  map(VK_PIPELINE_STAGE_2_BLIT_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
  map(VK_PIPELINE_STAGE_2_CLEAR_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
  map(VK_PIPELINE_STAGE_2_INDEX_INPUT_BIT, VK_PIPELINE_STAGE_VERTEX_INPUT_BIT);
  map(VK_PIPELINE_STAGE_2_VERTEX_ATTRIBUTE_INPUT_BIT, VK_PIPELINE_STAGE_VERTEX_INPUT_BIT);
  map(VK_PIPELINE_STAGE_2_PRE_RASTERIZATION_SHADERS_BIT, VK_PIPELINE_STAGE_ALL_GRAPHICS_BIT);
  map(VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,
      VK_PIPELINE_STAGE_ALL_COMMANDS_BIT);
  map(VK_PIPELINE_STAGE_2_RAY_TRACING_SHADER_BIT_KHR, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT);
  map(VK_PIPELINE_STAGE_2_TASK_SHADER_BIT_EXT, VK_PIPELINE_STAGE_ALL_GRAPHICS_BIT);
  map(VK_PIPELINE_STAGE_2_MESH_SHADER_BIT_EXT, VK_PIPELINE_STAGE_ALL_GRAPHICS_BIT);
  map(VK_PIPELINE_STAGE_2_FRAGMENT_DENSITY_PROCESS_BIT_EXT,
      VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
  map(VK_PIPELINE_STAGE_2_FRAGMENT_SHADING_RATE_ATTACHMENT_BIT_KHR,
      VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
  map(VK_PIPELINE_STAGE_2_COMMAND_PREPROCESS_BIT_NV, VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT);
  map(VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
  map(VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_COPY_BIT_KHR, VK_PIPELINE_STAGE_TRANSFER_BIT);
  return out;
}

VkAccessFlags legacy_access_flags(VkAccessFlags2 access) {
  VkAccessFlags out = 0;
  auto map = [&](VkAccessFlags2 bit, VkAccessFlags legacy) {
    if (access & bit) out |= legacy;
  };
  map(VK_ACCESS_2_INDIRECT_COMMAND_READ_BIT, VK_ACCESS_INDIRECT_COMMAND_READ_BIT);
  map(VK_ACCESS_2_INDEX_READ_BIT, VK_ACCESS_INDEX_READ_BIT);
  map(VK_ACCESS_2_VERTEX_ATTRIBUTE_READ_BIT, VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT);
  map(VK_ACCESS_2_UNIFORM_READ_BIT, VK_ACCESS_UNIFORM_READ_BIT);
  map(VK_ACCESS_2_INPUT_ATTACHMENT_READ_BIT, VK_ACCESS_INPUT_ATTACHMENT_READ_BIT);
  map(VK_ACCESS_2_SHADER_READ_BIT, VK_ACCESS_SHADER_READ_BIT);
  map(VK_ACCESS_2_SHADER_WRITE_BIT, VK_ACCESS_SHADER_WRITE_BIT);
  map(VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT, VK_ACCESS_COLOR_ATTACHMENT_READ_BIT);
  map(VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT);
  map(VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT,
      VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT);
  map(VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
      VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT);
  map(VK_ACCESS_2_TRANSFER_READ_BIT, VK_ACCESS_TRANSFER_READ_BIT);
  map(VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_WRITE_BIT);
  map(VK_ACCESS_2_HOST_READ_BIT, VK_ACCESS_HOST_READ_BIT);
  map(VK_ACCESS_2_HOST_WRITE_BIT, VK_ACCESS_HOST_WRITE_BIT);
  map(VK_ACCESS_2_MEMORY_READ_BIT, VK_ACCESS_MEMORY_READ_BIT);
  map(VK_ACCESS_2_MEMORY_WRITE_BIT, VK_ACCESS_MEMORY_WRITE_BIT);
  map(VK_ACCESS_2_SHADER_SAMPLED_READ_BIT, VK_ACCESS_SHADER_READ_BIT);
  map(VK_ACCESS_2_SHADER_STORAGE_READ_BIT, VK_ACCESS_SHADER_READ_BIT);
  map(VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT, VK_ACCESS_SHADER_WRITE_BIT);
  map(VK_ACCESS_2_ACCELERATION_STRUCTURE_READ_BIT_KHR, VK_ACCESS_MEMORY_READ_BIT);
  map(VK_ACCESS_2_ACCELERATION_STRUCTURE_WRITE_BIT_KHR, VK_ACCESS_MEMORY_WRITE_BIT);
  map(VK_ACCESS_2_FRAGMENT_SHADING_RATE_ATTACHMENT_READ_BIT_KHR,
      VK_ACCESS_INPUT_ATTACHMENT_READ_BIT);
  map(VK_ACCESS_2_COMMAND_PREPROCESS_READ_BIT_NV, VK_ACCESS_INDIRECT_COMMAND_READ_BIT);
  map(VK_ACCESS_2_COMMAND_PREPROCESS_WRITE_BIT_NV, VK_ACCESS_MEMORY_WRITE_BIT);
  return out;
}

bool downgrade_spirv_for_vulkan11(const uint32_t* code, size_t code_size_bytes,
                                  std::vector<uint32_t>& out) {
  out.clear();
  if (!code || code_size_bytes < 5 * sizeof(uint32_t) ||
      (code_size_bytes % sizeof(uint32_t)) != 0)
    return false;
  const size_t words = code_size_bytes / sizeof(uint32_t);
  if (code[0] != 0x07230203u) return false;
  out.assign(code, code + words);
  out[1] = 0x00010300u;  // SPIR-V 1.3, the maximum for Vulkan 1.1.
  size_t i = 5;
  while (i < words) {
    const uint32_t word_count = out[i] >> 16;
    const uint32_t opcode = out[i] & 0xffffu;
    if (word_count == 0 || i + word_count > words) {
      out.clear();
      return false;
    }
    if (opcode == 4416) {  // OpTerminateInvocation -> OpKill
      out[i] = (word_count << 16) | 252u;
    } else if (opcode == 400) {  // OpCopyLogical -> OpCopyObject
      // Only reached by GPU-cull/RT modules, which are disabled on legacy.
      // Keep the module structurally valid if one is created eagerly.
      out[i] = (word_count << 16) | 83u;
    }
    i += word_count;
  }
  return i == words;
}

}  // namespace carview::android_vk_compat
