#include "renderer_internal.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>

#if defined(__ANDROID__)
#include <android/native_window.h>
#endif

#include <SDL3/SDL.h>
#include <SDL3/SDL_vulkan.h>

namespace carview {

bool Renderer::render_offscreen(const FrameConstants& constants, uint32_t width, uint32_t height,
                                std::vector<uint8_t>& rgba, std::string& error,
                                std::vector<float>* depth) {
  if (depth && (samples_ != VK_SAMPLE_COUNT_1_BIT || depth_format_ != VK_FORMAT_D32_SFLOAT)) {
    error = "depth readback needs one sample and a D32_SFLOAT depth buffer";
    return false;
  }
  depth_readable_ = depth != nullptr;
  // Drain any in-flight windowed or pipelined headless frames before recreating shared targets.
  if (options_.window || frames_submitted_ > frames_done_) wait_idle();
  if (!create_targets(width, height, error)) return false;
  if (lut_dirty_ && lut_pending_size_ != lut_image_size_ && post_final_) {
    if (!ensure_lut_image(lut_pending_size_, error)) return false;
  }
  const VkFormat out_fmt = (hdr_mode_ == modern::HdrMode::kOff) ? color_format_ : VK_FORMAT_R8G8B8A8_UNORM;
  Image output;
  if (!create_image(width, height, 1, out_fmt, VK_SAMPLE_COUNT_1_BIT,
                    VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                        VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                    VK_IMAGE_ASPECT_COLOR_BIT, output)) {
    error = "offscreen colour image";
    return false;
  }
  Buffer readback;
  const VkDeviceSize bytes = VkDeviceSize(width) * height * 4;
  const VkDeviceSize readback_bytes = depth ? bytes * 2 : bytes;  // RGBA8, then f32 depth
  if (!create_buffer(readback_bytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                     VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                     readback)) {
    destroy_image(output);
    error = "readback buffer";
    return false;
  }
  VkBuffer inspector_dst = VK_NULL_HANDLE;
  const VkDeviceSize insp_bytes = VkDeviceSize(kInspectorPreviewW) * kInspectorPreviewH * 4;
  if (inspector_active_) {
    if (!inspector_offscreen_buf_.buffer) {
      create_buffer(insp_bytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                    VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                    inspector_offscreen_buf_);
    }
    inspector_dst = inspector_offscreen_buf_.buffer;
  }
  const bool time_offscreen = gpu_timing_ && timestamp_ns_ > 0;
  if (time_offscreen && !timestamps_) {
    VkQueryPoolCreateInfo info{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
    info.queryType = VK_QUERY_TYPE_TIMESTAMP;
    info.queryCount = kTimestamps;
    if (vkCreateQueryPool(device_, &info, nullptr, &timestamps_) != VK_SUCCESS) timestamp_ns_ = 0;
  }
  stage_overlay(out_fmt);  // submit_once waits for the queue: no frame is using the buffer
  const bool ok = submit_once([&](VkCommandBuffer cmd) {
    mark_labels_.clear();
    ts_pool_ = timestamps_;
    if (time_offscreen && timestamps_) {
      vkCmdResetQueryPool(cmd, timestamps_, 0, kTimestamps);
      vkCmdWriteTimestamp2(cmd, VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT, timestamps_, 0);
      timing_ = true;
    }
    record_scene(cmd, output.image, output.view, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, constants,
                 VK_NULL_HANDLE, false, out_fmt, inspector_dst);
    if (timing_) {
      mark_end_ = uint32_t(mark_labels_.size()) + 1;
      vkCmdWriteTimestamp2(cmd, VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT, timestamps_, mark_end_);
      timing_ = false;
    }
    VkBufferImageCopy copy{};
    copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    copy.imageExtent = {width, height, 1};
    vkCmdCopyImageToBuffer(cmd, output.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                           readback.buffer, 1, &copy);
    if (depth) {
      VkBufferImageCopy depth_copy{};
      depth_copy.bufferOffset = bytes;
      depth_copy.imageSubresource = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 0, 1};
      depth_copy.imageExtent = {width, height, 1};
      vkCmdCopyImageToBuffer(cmd, depth_.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                             readback.buffer, 1, &depth_copy);
    }
    VkMemoryBarrier2 host{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
    host.srcStageMask = VK_PIPELINE_STAGE_2_COPY_BIT;
    host.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
    host.dstStageMask = VK_PIPELINE_STAGE_2_HOST_BIT;
    host.dstAccessMask = VK_ACCESS_2_HOST_READ_BIT;
    VkDependencyInfo dependency{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    dependency.memoryBarrierCount = 1;
    dependency.pMemoryBarriers = &host;
    vkCmdPipelineBarrier2(cmd, &dependency);
  });
  bool readback_ok = ok;
  if (ok) {
    void* mapped = nullptr;
    if (vmaMapMemory(allocator_, readback.allocation, &mapped) == VK_SUCCESS) {
      rgba.assign(static_cast<uint8_t*>(mapped), static_cast<uint8_t*>(mapped) + bytes);
      if (depth) {
        depth->resize(size_t(width) * height);
        std::memcpy(depth->data(), static_cast<uint8_t*>(mapped) + bytes, size_t(bytes));
      }
      vmaUnmapMemory(allocator_, readback.allocation);
    } else {
      error = "offscreen readback map failed";
      readback_ok = false;
    }
    if (inspector_active_ && inspector_dst != VK_NULL_HANDLE) {
      void* imapped = nullptr;
      if (vmaMapMemory(allocator_, inspector_offscreen_buf_.allocation, &imapped) == VK_SUCCESS) {
        inspector_rgba_.assign(static_cast<uint8_t*>(imapped), static_cast<uint8_t*>(imapped) + insp_bytes);
        vmaUnmapMemory(allocator_, inspector_offscreen_buf_.allocation);
        inspector_has_rgba_ = true;
      }
    }
    if (time_offscreen && timestamps_) {
      uint64_t ticks[kTimestamps] = {};
      if (vkGetQueryPoolResults(device_, timestamps_, 0, mark_end_ + 1, sizeof ticks, ticks, sizeof(uint64_t),
                                VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT) == VK_SUCCESS) {
        auto ms = [&](uint32_t a, uint32_t b) { return double(ticks[b] - ticks[a]) * timestamp_ns_ / 1e6; };
        gpu_frame_ms_ = ms(0, mark_end_);
        slot_stages_.clear();
        for (uint32_t i = 0; i < mark_labels_.size(); ++i) slot_stages_.push_back({mark_labels_[i], ms(i, i + 1)});
        slot_stages_.push_back({"rest", ms(uint32_t(mark_labels_.size()), mark_end_)});
      }
    }
  } else {
    error = "offscreen render submission failed";
  }
  destroy_buffer(readback);
  destroy_image(output);
  if (depth_readable_) {
    destroy_targets();
    depth_readable_ = false;
  }
  return readback_ok;
}

bool Renderer::render_timed(const FrameConstants& constants, uint32_t width, uint32_t height, double& record_ms,
                            double& gpu_ms, std::string& error) {
  const bool need_targets = targets_dirty_ || target_width_ != width || target_height_ != height;
  const bool need_lut = lut_dirty_ && lut_pending_size_ != lut_image_size_ && post_final_;
  const bool need_bench_out = !bench_output_[0].image || bench_output_w_ != width || bench_output_h_ != height;
  if ((need_targets || need_lut || need_bench_out) && frames_submitted_ > frames_done_) {
    wait_idle();
  }
  if (need_targets && !create_targets(width, height, error)) return false;
  if (need_lut && !ensure_lut_image(lut_pending_size_, error)) return false;
  if (need_bench_out) {
    for (uint32_t i = 0; i < kFramesInFlight; ++i) destroy_image(bench_output_[i]);
    bench_output_w_ = bench_output_h_ = 0;
    for (uint32_t i = 0; i < frames_in_flight_; ++i) {
      if (!create_image(width, height, 1, color_format_, VK_SAMPLE_COUNT_1_BIT,
                        VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
                        VK_IMAGE_ASPECT_COLOR_BIT, bench_output_[i])) {
        error = "benchmark colour image";
        return false;
      }
    }
    bench_output_w_ = width;
    bench_output_h_ = height;
  }

  // Pipeline benchmark frames onto slots_[kFramesInFlight] (matching windowed draw_frame())
  // instead of allocating/freeing a cmdbuf+fence and stalling in lockstep every frame.
  FrameSlot& fs = slot();
  const auto wait_t0 = std::chrono::steady_clock::now();
  vkWaitForFences(device_, 1, &fs.fence, VK_TRUE, UINT64_MAX);
  const double fence_wait_ms =
      std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - wait_t0).count();
  if (fs.submit_id > frames_done_) frames_done_ = fs.submit_id;

  const bool had_timing = fs.timed && fs.timestamps != VK_NULL_HANDLE;
  collect_slot_timing(fs);
  if (had_timing) {
    stage_ms_ = slot_stages_;
    gpu_ms = gpu_frame_ms_;
  } else {
    gpu_ms = -1.0;
  }

  vkResetFences(device_, 1, &fs.fence);
  vkResetCommandBuffer(fs.cmd, 0);
  stage_overlay();

  const auto rec_t0 = std::chrono::steady_clock::now();
  VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
  begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
  vkBeginCommandBuffer(fs.cmd, &begin);
  mark_labels_.clear();
  ts_pool_ = fs.timestamps;
  timing_ = (timestamp_ns_ > 0 && fs.timestamps != VK_NULL_HANDLE);
  if (timing_) {
    vkCmdResetQueryPool(fs.cmd, fs.timestamps, 0, kTimestamps);
    vkCmdWriteTimestamp2(fs.cmd, VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT, fs.timestamps, 0);
  }
  Image& out_img = bench_output_[slot_];
  record_scene(fs.cmd, out_img.image, out_img.view, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, constants);
  if (timing_) {
    fs.labels = mark_labels_;
    fs.mark_end = uint32_t(fs.labels.size()) + 1;
    vkCmdWriteTimestamp2(fs.cmd, VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT, fs.timestamps, fs.mark_end);
    fs.timed = true;
    timing_ = false;
  }
  vkEndCommandBuffer(fs.cmd);
  record_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - rec_t0).count();

  const auto sub_t0 = std::chrono::steady_clock::now();
  VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
  submit.commandBufferCount = 1;
  submit.pCommandBuffers = &fs.cmd;
  {
    std::lock_guard<std::mutex> lock(queue_mutex_);
    if (vkQueueSubmit(queue_, 1, &submit, fs.fence) != VK_SUCCESS) {
      error = "benchmark submission failed";
      return false;
    }
  }
  fs.submit_id = ++frames_submitted_;
  slot_ = (slot_ + 1) % frames_in_flight_;
  const double submit_call_ms =
      std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - sub_t0).count();
  last_submit_wait_ms_ = fence_wait_ms + submit_call_ms;
  return true;
}

void Renderer::mark(VkCommandBuffer cmd, const char* label) {
  if (!timing_ || !ts_pool_ || mark_labels_.size() + 2 >= kTimestamps) return;
  // On mobile TBDR GPUs (Adreno/Mali), vkCmdWriteTimestamp2 inside dynamic rendering
  // causes tile pipeline barriers and attributes the entire pass to the first mark.
  // Allow opt-in sub-stage profiling (e.g. under Turnip sysmem) via SHIFT_INNER_TIMESTAMPS=1.
  static const bool force_inner_ts = []() {
    const char* v = std::getenv("SHIFT_INNER_TIMESTAMPS");
    return v && *v == '1';
  }();
  if (lazy_memory_supported_ && in_render_pass_ && !force_inner_ts) return;
  mark_labels_.push_back(label);
  vkCmdWriteTimestamp2(cmd, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, ts_pool_, uint32_t(mark_labels_.size()));
}

bool Renderer::recreate_surface(std::string& error) {
  if (!options_.window || !instance_) return false;
  wait_idle();
  destroy_swapchain(false);
  if (surface_) {
    vkDestroySurfaceKHR(instance_, surface_, nullptr);
    surface_ = VK_NULL_HANDLE;
  }
#if defined(SHIFT_WEBGPU)
  VK_TRY(shift_wgpu_create_surface(options_.window, &surface_), "shift_wgpu_create_surface");
#elif defined(__ANDROID__)
  auto* native_win = static_cast<ANativeWindow*>(
      SDL_GetPointerProperty(SDL_GetWindowProperties(options_.window),
                             SDL_PROP_WINDOW_ANDROID_WINDOW_POINTER, nullptr));
  if (native_win && vkCreateAndroidSurfaceKHR) {
    VkAndroidSurfaceCreateInfoKHR sci{VK_STRUCTURE_TYPE_ANDROID_SURFACE_CREATE_INFO_KHR};
    sci.window = native_win;
    VK_TRY(vkCreateAndroidSurfaceKHR(instance_, &sci, nullptr, &surface_), "vkCreateAndroidSurfaceKHR");
  } else if (!SDL_Vulkan_CreateSurface(options_.window, instance_, nullptr, &surface_)) {
    error = std::string("SDL_Vulkan_CreateSurface: ") + SDL_GetError();
    return false;
  }
#else
  if (!SDL_Vulkan_CreateSurface(options_.window, instance_, nullptr, &surface_)) {
    error = std::string("SDL_Vulkan_CreateSurface: ") + SDL_GetError();
    return false;
  }
#endif
  swapchain_dirty_ = true;
  return true;
}

void Renderer::suspend_surface() {
  surface_suspended_ = true;
  if (!device_) return;
  wait_idle();
  destroy_swapchain(false);
#ifdef __ANDROID__
  if (surface_ && instance_) {
    vkDestroySurfaceKHR(instance_, surface_, nullptr);
    surface_ = VK_NULL_HANDLE;
  }
#endif
  swapchain_dirty_ = true;
}

void Renderer::resume_surface() {
  surface_suspended_ = false;
  swapchain_dirty_ = true;
}

bool Renderer::create_swapchain(std::string& error) {
  if (surface_suspended_) return true;
  if (!surface_) {
    std::string surf_err;
    if (!recreate_surface(surf_err)) {
      // SurfaceView may still be re-attaching on Android; retry next frame.
      swapchain_dirty_ = true;
      return true;
    }
  }
  VkSurfaceCapabilitiesKHR caps;
  VkResult caps_res = vkGetPhysicalDeviceSurfaceCapabilitiesKHR(physical_, surface_, &caps);
  if (caps_res == VK_ERROR_SURFACE_LOST_KHR) {
    std::string surf_err;
    if (!recreate_surface(surf_err)) {
      swapchain_dirty_ = true;
      return true;
    }
    caps_res = vkGetPhysicalDeviceSurfaceCapabilitiesKHR(physical_, surface_, &caps);
  }
  VK_TRY(caps_res, "vkGetPhysicalDeviceSurfaceCapabilitiesKHR");
  {
    uint32_t count = 0;
    vkGetPhysicalDeviceSurfaceFormatsKHR(physical_, surface_, &count, nullptr);
    std::vector<VkSurfaceFormatKHR> formats(count);
    vkGetPhysicalDeviceSurfaceFormatsKHR(physical_, surface_, &count, formats.data());
    hdr10_supported_ = false;
    scrgb_supported_ = false;
    VkFormat sdr_fmt = formats.empty() ? VK_FORMAT_B8G8R8A8_UNORM : formats[0].format;
    for (const auto& f : formats) {
      if ((f.format == VK_FORMAT_B8G8R8A8_UNORM || f.format == VK_FORMAT_R8G8B8A8_UNORM) &&
          f.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) {
        sdr_fmt = f.format;
      }
      if (hdr_colorspace_ext_ && f.format == VK_FORMAT_A2B10G10R10_UNORM_PACK32 &&
          f.colorSpace == VK_COLOR_SPACE_HDR10_ST2084_EXT) {
        hdr10_supported_ = true;
      }
      if (hdr_colorspace_ext_ && f.format == VK_FORMAT_R16G16B16A16_SFLOAT &&
          f.colorSpace == VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT) {
        scrgb_supported_ = true;
      }
    }
    hdr_mode_ = modern::resolve_hdr(graphics_.hdr, hdr10_supported_, scrgb_supported_);
    VkFormat wanted_fmt = sdr_fmt;
    VkColorSpaceKHR wanted_cs = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
    if (hdr_mode_ == modern::HdrMode::kScRgb) {
      wanted_fmt = VK_FORMAT_R16G16B16A16_SFLOAT;
      wanted_cs = VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT;
    } else if (hdr_mode_ == modern::HdrMode::kHdr10) {
      wanted_fmt = VK_FORMAT_A2B10G10R10_UNORM_PACK32;
      wanted_cs = VK_COLOR_SPACE_HDR10_ST2084_EXT;
    }
    const bool format_changed = (color_format_ != VK_FORMAT_UNDEFINED && wanted_fmt != color_format_);
    if (format_changed) {
      if (ui_pipeline_ && ui_pipeline_ != ui_pipeline_sdr_) vkDestroyPipeline(device_, ui_pipeline_, nullptr);
      ui_pipeline_ = VK_NULL_HANDLE;
      if (ui_fast_pipeline_ && ui_fast_pipeline_ != ui_fast_pipeline_sdr_)
        vkDestroyPipeline(device_, ui_fast_pipeline_, nullptr);
      ui_fast_pipeline_ = VK_NULL_HANDLE;
      ui_ready_ = false;
      if (post_final_) {
        vkDestroyPipeline(device_, post_final_, nullptr);
        post_final_ = VK_NULL_HANDLE;
      }
      destroy_modern_passes();
    }
    color_format_ = wanted_fmt;
    swapchain_colorspace_ = wanted_cs;
    if (format_changed && post_layout_) {
      if (!rebuild_post_final_pipeline(error)) return false;
    }
    std::fprintf(stderr,
                 "[vulkan] swapchain: %zu surface formats, fmt=%d cs=%d hdr10_sup=%d scrgb_sup=%d hdr_mode=%d\n",
                 formats.size(), int(color_format_), int(swapchain_colorspace_), hdr10_supported_ ? 1 : 0,
                 scrgb_supported_ ? 1 : 0, int(hdr_mode_));
  }
  VkExtent2D extent = caps.currentExtent;
  if (extent.width == UINT32_MAX) {
    int w = 0, h = 0;
#ifdef __EMSCRIPTEN__
    uint32_t cw = 0, ch = 0;
    shift_wgpu_get_canvas_size(&cw, &ch);
    w = int(cw);
    h = int(ch);
#else
    SDL_GetWindowSizeInPixels(options_.window, &w, &h);
#endif
    extent = {uint32_t(std::max(w, 1)), uint32_t(std::max(h, 1))};
  }
  extent.width = std::clamp(extent.width, caps.minImageExtent.width, caps.maxImageExtent.width);
  extent.height = std::clamp(extent.height, caps.minImageExtent.height, caps.maxImageExtent.height);
  if (extent.width == 0 || extent.height == 0) {
    swapchain_dirty_ = true;  // minimised: try again later
    return true;
  }
  uint32_t image_count = caps.minImageCount + 1;
#if defined(__ANDROID__) || defined(__APPLE__)
  // With 3 frames in flight under FIFO (SurfaceFlinger / CAMetalLayer holds 1-2 buffers),
  // request 4 swapchain images (clamped to caps.maxImageCount) so vkAcquireNextImageKHR
  // returns an already-free image and image_ready never blocks offscreen HDR/env passes.
  image_count = std::max(image_count, frames_in_flight_ + 1u);
  if (active_frame_gen() == modern::FrameGen::kMetalFx) image_count = std::max(image_count, 4u);
#endif
  if (caps.maxImageCount) image_count = std::min(image_count, caps.maxImageCount);
  VkSwapchainCreateInfoKHR info{VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
  info.surface = surface_;
  info.minImageCount = image_count;
  info.imageFormat = color_format_;
  info.imageColorSpace = swapchain_colorspace_;
  info.imageExtent = extent;
  info.imageArrayLayers = 1;
  // Transfers into the image carry the overlay panel (set_overlay); transfers
  // out of the image enable F8/Photo Mode swapchain PNG capture.
  overlay_supported_ = (caps.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_DST_BIT) != 0;
  capture_supported_ = (caps.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_SRC_BIT) != 0;
  info.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
                    (overlay_supported_ ? VK_IMAGE_USAGE_TRANSFER_DST_BIT : 0) |
                    (capture_supported_ ? VK_IMAGE_USAGE_TRANSFER_SRC_BIT : 0);
  info.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
  info.preTransform = (caps.supportedTransforms & VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR)
                          ? VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR
                          : caps.currentTransform;
  if (caps.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR) {
    info.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
  } else if (caps.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR) {
    info.compositeAlpha = VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR;
  } else if (caps.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR) {
    info.compositeAlpha = VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR;
  } else {
    info.compositeAlpha = VK_COMPOSITE_ALPHA_POST_MULTIPLIED_BIT_KHR;
  }
  info.presentMode = VK_PRESENT_MODE_FIFO_KHR;
  {
    uint32_t mode_count = 0;
    vkGetPhysicalDeviceSurfacePresentModesKHR(physical_, surface_, &mode_count, nullptr);
    std::vector<VkPresentModeKHR> modes(mode_count);
    vkGetPhysicalDeviceSurfacePresentModesKHR(physical_, surface_, &mode_count, modes.data());
    uint32_t mask = modern::vsync_bit(modern::VSync::kFifo);
    for (VkPresentModeKHR m : modes) {
      if (m == VK_PRESENT_MODE_MAILBOX_KHR) mask |= modern::vsync_bit(modern::VSync::kMailbox);
      if (m == VK_PRESENT_MODE_IMMEDIATE_KHR) mask |= modern::vsync_bit(modern::VSync::kImmediate);
    }
    vsync_active_ = modern::resolve_vsync(vsync_, mask);
#ifdef __ANDROID__
    // On high-refresh Android displays (120 Hz OLED), prefer tear-free triple-buffered
    // MAILBOX over FIFO when available so a single 8.4 ms frame never snaps 120 -> 60 FPS.
    if (vsync_ == modern::VSync::kFifo && (mask & modern::vsync_bit(modern::VSync::kMailbox)) != 0u) {
      vsync_active_ = modern::VSync::kMailbox;
    }
#endif
    info.presentMode = vsync_active_ == modern::VSync::kImmediate ? VK_PRESENT_MODE_IMMEDIATE_KHR
                       : vsync_active_ == modern::VSync::kMailbox ? VK_PRESENT_MODE_MAILBOX_KHR
                                                                   : VK_PRESENT_MODE_FIFO_KHR;
    // Mailbox and immediate want a spare image.
    if (vsync_active_ != modern::VSync::kFifo && (!caps.maxImageCount || info.minImageCount < caps.maxImageCount))
      info.minImageCount = std::max(info.minImageCount, std::min(caps.minImageCount + 2, caps.maxImageCount ? caps.maxImageCount : caps.minImageCount + 2));
  }
  info.clipped = VK_TRUE;
  info.oldSwapchain = swapchain_;
  VkSwapchainKHR created = VK_NULL_HANDLE;
  VK_TRY(vkCreateSwapchainKHR(device_, &info, nullptr, &created), "vkCreateSwapchainKHR");
  destroy_swapchain(false);
  swapchain_ = created;
  swapchain_extent_ = extent;
  uint32_t count = 0;
  vkGetSwapchainImagesKHR(device_, swapchain_, &count, nullptr);
  swapchain_images_.resize(count);
  vkGetSwapchainImagesKHR(device_, swapchain_, &count, swapchain_images_.data());
  for (VkImage image : swapchain_images_) {
    VkImageViewCreateInfo view{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    view.image = image;
    view.viewType = VK_IMAGE_VIEW_TYPE_2D;
    view.format = color_format_;
    view.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    VkImageView handle;
    VK_TRY(vkCreateImageView(device_, &view, nullptr, &handle), "swapchain image view");
    swapchain_views_.push_back(handle);
    VkSemaphoreCreateInfo semaphore{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    VkSemaphore done;
    VK_TRY(vkCreateSemaphore(device_, &semaphore, nullptr, &done), "vkCreateSemaphore");
    render_done_.push_back(done);
  }
  swapchain_dirty_ = false;
  ++swapchain_recreate_count_;
  if (options_.window) {
#if defined(__ANDROID__) || defined(__EMSCRIPTEN__)
    // Android SurfaceView and Emscripten WebGPU OffscreenCanvas report display DPI
    // density even though swapchain dimensions already match the exact backing pixels;
    // keep 1.0 so scene_extent() never shrinks resolution or double-scales DPR.
    const float next_pd = 1.0f;
#else
    const float raw_pd = SDL_GetWindowPixelDensity(options_.window);
    const float next_pd = (std::isfinite(raw_pd) && raw_pd > 1.0f) ? std::clamp(raw_pd, 1.0f, 4.0f) : 1.0f;
#endif
    if (std::fabs(next_pd - pixel_density_) > 0.01f) {
      pixel_density_ = next_pd;
      targets_dirty_ = true;
    }
  }
  // Skip rebuilding offscreen render targets and post descriptors when swapchain
  // pixel dimensions and color format are unchanged (fast alt-tab / focus recovery).
  const bool has_targets = depth_.image != VK_NULL_HANDLE && (!options_.post.enabled || hdr_.image != VK_NULL_HANDLE);
  if (needs_target_recreate(targets_dirty_, has_targets, extent.width, extent.height, target_width_, target_height_,
                            color_format_ != target_color_format_ || scene_format() != target_scene_format_)) {
    return create_targets(extent.width, extent.height, error);
  }
  return true;
}

void Renderer::destroy_swapchain(bool keep_handle) {
  for (VkImageView view : swapchain_views_) vkDestroyImageView(device_, view, nullptr);
  for (VkSemaphore s : render_done_) vkDestroySemaphore(device_, s, nullptr);
  swapchain_views_.clear();
  render_done_.clear();
  swapchain_images_.clear();
  if (!keep_handle && swapchain_) {
    vkDestroySwapchainKHR(device_, swapchain_, nullptr);
    swapchain_ = VK_NULL_HANDLE;
  }
}

void Renderer::request_capture(bool include_ui) {
  capture_requested_ = true;
  capture_include_ui_ = include_ui;
  capture_ready_ = false;
}

bool Renderer::take_captured_frame(std::vector<uint8_t>& rgba, uint32_t& width, uint32_t& height) {
  if (!capture_ready_) return false;
  rgba = std::move(capture_rgba_);
  width = capture_w_;
  height = capture_h_;
  capture_ready_ = false;
  capture_w_ = 0;
  capture_h_ = 0;
  return !rgba.empty() && width > 0 && height > 0;
}

// Reads the timestamps of a slot's last frame (its fence is done).
void Renderer::collect_slot_timing(FrameSlot& s) {
  if (!s.timed || !s.timestamps) return;
  s.timed = false;
  uint64_t ticks[kTimestamps] = {};
  if (vkGetQueryPoolResults(device_, s.timestamps, 0, s.mark_end + 1, sizeof ticks, ticks, sizeof(uint64_t),
                            VK_QUERY_RESULT_64_BIT) != VK_SUCCESS)
    return;
  auto ms = [&](uint32_t a, uint32_t b) { return double(ticks[b] - ticks[a]) * timestamp_ns_ / 1e6; };
  gpu_frame_ms_ = ms(0, s.mark_end);
  slot_stages_.clear();
  for (uint32_t i = 0; i < s.labels.size(); ++i) slot_stages_.push_back({s.labels[i], ms(i, i + 1)});
  slot_stages_.push_back({"rest", ms(uint32_t(s.labels.size()), s.mark_end)});
}

bool Renderer::draw_frame(const FrameConstants& constants, std::string& error) {
  last_frame_timings_ = {};
  if (surface_suspended_) return true;
#ifdef __EMSCRIPTEN__
  if (shift_wgpu_is_tab_hidden()) return true;
#endif
  FrameSlot& fs = slot();
  // This slot's last frame (two submissions ago) must be done before its
  // command buffer, staging buffers and queries are reused; the other
  // slot's frame may still be drawing.
  const auto wait_t0 = std::chrono::steady_clock::now();
  vkWaitForFences(device_, 1, &fs.fence, VK_TRUE, UINT64_MAX);
  const auto wait_t1 = std::chrono::steady_clock::now();
  const double fence_ms = std::chrono::duration<double, std::milli>(wait_t1 - wait_t0).count();
  last_frame_timings_.fence_wait_ms = fence_ms;
  double wait_ms = fence_ms;
  if (fs.submit_id > frames_done_) frames_done_ = fs.submit_id;
  collect_slot_timing(fs);
  if (fs.inspector_ready && fs.inspector_readback_mapped) {
    const size_t insp_bytes = size_t(kInspectorPreviewW) * kInspectorPreviewH * 4;
    inspector_rgba_.assign(static_cast<const uint8_t*>(fs.inspector_readback_mapped),
                           static_cast<const uint8_t*>(fs.inspector_readback_mapped) + insp_bytes);
    inspector_has_rgba_ = true;
    fs.inspector_ready = false;
  }
  int w = 0, h = 0;
#ifdef __EMSCRIPTEN__
  {
    uint32_t cw = 0, ch = 0;
    shift_wgpu_get_canvas_size(&cw, &ch);
    w = int(cw);
    h = int(ch);
  }
#else
  SDL_GetWindowSizeInPixels(options_.window, &w, &h);
#endif
  if (w <= 0 || h <= 0) return true;  // minimised
  {
#if defined(__ANDROID__) || defined(__EMSCRIPTEN__)
    const float next_pd = 1.0f;
#else
    const float raw_pd = SDL_GetWindowPixelDensity(options_.window);
    const float next_pd = (std::isfinite(raw_pd) && raw_pd > 1.0f) ? std::clamp(raw_pd, 1.0f, 4.0f) : 1.0f;
#endif
    if (std::fabs(next_pd - pixel_density_) > 0.01f) {
      pixel_density_ = next_pd;
      targets_dirty_ = true;
    }
  }
  if (!surface_ || needs_swapchain_recreate(swapchain_dirty_, swapchain_ != VK_NULL_HANDLE, uint32_t(w), uint32_t(h),
                                            swapchain_extent_.width, swapchain_extent_.height)) {
    wait_idle();
    if (!create_swapchain(error)) return false;
    if (!swapchain_) return true;
  }
  const bool has_targets = depth_.image != VK_NULL_HANDLE && (!options_.post.enabled || hdr_.image != VK_NULL_HANDLE);
  if (needs_target_recreate(targets_dirty_, has_targets, swapchain_extent_.width, swapchain_extent_.height,
                            target_width_, target_height_,
                            color_format_ != target_color_format_ || scene_format() != target_scene_format_)) {
    wait_idle();
    if (!create_targets(swapchain_extent_.width, swapchain_extent_.height, error)) return false;
  }
  if (lut_dirty_ && lut_pending_size_ != lut_image_size_ && post_final_) {
    if (!ensure_lut_image(lut_pending_size_, error)) return false;
  }
  uint32_t index = 0;
  // Use a finite acquire timeout large enough (~33 ms focused) so a single 10-12 ms
  // drawable completion on macOS 120 Hz ProMotion never times out and drops two VSync
  // intervals (25 ms hitch), while still bounding occluded/unfocused stalls.
  const uint64_t acquire_timeout_ns = window_focused_ ? 33'000'000ULL : 16'000'000ULL;
  const auto acq_t0 = std::chrono::steady_clock::now();
  VkResult result =
      vkAcquireNextImageKHR(device_, swapchain_, acquire_timeout_ns, fs.image_ready, VK_NULL_HANDLE, &index);
  const auto acq_t1 = std::chrono::steady_clock::now();
  const double acq_ms = std::chrono::duration<double, std::milli>(acq_t1 - acq_t0).count();
  last_frame_timings_.acquire_ms = acq_ms;
  wait_ms += acq_ms;
  last_submit_wait_ms_ = wait_ms;
  if (result == VK_TIMEOUT || result == VK_NOT_READY) {
    last_frame_timings_.acquire_timed_out = true;
    return true;
  }
  if (result == VK_ERROR_SURFACE_LOST_KHR) {
    std::string surf_err;
    (void)recreate_surface(surf_err);
    return true;
  }
  if (result == VK_ERROR_OUT_OF_DATE_KHR) {
    swapchain_dirty_ = true;
    return true;
  }
  if (result != VK_SUCCESS && result != VK_SUBOPTIMAL_KHR) {
    error = "vkAcquireNextImageKHR failed (" + std::to_string(int(result)) + ")";
    return false;
  }
  const bool capture_direct_fmt =
      color_format_ == VK_FORMAT_B8G8R8A8_UNORM || color_format_ == VK_FORMAT_R8G8B8A8_UNORM ||
      color_format_ == VK_FORMAT_B8G8R8A8_SRGB || color_format_ == VK_FORMAT_R8G8B8A8_SRGB;
  bool do_capture = false;
  const VkDeviceSize cap_bytes = VkDeviceSize(swapchain_extent_.width) * swapchain_extent_.height * 4;
  if (capture_requested_ && capture_supported_ && capture_direct_fmt && cap_bytes > 0) {
    if (capture_buffer_.size < cap_bytes) {
      destroy_buffer(capture_buffer_);
      create_buffer(cap_bytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                    VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, capture_buffer_);
    }
    do_capture = capture_buffer_.buffer != VK_NULL_HANDLE;
  }
  last_frame_generated_ = false;
  const auto up_choice = active_upscaler();
  const bool want_mfx_spatial = metal_objects_ext_ && metalfx_bridge_.supports_spatial() &&
                                up_choice.active == modern::Upscaler::kMetalFxSpatial &&
                                upscale_tmp_.image != VK_NULL_HANDLE;
  const bool want_mfx_temporal = metal_objects_ext_ && metalfx_bridge_.supports_temporal() &&
                                 up_choice.active == modern::Upscaler::kMetalFxTemporal &&
                                 upscale_tmp_.image != VK_NULL_HANDLE && motion_vec_.image != VK_NULL_HANDLE;
  const bool want_mfx_upscale = want_mfx_spatial || want_mfx_temporal;
  const bool want_mfx_fg = metal_objects_ext_ && metalfx_bridge_.supports_frame_gen() &&
                           active_frame_gen() == modern::FrameGen::kMetalFx &&
                           fg_interp_color_.image != VK_NULL_HANDLE && motion_vec_.image != VK_NULL_HANDLE &&
                           !do_capture && !temporal_freeze_;
  const bool use_metalfx_split =
      (want_mfx_upscale || want_mfx_fg) && !will_skip_scene(do_capture) && uses_modern_chain();
  // On MoltenVK, also split offscreen passes (shadows + env + scene + post) from the final
  // swapchain pass (upscale + UI) when MetalFX isn't active. Submitting fs.cmd first lets
  // Metal launch the ~5 ms offscreen GPU work immediately instead of stalling behind
  // CAMetalLayer's lazy nextDrawable wait on the swapchain pass.
  const bool use_moltenvk_split =
      !use_metalfx_split && device_info_.is_moltenvk && !will_skip_scene(do_capture) && uses_modern_chain() &&
      fs.cmd_post != VK_NULL_HANDLE;
  if (!want_mfx_fg || !use_metalfx_split) fg_reset_ = true;

  const auto rec_t0 = std::chrono::steady_clock::now();
  vkResetFences(device_, 1, &fs.fence);
  vkResetCommandBuffer(fs.cmd, 0);
  VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
  begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
  vkBeginCommandBuffer(fs.cmd, &begin);
  mark_labels_.clear();
  ts_pool_ = fs.timestamps;
  timing_ = gpu_timing_ && fs.timestamps != VK_NULL_HANDLE;
  frame_timing_ = (gpu_timing_ || gpu_frame_timing_) && fs.timestamps != VK_NULL_HANDLE;
  if (frame_timing_) {
    vkCmdResetQueryPool(fs.cmd, fs.timestamps, 0, timing_ ? kTimestamps : 2u);
    vkCmdWriteTimestamp2(fs.cmd, VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT, fs.timestamps, 0);
  }
  VkBuffer inspector_dst = VK_NULL_HANDLE;
  if (inspector_active_) {
    const VkDeviceSize insp_bytes = VkDeviceSize(kInspectorPreviewW) * kInspectorPreviewH * 4;
    if (!fs.inspector_readback.buffer) {
      if (create_buffer(insp_bytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                        fs.inspector_readback)) {
        vmaMapMemory(allocator_, fs.inspector_readback.allocation, &fs.inspector_readback_mapped);
      }
    }
    inspector_dst = fs.inspector_readback.buffer;
  }
  stage_overlay(VK_FORMAT_UNDEFINED, do_capture);  // the slot's fence above: its last frame is done with its buffers

  if (use_metalfx_split || use_moltenvk_split) {
    MetalFxPreState pre{};
    record_scene_pre_metalfx(fs.cmd, constants, inspector_dst, use_metalfx_split && want_mfx_upscale,
                             use_metalfx_split && want_mfx_fg, pre);
    if (inspector_dst != VK_NULL_HANDLE) fs.inspector_ready = true;
    vkEndCommandBuffer(fs.cmd);
    last_frame_timings_.draw_record_ms +=
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - rec_t0).count();

    bool mfx_upscaled_ok = false;
    bool mfx_fg_ok = false;
    {
      VkSubmitInfo pre_sub{VK_STRUCTURE_TYPE_SUBMIT_INFO};
      pre_sub.commandBufferCount = 1;
      pre_sub.pCommandBuffers = &fs.cmd;
      const auto ql0 = std::chrono::steady_clock::now();
      std::chrono::steady_clock::time_point ql1;
      VkResult pre_res = VK_SUCCESS;
      {
        std::lock_guard<std::mutex> lock(queue_mutex_);
        ql1 = std::chrono::steady_clock::now();
        pre_res = vkQueueSubmit(queue_, 1, &pre_sub, VK_NULL_HANDLE);
      }
      const auto sub_done = std::chrono::steady_clock::now();
      last_frame_timings_.queue_lock_ms += std::chrono::duration<double, std::milli>(ql1 - ql0).count();
      last_frame_timings_.submit_ms += std::chrono::duration<double, std::milli>(sub_done - ql1).count();
      VK_TRY(pre_res, "vkQueueSubmit(offscreen-pre)");

      if (use_metalfx_split) {
        const auto mfx_t0 = std::chrono::steady_clock::now();
        const uint32_t rw = render_width();
        const uint32_t rh = render_height();
        VkImage depth_src_img = depth_resolved_.image ? depth_resolved_.image : depth_.image;
        void* mtl_color = export_metal_texture(pre.cur_img, VK_IMAGE_ASPECT_COLOR_BIT);
        void* mtl_depth = export_metal_texture(depth_src_img, VK_IMAGE_ASPECT_DEPTH_BIT);
        void* mtl_motion = export_metal_texture(motion_vec_.image, VK_IMAGE_ASPECT_COLOR_BIT);

        void* mtl_upscaled = nullptr;
        if (want_mfx_temporal) {
          void* mtl_out = export_metal_texture(upscale_tmp_.image, VK_IMAGE_ASPECT_COLOR_BIT);
          if (metalfx_bridge_.encode_temporal(mtl_color, mtl_depth, mtl_motion, mtl_out, rw, rh, target_width_,
                                              target_height_, cam_jitter_uv_x_ * float(rw), cam_jitter_uv_y_ * float(rh),
                                              options_.reverse_z, temporal_reset_)) {
            mfx_upscaled_ok = true;
            mtl_upscaled = mtl_out;
            temporal_reset_ = false;
          }
        } else if (want_mfx_spatial) {
          void* mtl_out = export_metal_texture(upscale_tmp_.image, VK_IMAGE_ASPECT_COLOR_BIT);
          if (metalfx_bridge_.encode_spatial(mtl_color, mtl_out, rw, rh, target_width_, target_height_)) {
            mfx_upscaled_ok = true;
            mtl_upscaled = mtl_out;
          }
        }

        if (want_mfx_fg) {
          const double now_s =
              std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
          const float dt_s = (last_fg_time_s_ > 0.0 && now_s > last_fg_time_s_)
                                 ? float(std::clamp(now_s - last_fg_time_s_, 0.001, 0.25))
                                 : (1.0f / 60.0f);
          last_fg_time_s_ = now_s;
          const float fov_deg = (std::fabs(cam_proj11_) > 1e-4f)
                                    ? float(2.0 * std::atan(1.0 / double(std::fabs(cam_proj11_))) *
                                            (180.0 / 3.14159265358979323846))
                                    : 60.0f;
          // Feed upscaled upscale_tmp_ into Frame Gen when MetalFX upscaling succeeded and
          // fg_interp_color_ matches target resolution so generated frames match real frames.
          const bool fg_uses_upscaled =
              mfx_upscaled_ok && mtl_upscaled != nullptr && fg_width_ == target_width_ && fg_height_ == target_height_;
          void* mtl_fg_in = fg_uses_upscaled ? mtl_upscaled : mtl_color;
          void* mtl_fg_out = export_metal_texture(fg_interp_color_.image, VK_IMAGE_ASPECT_COLOR_BIT);
          mfx_fg_ok = metalfx_bridge_.encode_interpolate(
              mtl_fg_in, mtl_depth, mtl_motion, mtl_fg_out, rw, rh, dt_s, cam_near_, cam_far_, fov_deg,
              cam_jitter_uv_x_ * float(rw), cam_jitter_uv_y_ * float(rh), options_.reverse_z, fg_reset_);
          fg_reset_ = false;
        }
        last_frame_timings_.submit_ms +=
            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - mfx_t0).count();
      }
    }

    const VkPipelineStageFlags wait_stage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    if (mfx_fg_ok) {
      // Present the interpolated midpoint frame first (chronologically between N-1 and N).
      const bool saved_timing = timing_;
      timing_ = false;
      vkResetCommandBuffer(fs.cmd_fg, 0);
      vkBeginCommandBuffer(fs.cmd_fg, &begin);
      record_scene_post_metalfx(fs.cmd_fg, swapchain_images_[index], swapchain_views_[index],
                                VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, pre, mfx_upscaled_ok, true, VK_NULL_HANDLE, false,
                                VK_FORMAT_UNDEFINED);
      vkEndCommandBuffer(fs.cmd_fg);
      timing_ = saved_timing;

      VkSubmitInfo fg_sub{VK_STRUCTURE_TYPE_SUBMIT_INFO};
      fg_sub.waitSemaphoreCount = 1;
      fg_sub.pWaitSemaphores = &fs.image_ready;
      fg_sub.pWaitDstStageMask = &wait_stage;
      fg_sub.commandBufferCount = 1;
      fg_sub.pCommandBuffers = &fs.cmd_fg;
      fg_sub.signalSemaphoreCount = 1;
      fg_sub.pSignalSemaphores = &render_done_[index];

      VkPresentInfoKHR fg_pres{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
      fg_pres.waitSemaphoreCount = 1;
      fg_pres.pWaitSemaphores = &render_done_[index];
      fg_pres.swapchainCount = 1;
      fg_pres.pSwapchains = &swapchain_;
      fg_pres.pImageIndices = &index;
      {
        VkResult fg_sub_res = VK_SUCCESS;
        {
          std::lock_guard<std::mutex> lock(queue_mutex_);
          fg_sub_res = vkQueueSubmit(queue_, 1, &fg_sub, VK_NULL_HANDLE);
        }
        VK_TRY(fg_sub_res, "vkQueueSubmit(metalfx-fg)");
        {
          std::lock_guard<std::mutex> lock(queue_mutex_);
          result = vkQueuePresentKHR(queue_, &fg_pres);
        }
      }

      uint32_t index_real = 0;
      VkResult acq2 = VK_ERROR_OUT_OF_DATE_KHR;
      if (result == VK_SUCCESS || result == VK_SUBOPTIMAL_KHR) {
        acq2 = vkAcquireNextImageKHR(device_, swapchain_, 33'000'000ULL, fs.image_ready_fg, VK_NULL_HANDLE,
                                     &index_real);
      }
      if (acq2 == VK_SUCCESS || acq2 == VK_SUBOPTIMAL_KHR) {
        skip_ui_staging_shrink_ = true;
        vkResetCommandBuffer(fs.cmd_post, 0);
        vkBeginCommandBuffer(fs.cmd_post, &begin);
        record_scene_post_metalfx(fs.cmd_post, swapchain_images_[index_real], swapchain_views_[index_real],
                                  VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, pre, mfx_upscaled_ok, false, VK_NULL_HANDLE, false,
                                  VK_FORMAT_UNDEFINED);
        if (frame_timing_) {
          fs.labels = mark_labels_;
          fs.mark_end = uint32_t(fs.labels.size()) + 1;
          vkCmdWriteTimestamp2(fs.cmd_post, VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT, fs.timestamps, fs.mark_end);
          fs.timed = true;
          timing_ = false;
          frame_timing_ = false;
        }
        vkEndCommandBuffer(fs.cmd_post);
        skip_ui_staging_shrink_ = false;

        VkSubmitInfo post_sub{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        post_sub.waitSemaphoreCount = 1;
        post_sub.pWaitSemaphores = &fs.image_ready_fg;
        post_sub.pWaitDstStageMask = &wait_stage;
        post_sub.commandBufferCount = 1;
        post_sub.pCommandBuffers = &fs.cmd_post;
        post_sub.signalSemaphoreCount = 1;
        post_sub.pSignalSemaphores = &render_done_[index_real];

        VkPresentInfoKHR real_pres{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
        real_pres.waitSemaphoreCount = 1;
        real_pres.pWaitSemaphores = &render_done_[index_real];
        real_pres.swapchainCount = 1;
        real_pres.pSwapchains = &swapchain_;
        real_pres.pImageIndices = &index_real;
        {
          const auto ql0 = std::chrono::steady_clock::now();
          std::chrono::steady_clock::time_point sub_t0;
          VkResult post_sub_res = VK_SUCCESS;
          {
            std::lock_guard<std::mutex> lock(queue_mutex_);
            sub_t0 = std::chrono::steady_clock::now();
            post_sub_res = vkQueueSubmit(queue_, 1, &post_sub, fs.fence);
          }
          const auto sub_t1 = std::chrono::steady_clock::now();
          last_frame_timings_.queue_lock_ms += std::chrono::duration<double, std::milli>(sub_t0 - ql0).count();
          const double sub_ms = std::chrono::duration<double, std::milli>(sub_t1 - sub_t0).count();
          last_frame_timings_.submit_ms += sub_ms;
          last_submit_wait_ms_ += sub_ms;
          VK_TRY(post_sub_res, "vkQueueSubmit(metalfx-post)");

          const auto pql0 = std::chrono::steady_clock::now();
          std::chrono::steady_clock::time_point pres_t0;
          {
            std::lock_guard<std::mutex> lock(queue_mutex_);
            pres_t0 = std::chrono::steady_clock::now();
            result = vkQueuePresentKHR(queue_, &real_pres);
          }
          const auto pres_t1 = std::chrono::steady_clock::now();
          last_frame_timings_.queue_lock_ms += std::chrono::duration<double, std::milli>(pres_t0 - pql0).count();
          const double pres_ms = std::chrono::duration<double, std::milli>(pres_t1 - pres_t0).count();
          last_frame_timings_.present_ms += pres_ms;
          last_submit_wait_ms_ += pres_ms;
        }
        last_frame_generated_ = true;
      } else {
        // Close out the slot fence cleanly even if the second acquire timed out or went out of date.
        timing_ = false;
        frame_timing_ = false;
        VkResult fence_sub_res = VK_SUCCESS;
        {
          std::lock_guard<std::mutex> lock(queue_mutex_);
          fence_sub_res = vkQueueSubmit(queue_, 0, nullptr, fs.fence);
        }
        VK_TRY(fence_sub_res, "vkQueueSubmit(metalfx-fence)");
        if (acq2 == VK_ERROR_OUT_OF_DATE_KHR) result = acq2;
      }
    } else {
      vkResetCommandBuffer(fs.cmd_post, 0);
      vkBeginCommandBuffer(fs.cmd_post, &begin);
      record_scene_post_metalfx(fs.cmd_post, swapchain_images_[index], swapchain_views_[index],
                                VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, pre, mfx_upscaled_ok, false,
                                do_capture ? capture_buffer_.buffer : VK_NULL_HANDLE, !capture_include_ui_,
                                VK_FORMAT_UNDEFINED);
      if (frame_timing_) {
        fs.labels = mark_labels_;
        fs.mark_end = uint32_t(fs.labels.size()) + 1;
        vkCmdWriteTimestamp2(fs.cmd_post, VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT, fs.timestamps, fs.mark_end);
        fs.timed = true;
        timing_ = false;
        frame_timing_ = false;
      }
      vkEndCommandBuffer(fs.cmd_post);

      VkSubmitInfo post_sub{VK_STRUCTURE_TYPE_SUBMIT_INFO};
      post_sub.waitSemaphoreCount = 1;
      post_sub.pWaitSemaphores = &fs.image_ready;
      post_sub.pWaitDstStageMask = &wait_stage;
      post_sub.commandBufferCount = 1;
      post_sub.pCommandBuffers = &fs.cmd_post;
      post_sub.signalSemaphoreCount = 1;
      post_sub.pSignalSemaphores = &render_done_[index];

      VkPresentInfoKHR present{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
      present.waitSemaphoreCount = 1;
      present.pWaitSemaphores = &render_done_[index];
      present.swapchainCount = 1;
      present.pSwapchains = &swapchain_;
      present.pImageIndices = &index;
      {
        const auto ql0 = std::chrono::steady_clock::now();
        std::chrono::steady_clock::time_point sub_t0;
        VkResult post_sub_res = VK_SUCCESS;
        {
          std::lock_guard<std::mutex> lock(queue_mutex_);
          sub_t0 = std::chrono::steady_clock::now();
          post_sub_res = vkQueueSubmit(queue_, 1, &post_sub, fs.fence);
        }
        const auto sub_t1 = std::chrono::steady_clock::now();
        last_frame_timings_.queue_lock_ms += std::chrono::duration<double, std::milli>(sub_t0 - ql0).count();
        const double sub_ms = std::chrono::duration<double, std::milli>(sub_t1 - sub_t0).count();
        last_frame_timings_.submit_ms += sub_ms;
        last_submit_wait_ms_ += sub_ms;
        VK_TRY(post_sub_res, "vkQueueSubmit(metalfx-post)");

        const auto pql0 = std::chrono::steady_clock::now();
        std::chrono::steady_clock::time_point pres_t0;
        {
          std::lock_guard<std::mutex> lock(queue_mutex_);
          pres_t0 = std::chrono::steady_clock::now();
          result = vkQueuePresentKHR(queue_, &present);
        }
        const auto pres_t1 = std::chrono::steady_clock::now();
        last_frame_timings_.queue_lock_ms += std::chrono::duration<double, std::milli>(pres_t0 - pql0).count();
        const double pres_ms = std::chrono::duration<double, std::milli>(pres_t1 - pres_t0).count();
        last_frame_timings_.present_ms += pres_ms;
        last_submit_wait_ms_ += pres_ms;
      }
    }
    fs.submit_id = ++frames_submitted_;
  } else {
    record_scene(fs.cmd, swapchain_images_[index], swapchain_views_[index],
                 VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, constants,
                 do_capture ? capture_buffer_.buffer : VK_NULL_HANDLE, !capture_include_ui_,
                 VK_FORMAT_UNDEFINED, inspector_dst);
    if (inspector_dst != VK_NULL_HANDLE) fs.inspector_ready = true;
    if (frame_timing_) {
      fs.labels = mark_labels_;
      fs.mark_end = uint32_t(fs.labels.size()) + 1;
      vkCmdWriteTimestamp2(fs.cmd, VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT, fs.timestamps, fs.mark_end);
      fs.timed = true;
      timing_ = false;
      frame_timing_ = false;
    }
    vkEndCommandBuffer(fs.cmd);
    last_frame_timings_.draw_record_ms =
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - rec_t0).count();
    const VkPipelineStageFlags wait_stage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    submit.waitSemaphoreCount = 1;
    submit.pWaitSemaphores = &fs.image_ready;
    submit.pWaitDstStageMask = &wait_stage;
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &fs.cmd;
    submit.signalSemaphoreCount = 1;
    submit.pSignalSemaphores = &render_done_[index];
    {
      const auto ql0 = std::chrono::steady_clock::now();
      std::chrono::steady_clock::time_point sub_t0;
      VkResult sub_res = VK_SUCCESS;
      {
        std::lock_guard<std::mutex> lock(queue_mutex_);
        sub_t0 = std::chrono::steady_clock::now();
        sub_res = vkQueueSubmit(queue_, 1, &submit, fs.fence);
      }
      const auto sub_t1 = std::chrono::steady_clock::now();
      last_frame_timings_.queue_lock_ms += std::chrono::duration<double, std::milli>(sub_t0 - ql0).count();
      const double sub_ms = std::chrono::duration<double, std::milli>(sub_t1 - sub_t0).count();
      last_frame_timings_.submit_ms += sub_ms;
      last_submit_wait_ms_ += sub_ms;
      VK_TRY(sub_res, "vkQueueSubmit");
    }
    fs.submit_id = ++frames_submitted_;
    VkPresentInfoKHR present{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
    present.waitSemaphoreCount = 1;
    present.pWaitSemaphores = &render_done_[index];
    present.swapchainCount = 1;
    present.pSwapchains = &swapchain_;
    present.pImageIndices = &index;
    {
      const auto ql0 = std::chrono::steady_clock::now();
      std::chrono::steady_clock::time_point pres_t0;
      {
        std::lock_guard<std::mutex> lock(queue_mutex_);
        pres_t0 = std::chrono::steady_clock::now();
        result = vkQueuePresentKHR(queue_, &present);
      }
      const auto pres_t1 = std::chrono::steady_clock::now();
      last_frame_timings_.queue_lock_ms += std::chrono::duration<double, std::milli>(pres_t0 - ql0).count();
      const double pres_ms = std::chrono::duration<double, std::milli>(pres_t1 - pres_t0).count();
      last_frame_timings_.present_ms += pres_ms;
      last_submit_wait_ms_ += pres_ms;
    }
  }
  slot_ = (slot_ + 1) % frames_in_flight_;
  if (do_capture) {
    vkWaitForFences(device_, 1, &fs.fence, VK_TRUE, UINT64_MAX);
    if (fs.submit_id > frames_done_) frames_done_ = fs.submit_id;
    void* mapped = nullptr;
    if (vmaMapMemory(allocator_, capture_buffer_.allocation, &mapped) == VK_SUCCESS) {
      capture_w_ = swapchain_extent_.width;
      capture_h_ = swapchain_extent_.height;
      capture_rgba_.resize(size_t(cap_bytes));
      const auto* src = static_cast<const uint8_t*>(mapped);
      const bool bgra = color_format_ == VK_FORMAT_B8G8R8A8_UNORM || color_format_ == VK_FORMAT_B8G8R8A8_SRGB;
      const auto* src32 = reinterpret_cast<const uint32_t*>(src);
      auto* dst32 = reinterpret_cast<uint32_t*>(capture_rgba_.data());
      const size_t n_px = size_t(cap_bytes) >> 2;
      if (bgra) {
        for (size_t i = 0; i < n_px; ++i) {
          const uint32_t p = src32[i];
          dst32[i] = (p & 0x0000FF00u) | ((p & 0x000000FFu) << 16) | ((p >> 16) & 0x000000FFu) | 0xFF000000u;
        }
      } else {
        for (size_t i = 0; i < n_px; ++i) dst32[i] = src32[i] | 0xFF000000u;
      }
      vmaUnmapMemory(allocator_, capture_buffer_.allocation);
      capture_ready_ = true;
    }
    capture_requested_ = false;
  } else if (capture_requested_ && (!capture_supported_ || !capture_direct_fmt)) {
    // Fallback when swapchain does not support TRANSFER_SRC_BIT: render offscreen.
    wait_idle();  // render_offscreen rebuilds the targets the other frame may still use
    std::string cap_err;
    std::vector<uint8_t> saved_ui_items_guard;
    const auto saved_ui = ui_items_;
    if (!capture_include_ui_) ui_items_.clear();
    if (render_offscreen(constants, swapchain_extent_.width, swapchain_extent_.height, capture_rgba_, cap_err)) {
      const bool bgra = color_format_ == VK_FORMAT_B8G8R8A8_UNORM || color_format_ == VK_FORMAT_B8G8R8A8_SRGB;
      for (size_t i = 0; i < capture_rgba_.size(); i += 4) {
        if (bgra) std::swap(capture_rgba_[i + 0], capture_rgba_[i + 2]);
        capture_rgba_[i + 3] = 255;
      }
      capture_w_ = swapchain_extent_.width;
      capture_h_ = swapchain_extent_.height;
      capture_ready_ = true;
    }
    if (!capture_include_ui_) ui_items_ = saved_ui;
    capture_requested_ = false;
  }
  int cur_w = 0, cur_h = 0;
#ifdef __EMSCRIPTEN__
  {
    uint32_t cw = 0, ch = 0;
    shift_wgpu_get_canvas_size(&cw, &ch);
    cur_w = int(cw);
    cur_h = int(ch);
  }
#else
  SDL_GetWindowSizeInPixels(options_.window, &cur_w, &cur_h);
#endif
  if (result == VK_ERROR_SURFACE_LOST_KHR) {
    std::string surf_err;
    (void)recreate_surface(surf_err);
  } else if (should_mark_dirty_on_present(result, uint32_t(std::max(0, cur_w)), uint32_t(std::max(0, cur_h)),
                                          swapchain_extent_.width, swapchain_extent_.height)) {
    swapchain_dirty_ = true;
  } else if (result != VK_SUCCESS && result != VK_SUBOPTIMAL_KHR) {
    error = "vkQueuePresentKHR failed (" + std::to_string(int(result)) + ")";
    return false;
  }
  return true;
}


}  // namespace carview
