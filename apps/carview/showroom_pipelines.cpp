#include "showroom_internal.h"

#include "cars/shader_mods.h"
#include "cars/texture_mods.h"
#include "fh1data/native_cache.h"
#include "fh1data/xds.h"
#include "mali_diagnostics.h"
#include "texture_codec.h"
#include "contact_shadow_frag_spv.h"
#include "contact_shadow_vert_spv.h"
#include "mask_frag_spv.h"
#include "shadow_frag_spv.h"
#include "showroom_frag_spv.h"
#include "showroom_opaque_frag_spv.h"
#include "showroom_vert_spv.h"
#include "world_frag_spv.h"
#include "world_opaque_frag_spv.h"
#include "world_vert_spv.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <optional>

namespace carview {

namespace {

// Our studio: a dark floor, a soft grey wall gradient, a large overhead
// softbox and two side strips. Linear radiance.
std::array<float, 3> studio(float x, float y, float z) {
  const float len = std::sqrt(x * x + y * y + z * z);
  x /= len;
  y /= len;
  z /= len;
  float v;
  if (y < 0) {
    v = 0.05f + 0.06f * (1 + y);  // floor, lighter towards the horizon
  } else {
    v = 0.12f + 0.35f * y;
  }
  // Overhead softbox: |x| < 0.45, |z| < 0.7 in the projection on y = 1.
  if (y > 0.5f) {
    const float px = x / y, pz = z / y;
    if (std::fabs(px) < 0.45f && std::fabs(pz) < 0.75f) v = 4.0f;
  }
  // Side strips at either side, tall and thin.
  if (std::fabs(x) > 0.85f && y > -0.1f && y < 0.6f && std::fabs(z) < 0.35f) v = std::max(v, 2.0f);
  return {v, v * 0.98f, v * 0.95f};
}

}  // namespace

bool Showroom::prepare_texture_upload(const bake::Texture& source, bool srgb, uint32_t levels, uint32_t skip,
                                      bake::Texture& converted, std::string& error) const {
  const auto& base = source.levels[skip];
  const bool compressed = block_bytes(source.format) != 0;
  const TextureCodecMode codec_mode = texture_codec_mode();
  const bool color_bc = source.format == bake::TextureFormat::kBc1 ||
                        source.format == bake::TextureFormat::kBc2 ||
                        source.format == bake::TextureFormat::kBc3;
  // User-selected transcode target, gated by real device support; an
  // unsupported choice falls through to the Auto path below.
  const bool want_etc2 = codec_mode == TextureCodecMode::kEtc2 && color_bc &&
                         r_.etc2_compression_supported() &&
                         sampled_texture_supported(r_.physical_,
                                                   vk_format(bake::TextureFormat::kEtc2Rgba, srgb),
                                                   base.width, base.height, levels - skip);
  const bool want_astc = codec_mode == TextureCodecMode::kAstc && color_bc &&
                         r_.astc_compression_supported() &&
                         sampled_texture_supported(r_.physical_,
                                                   vk_format(bake::TextureFormat::kAstc4x4, srgb),
                                                   base.width, base.height, levels - skip);
  const bool force_software = compressed && (force_software_bcn_decode() ||
                                             codec_mode == TextureCodecMode::kRgba8);
  if (!want_etc2 && !want_astc &&
      sampled_texture_supported(r_.physical_, vk_format(source.format, srgb), base.width, base.height, levels - skip) &&
      (!compressed || (r_.bc_compression_supported() && !force_software))) {
    return true;
  }
  const bool color = srgb && source.format != bake::TextureFormat::kBc4 && source.format != bake::TextureFormat::kBc5;
#if defined(__ANDROID__)
  // BC4 samples as (r,0,0,1) and BC5 as (r,g,0,1), exactly like R8/RG8.
  // Keeping the decoded fallback compact cuts texture memory and bandwidth
  // by 4x/2x on Mali parts without BC support; swizzle is unchanged.
  const bake::TextureFormat decoded_format = want_etc2 ? bake::TextureFormat::kEtc2Rgba
                                             : want_astc ? bake::TextureFormat::kAstc4x4
                                             : source.format == bake::TextureFormat::kBc4
                                                 ? bake::TextureFormat::kR8
                                                 : source.format == bake::TextureFormat::kBc5
                                                       ? bake::TextureFormat::kRg8
                                                       : bake::TextureFormat::kRgba8;
#else
  const bake::TextureFormat decoded_format = bake::TextureFormat::kRgba8;
#endif
  const uint32_t decoded_channels = decoded_format == bake::TextureFormat::kR8    ? 1u
                                    : decoded_format == bake::TextureFormat::kRg8 ? 2u
                                                                                  : 4u;
  if (!compressed || !sampled_texture_supported(r_.physical_, vk_format(decoded_format, color),
                                                base.width, base.height, levels - skip)) {
    error = "texture " + source.name + ": no supported sampled image format";
    return false;
  }

  const bool diagnostics = r_.device_info().is_mali_proprietary && mali_diagnostics_enabled();
  const auto start = std::chrono::steady_clock::now();
  constexpr size_t cache_budget = 256u * 1024u * 1024u;
  constexpr size_t max_cached_texture = 16u * 1024u * 1024u;
  const bool block_target = want_etc2 || want_astc;
  if (block_target)
    mali_log("showroom transcode start %s %s %ux%u mips=%u", want_etc2 ? "ETC2" : "ASTC",
             source.name.c_str(), base.width, base.height, levels - skip);
  size_t decoded_bytes = 0;
  for (uint32_t i = skip; i < levels; ++i) {
    const auto& level = source.levels[i];
    decoded_bytes += block_target ? block_texture_bytes(level.width, level.height)
                                  : size_t(level.width) * level.height * decoded_channels;
  }

  std::optional<fh1::NativeCache> cache;
  std::string cache_key;
  uint64_t fingerprint = 0;
  std::vector<uint8_t> cached;
  bool cache_hit = false;
  const char* cache_dir = std::getenv("SHIFT_MALI_TEXTURE_CACHE");
  if ((r_.device_info().is_mali_proprietary || block_target) && cache_dir && *cache_dir &&
      decoded_bytes <= max_cached_texture) {
    cache.emplace(cache_dir);
    // Bump the version when output bytes or channel interpretation change.
    cache_key = std::string(want_etc2 ? "bc-etc2-v1/"
                            : want_astc ? "bc-astc4x4-v1/"
                            : decoded_channels == 4 ? "bc-rgba8-v1/" : "bc-compact-v2/") +
                std::to_string(uint32_t(source.format)) + '/' +
                std::to_string(base.width) + 'x' + std::to_string(base.height) + '/' +
                std::to_string(levels - skip) + (color ? "/srgb/" : "/unorm/");
    fingerprint = fh1::native_cache_hash64(source.swizzle, fh1::native_cache_hash64(cache_key));
    for (uint32_t i = skip; i < levels; ++i) {
      fingerprint = fh1::native_cache_hash64(source.levels[i].data, fingerprint);
    }
    cache_key += std::to_string(fingerprint);
    cache_hit = cache->get(fh1::NativeCacheKind::kTexture2Tier, cache_key, fingerprint, cached) &&
                cached.size() == decoded_bytes;
  }
  size_t cache_offset = 0;
  bake::Texture decoded;
  decoded.name = source.name;
  decoded.format = decoded_format;
  decoded.swizzle = source.swizzle;
  decoded.srgb = color;
  decoded.levels.reserve(levels - skip);
  for (uint32_t i = skip; i < levels; ++i) {
    const auto& level = source.levels[i];
    std::vector<uint8_t> pixels;
    if (cache_hit) {
      const size_t bytes = block_target ? block_texture_bytes(level.width, level.height)
                                        : size_t(level.width) * level.height * decoded_channels;
      const auto span = std::span(cached).subspan(cache_offset, bytes);
      pixels.assign(span.begin(), span.end());
      cache_offset += bytes;
    } else {
      fh1::RgbaImage image;
      if (!fh1::decode_linear_bc_level(fh1::XdsBlockFormat(uint32_t(source.format)), level.width,
                                       level.height, level.data, image)) {
        error = "texture " + source.name + ": invalid BC mip " + std::to_string(i);
        if (r_.device_info().is_mali_proprietary) mali_log("%s", error.c_str());
        return false;
      }
      if (want_etc2) {
        pixels = encode_etc2_rgba(image.rgba.data(), level.width, level.height);
      } else if (want_astc) {
        pixels = encode_astc_4x4(image.rgba.data(), level.width, level.height);
      } else if (decoded_channels == 4) {
        pixels = std::move(image.rgba);
      } else {
        pixels.resize(size_t(level.width) * level.height * decoded_channels);
        for (size_t px = 0, count = size_t(level.width) * level.height; px < count; ++px)
          for (uint32_t c = 0; c < decoded_channels; ++c)
            pixels[px * decoded_channels + c] = image.rgba[px * 4 + c];
      }
    }
    decoded.levels.push_back({level.width, level.height, std::move(pixels)});
  }
  if (cache && !cache_hit) {
    cached.clear();
    cached.reserve(decoded_bytes);
    for (const auto& level : decoded.levels) cached.insert(cached.end(), level.data.begin(), level.data.end());
    // Serialize writes when the scene and deferred upload workers share this cache.
    static std::mutex cache_write_mutex;
    std::lock_guard lock(cache_write_mutex);
    if (cache->put(fh1::NativeCacheKind::kTexture2Tier, cache_key, fingerprint, cached)) {
#if defined(__ANDROID__)
      // trim_to_budget recursively stats every cache entry.  Doing that on
      // every cold-cache miss serializes workers and turns first streaming
      // into an O(N^2) directory scan.  Trim in batches instead; the cache
      // may overshoot briefly, but the next batch still enforces the budget.
      static size_t writes_since_trim = 0;
      static size_t bytes_since_trim = 0;
      writes_since_trim += 1;
      bytes_since_trim += cached.size();
      if (writes_since_trim >= 32 || bytes_since_trim >= 16u * 1024u * 1024u) {
        cache->trim_to_budget(cache_budget);
        writes_since_trim = 0;
        bytes_since_trim = 0;
      }
#else
      cache->trim_to_budget(cache_budget);
#endif
    }
  }
  if (diagnostics) {
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    mali_log("%s VkFormat %d -> %d, %ux%u, %u mips, %zu bytes, %.3f ms, cache=%s", source.name.c_str(),
             int(vk_format(source.format, srgb)), int(vk_format(decoded.format, color)), base.width, base.height,
             levels - skip, decoded_bytes, ms, cache_hit ? "hit" : (cache ? "miss" : "off"));
  }
  converted = std::move(decoded);
  return true;
}

bool Showroom::create_texture_image(const bake::Texture& texture, bool srgb, uint32_t levels, GpuTexture& out,
                                    std::string& error, uint32_t skip) {
  if (skip >= levels) skip = levels ? levels - 1 : 0;
  const uint32_t kept = levels - skip;
  const VkFormat format = vk_format(texture.format, srgb);
  VkImageCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
  info.imageType = VK_IMAGE_TYPE_2D;
  info.format = format;
  info.extent = {texture.levels[skip].width, texture.levels[skip].height, 1};
  info.mipLevels = kept;
  info.arrayLayers = 1;
  info.samples = VK_SAMPLE_COUNT_1_BIT;
  info.tiling = VK_IMAGE_TILING_OPTIMAL;
  info.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
  VmaAllocationCreateInfo alloc{};
  alloc.usage = VMA_MEMORY_USAGE_AUTO;
  VmaAllocationInfo alloc_info{};
  VK_TRY(vmaCreateImage(r_.allocator_, &info, &alloc, &out.image, &out.allocation, &alloc_info),
         "vmaCreateImage");
  out.bytes = alloc_info.size;
  VkImageViewCreateInfo view{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
  view.image = out.image;
  view.viewType = VK_IMAGE_VIEW_TYPE_2D;
  view.format = format;
  view.components = {vk_swizzle(texture.swizzle[0]), vk_swizzle(texture.swizzle[1]),
                     vk_swizzle(texture.swizzle[2]), vk_swizzle(texture.swizzle[3])};
  view.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, kept, 0, 1};
  if (vkCreateImageView(r_.device_, &view, nullptr, &out.view) != VK_SUCCESS) {
    r_.destroy_image(out);
    error = "vkCreateImageView failed";
    return false;
  }
  return true;
}

bool Showroom::upload_texture(const bake::Texture* texture, bool srgb, GpuTexture& out,
                              std::string& error) {
  // Built-ins: 1x1 white or black.
  bake::Texture builtin;
  if (!texture) {
    builtin.format = bake::TextureFormat::kRgba8;
    builtin.levels.push_back({1, 1, {255, 255, 255, 255}});
    texture = &builtin;
  }
  // A mod's replacement texture (texture_mods.h), by content hash or name.
  bake::Texture replaced;
  if (texture != &builtin && cars::texture_mods::any()) {
    std::string why;
    if (cars::texture_mods::substitute(*texture, replaced, &why)) texture = &replaced;
    else if (!why.empty()) notes_.push_back("replacement texture " + why);
  }
  VkDeviceSize total = 0;
  uint32_t levels = texture_chain(*texture, total);
  if (!levels) {
    error = "texture " + texture->name + ": level 0 has the wrong size";
    return false;
  }
  uint32_t skip = modern::texture_levels_to_skip(texture->levels[0].width, texture->levels[0].height, levels,
                                                       texture_cap());
  bake::Texture converted;
  if (!prepare_texture_upload(*texture, srgb, levels, skip, converted, error)) return false;
  if (!converted.levels.empty()) {
    texture = &converted;
    srgb = converted.srgb;
    levels = uint32_t(converted.levels.size());
    skip = 0;
  }
  VkDeviceSize kept_bytes = 0;
  for (uint32_t i = skip; i < levels; ++i) kept_bytes += texture->levels[i].data.size();
  if (!create_texture_image(*texture, srgb, levels, out, error, skip)) return false;
  Renderer::Buffer staging;
  if (!r_.create_buffer(kept_bytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                        staging)) {
    r_.destroy_image(out);
    error = "texture staging buffer";
    return false;
  }
  uint8_t* mapped = nullptr;
  if (vmaMapMemory(r_.allocator_, staging.allocation, reinterpret_cast<void**>(&mapped)) != VK_SUCCESS) {
    r_.destroy_buffer(staging);
    r_.destroy_image(out);
    error = "texture staging map";
    return false;
  }
  VkDeviceSize offset = 0;
  for (uint32_t i = skip; i < levels; ++i) {
    std::memcpy(mapped + offset, texture->levels[i].data.data(), texture->levels[i].data.size());
    offset += texture->levels[i].data.size();
  }
  vmaUnmapMemory(r_.allocator_, staging.allocation);
  const bool ok = r_.submit_once(
      [&](VkCommandBuffer cmd) { record_texture_copy(cmd, staging.buffer, 0, *texture, levels, out.image, skip); });
  r_.destroy_buffer(staging);
  if (!ok) {
    error = "texture upload";
    return false;
  }
  return true;
}

bool Showroom::upload_textures_batch(const std::vector<TextureUploadItem>& items, std::string& error) {
  if (items.empty()) return true;
  bake::Texture builtin_white;
  builtin_white.format = bake::TextureFormat::kRgba8;
  builtin_white.levels.push_back({1, 1, {255, 255, 255, 255}});

  struct PreparedTex {
    bake::Texture owned_copy;
    bake::Texture converted;
    const bake::Texture* tex = nullptr;
    GpuTexture* dst = nullptr;
    uint32_t levels = 0;
    uint32_t skip = 0;
    VkDeviceSize offset = 0;
    VkDeviceSize bytes = 0;
  };
  std::vector<PreparedTex> prepared;
  prepared.reserve(items.size());
  VkDeviceSize total_bytes = 0;
  constexpr VkDeviceSize kAlign = 16;

  auto cleanup_all = [&]() {
    for (auto& p : prepared) {
      if (p.dst) r_.destroy_image(*p.dst);
    }
  };

  for (const auto& item : items) {
    if (!item.dst) continue;
    PreparedTex& p = prepared.emplace_back();
    p.dst = item.dst;
    const bake::Texture* src = item.texture ? item.texture : &builtin_white;
    bool srgb = item.srgb;
    if (src != &builtin_white && cars::texture_mods::any()) {
      std::string why;
      if (cars::texture_mods::substitute(*src, p.owned_copy, &why)) src = &p.owned_copy;
      else if (!why.empty()) notes_.push_back("replacement texture " + why);
    }
    VkDeviceSize total = 0;
    uint32_t levels = texture_chain(*src, total);
    uint32_t skip = levels ? modern::texture_levels_to_skip(src->levels[0].width, src->levels[0].height, levels,
                                                            texture_cap())
                           : 0;
    std::string local_err;
    if (levels && !prepare_texture_upload(*src, srgb, levels, skip, p.converted, error)) {
      cleanup_all();
      return false;
    }
    if (!p.converted.levels.empty()) {
      src = &p.converted;
      srgb = src->srgb;
      levels = uint32_t(src->levels.size());
      skip = 0;
    }
    if (!levels || !create_texture_image(*src, srgb, levels, *p.dst, local_err, skip)) {
      if (!item.fallback_white) {
        error = levels ? local_err : ("texture " + src->name + ": level 0 has the wrong size");
        cleanup_all();
        return false;
      }
      notes_.push_back(levels ? local_err : ("texture " + src->name + ": level 0 has the wrong size"));
      r_.destroy_image(*p.dst);
      src = &builtin_white;
      srgb = true;
      levels = 1;
      skip = 0;
      if (!create_texture_image(*src, srgb, levels, *p.dst, error, 0)) {
        cleanup_all();
        return false;
      }
    }
    VkDeviceSize kept_bytes = 0;
    for (uint32_t i = skip; i < levels; ++i) kept_bytes += src->levels[i].data.size();
    total_bytes = (total_bytes + kAlign - 1) & ~(kAlign - 1);
    p.tex = src;
    p.levels = levels;
    p.skip = skip;
    p.offset = total_bytes;
    p.bytes = kept_bytes;
    total_bytes += kept_bytes;
  }
  if (prepared.empty() || total_bytes == 0) return true;

  Renderer::Buffer staging;
  if (!r_.create_buffer(total_bytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, staging)) {
    cleanup_all();
    error = "batched texture staging buffer";
    return false;
  }
  uint8_t* mapped = nullptr;
  if (vmaMapMemory(r_.allocator_, staging.allocation, reinterpret_cast<void**>(&mapped)) != VK_SUCCESS) {
    r_.destroy_buffer(staging);
    cleanup_all();
    error = "batched texture staging map";
    return false;
  }
  for (const auto& p : prepared) {
    VkDeviceSize off = p.offset;
    for (uint32_t i = p.skip; i < p.levels; ++i) {
      std::memcpy(mapped + off, p.tex->levels[i].data.data(), p.tex->levels[i].data.size());
      off += p.tex->levels[i].data.size();
    }
  }
  vmaUnmapMemory(r_.allocator_, staging.allocation);

  const bool ok = r_.submit_once([&](VkCommandBuffer cmd) {
    std::vector<VkImageMemoryBarrier2> pre_barriers;
    std::vector<VkImageMemoryBarrier2> post_barriers;
    pre_barriers.reserve(prepared.size());
    post_barriers.reserve(prepared.size());
    for (const auto& p : prepared) {
      const uint32_t kept = p.levels - p.skip;
      VkImageMemoryBarrier2 pre{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
      pre.srcStageMask = VK_PIPELINE_STAGE_2_NONE;
      pre.dstStageMask = VK_PIPELINE_STAGE_2_COPY_BIT;
      pre.dstAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
      pre.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
      pre.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
      pre.srcQueueFamilyIndex = pre.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
      pre.image = p.dst->image;
      pre.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, kept, 0, 1};
      pre_barriers.push_back(pre);

      VkImageMemoryBarrier2 post = pre;
      post.srcStageMask = VK_PIPELINE_STAGE_2_COPY_BIT;
      post.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
      post.dstStageMask = VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
      post.dstAccessMask = VK_ACCESS_2_SHADER_SAMPLED_READ_BIT;
      post.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
      post.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
      post_barriers.push_back(post);
    }
    VkDependencyInfo pre_dep{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    pre_dep.imageMemoryBarrierCount = uint32_t(pre_barriers.size());
    pre_dep.pImageMemoryBarriers = pre_barriers.data();
    vkCmdPipelineBarrier2(cmd, &pre_dep);

    std::vector<VkBufferImageCopy> copies;
    for (const auto& p : prepared) {
      copies.clear();
      VkDeviceSize off = p.offset;
      for (uint32_t i = p.skip; i < p.levels; ++i) {
        const auto& lvl = p.tex->levels[i];
        VkBufferImageCopy c{};
        c.bufferOffset = off;
        c.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, i - p.skip, 0, 1};
        c.imageExtent = {lvl.width, lvl.height, 1};
        copies.push_back(c);
        off += lvl.data.size();
      }
      vkCmdCopyBufferToImage(cmd, staging.buffer, p.dst->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                             uint32_t(copies.size()), copies.data());
    }

    VkDependencyInfo post_dep{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    post_dep.imageMemoryBarrierCount = uint32_t(post_barriers.size());
    post_dep.pImageMemoryBarriers = post_barriers.data();
    vkCmdPipelineBarrier2(cmd, &post_dep);
  });
  r_.destroy_buffer(staging);
  if (!ok) {
    cleanup_all();
    error = "batched texture upload";
    return false;
  }
  return true;
}

bool Showroom::upload_environment(std::string& error) {
  uint32_t kSize = 64, kLevels = 7;
  std::vector<std::vector<std::vector<std::array<float, 3>>>> faces;
  bool loaded_xpr = false;
  if (!guest_ && !env_xpr_path_.empty() && std::filesystem::exists(env_xpr_path_)) {
    if (FILE* f = std::fopen(env_xpr_path_.string().c_str(), "rb")) {
      std::fseek(f, 0, SEEK_END);
      const long sz = std::ftell(f);
      if (sz > 0) {
        std::vector<uint8_t> raw(static_cast<size_t>(sz));
        std::fseek(f, 0, SEEK_SET);
        if (std::fread(raw.data(), 1, raw.size(), f) == raw.size()) {
          fh1::XprCubemap xpr;
          std::string xerr;
          if (fh1::decode_xpr_cubemap(raw, xpr, &xerr) && xpr.size > 0 && (xpr.size & (xpr.size - 1)) == 0) {
            kSize = xpr.size;
            kLevels = 1;
            for (uint32_t s = kSize; s > 1; s >>= 1) ++kLevels;
            faces.resize(kLevels);
            faces[0].resize(6);
            for (uint32_t face = 0; face < 6; ++face) faces[0][face] = std::move(xpr.faces[face]);
            loaded_xpr = true;
          }
        }
      }
      std::fclose(f);
    }
  }
  if (!loaded_xpr) {
    faces.resize(kLevels);
    // Level 0 from the studio function, then 2x2 box filters per face.
    for (uint32_t face = 0; face < 6; ++face) {
      std::vector<std::array<float, 3>> texels(size_t(kSize) * kSize);
      for (uint32_t y = 0; y < kSize; ++y)
        for (uint32_t x = 0; x < kSize; ++x) {
          const float u = (float(x) + 0.5f) / kSize * 2 - 1, v = (float(y) + 0.5f) / kSize * 2 - 1;
          // Vulkan cube face orientation (+X, -X, +Y, -Y, +Z, -Z).
          float d[3];
          switch (face) {
            case 0: d[0] = 1; d[1] = -v; d[2] = -u; break;
            case 1: d[0] = -1; d[1] = -v; d[2] = u; break;
            case 2: d[0] = u; d[1] = 1; d[2] = v; break;
            case 3: d[0] = u; d[1] = -1; d[2] = -v; break;
            case 4: d[0] = u; d[1] = -v; d[2] = 1; break;
            default: d[0] = -u; d[1] = -v; d[2] = -1; break;
          }
          texels[size_t(y) * kSize + x] = studio(d[0], d[1], d[2]);
        }
      faces[0].push_back(std::move(texels));
    }
  }
  for (uint32_t level = 1; level < kLevels; ++level) {
    const uint32_t s = kSize >> level, p = s * 2;
    for (uint32_t face = 0; face < 6; ++face) {
      const auto& prev = faces[level - 1][face];
      std::vector<std::array<float, 3>> texels(size_t(s) * s);
      for (uint32_t y = 0; y < s; ++y)
        for (uint32_t x = 0; x < s; ++x)
          for (int c = 0; c < 3; ++c)
            texels[size_t(y) * s + x][size_t(c)] =
                0.25f * (prev[(2 * y) * p + 2 * x][size_t(c)] + prev[(2 * y) * p + 2 * x + 1][size_t(c)] +
                         prev[(2 * y + 1) * p + 2 * x][size_t(c)] +
                         prev[(2 * y + 1) * p + 2 * x + 1][size_t(c)]);
      faces[level].push_back(std::move(texels));
    }
  }
  std::vector<uint16_t> halfs;
  std::vector<VkBufferImageCopy> copies;
  for (uint32_t level = 0; level < kLevels; ++level)
    for (uint32_t face = 0; face < 6; ++face) {
      VkBufferImageCopy copy{};
      copy.bufferOffset = halfs.size() * 2;
      copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, level, face, 1};
      copy.imageExtent = {kSize >> level, kSize >> level, 1};
      copies.push_back(copy);
      for (const auto& t : faces[level][face]) {
        halfs.push_back(to_half(t[0]));
        halfs.push_back(to_half(t[1]));
        halfs.push_back(to_half(t[2]));
        halfs.push_back(to_half(1));
      }
    }
  const VkFormat format = VK_FORMAT_R16G16B16A16_SFLOAT;
  if (!sampled_texture_supported(r_.physical_, format, kSize, kSize, kLevels, VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT, 6)) {
    error = "unsupported showroom cubemap format";
    return false;
  }
  VkImageCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
  info.flags = VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT;
  info.imageType = VK_IMAGE_TYPE_2D;
  info.format = format;
  info.extent = {kSize, kSize, 1};
  info.mipLevels = kLevels;
  info.arrayLayers = 6;
  info.samples = VK_SAMPLE_COUNT_1_BIT;
  info.tiling = VK_IMAGE_TILING_OPTIMAL;
  info.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
  VmaAllocationCreateInfo alloc{};
  alloc.usage = VMA_MEMORY_USAGE_AUTO;
  VmaAllocationInfo alloc_info{};
  VK_TRY(vmaCreateImage(r_.allocator_, &info, &alloc, &environment_.image, &environment_.allocation, &alloc_info),
         "vmaCreateImage (cube)");
  environment_.bytes = alloc_info.size;
  VkImageViewCreateInfo view{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
  view.image = environment_.image;
  view.viewType = VK_IMAGE_VIEW_TYPE_CUBE;
  view.format = format;
  view.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, kLevels, 0, 6};
  if (vkCreateImageView(r_.device_, &view, nullptr, &environment_.view) != VK_SUCCESS) {
    r_.destroy_image(environment_);
    error = "vkCreateImageView (cube)";
    return false;
  }
  Renderer::Buffer staging;
  const VkDeviceSize bytes = halfs.size() * 2;
  if (!r_.create_buffer(bytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                        staging)) {
    error = "environment staging buffer";
    return false;
  }
  void* mapped = nullptr;
  if (vmaMapMemory(r_.allocator_, staging.allocation, &mapped) != VK_SUCCESS) {
    r_.destroy_buffer(staging);
    error = "environment staging map";
    return false;
  }
  std::memcpy(mapped, halfs.data(), size_t(bytes));
  vmaUnmapMemory(r_.allocator_, staging.allocation);
  const bool ok = r_.submit_once([&](VkCommandBuffer cmd) {
    VkImageMemoryBarrier2 b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
    b.dstStageMask = VK_PIPELINE_STAGE_2_COPY_BIT;
    b.dstAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
    b.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    b.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = environment_.image;
    b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, kLevels, 0, 6};
    VkDependencyInfo dep{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    dep.imageMemoryBarrierCount = 1;
    dep.pImageMemoryBarriers = &b;
    vkCmdPipelineBarrier2(cmd, &dep);
    vkCmdCopyBufferToImage(cmd, staging.buffer, environment_.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                           uint32_t(copies.size()), copies.data());
    b.srcStageMask = VK_PIPELINE_STAGE_2_COPY_BIT;
    b.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
    b.dstStageMask = VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
    b.dstAccessMask = VK_ACCESS_2_SHADER_SAMPLED_READ_BIT;
    b.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    b.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    vkCmdPipelineBarrier2(cmd, &dep);
  });
  r_.destroy_buffer(staging);
  if (!ok) error = "environment upload";
  return ok;
}

bool Showroom::create_pipelines(std::string& error) {
  // Set 0: frame UBO, dynamic/active environment cube, sun shadow map (PCF compare), headlight cookie,
  // headlights UBO, mirror map, car instances SSBO (6), static studio cube (7, staticcarcubemap.xpr),
  // shared dirt pattern (8), dirt mask (9), cracked glass (10), and raw D32 shadow depth (11, PCSS blocker search).
  const VkDescriptorSetLayoutBinding frame_bindings[12] = {
      {0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
       nullptr},
      {1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
      {2, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
      {3, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
      {4, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
      {5, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
      {6, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
      {7, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
      {8, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
      {9, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
      {10, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
      {11, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr}};
  VkDescriptorSetLayoutCreateInfo set{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
  if (!frame_layout_) {
    set.bindingCount = 12;
    set.pBindings = frame_bindings;
    VK_TRY(vkCreateDescriptorSetLayout(r_.device_, &set, nullptr, &frame_layout_), "frame set layout");
  }
  VkDescriptorSetLayoutBinding material_bindings[5];
  for (uint32_t i = 0; i < 5; ++i)
    material_bindings[i] = {i, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT,
                            nullptr};
  if (!material_layout_) {
    set.bindingCount = 5;
    set.pBindings = material_bindings;
    VK_TRY(vkCreateDescriptorSetLayout(r_.device_, &set, nullptr, &material_layout_),
           "material set layout");
  }
  VkDescriptorSetLayoutBinding world_material_bindings[8];
  for (uint32_t i = 0; i < 8; ++i)
    world_material_bindings[i] = {i, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT,
                                  nullptr};
  if (!world_material_layout_) {
    set.bindingCount = 8;
    set.pBindings = world_material_bindings;
    VK_TRY(vkCreateDescriptorSetLayout(r_.device_, &set, nullptr, &world_material_layout_),
           "world material set layout");
  }
  const VkDescriptorSetLayout layouts[2] = {frame_layout_, material_layout_};
  VkPushConstantRange push{VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0,
                           sizeof(ShowroomPush)};
  VkPipelineLayoutCreateInfo layout{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
  layout.setLayoutCount = 2;
  layout.pSetLayouts = layouts;
  layout.pushConstantRangeCount = 1;
  layout.pPushConstantRanges = &push;
  if (!pipeline_layout_) {
    VK_TRY(vkCreatePipelineLayout(r_.device_, &layout, nullptr, &pipeline_layout_), "pipeline layout");
  }
  if (guest_) {
    // Guest cars are always rendered via the host Showroom's pipelines (instanced
    // record_all_instances / record_instance_offscreen); they only need the shared
    // material descriptor set layout and compatible pipeline layout.
    return true;
  }
  const VkDescriptorSetLayout world_layouts[2] = {frame_layout_, world_material_layout_};
  layout.pSetLayouts = world_layouts;
  if (!world_pipeline_layout_) {
    VK_TRY(vkCreatePipelineLayout(r_.device_, &layout, nullptr, &world_pipeline_layout_), "world pipeline layout");
  }

  // A mod's override (shader_mods.h) replaces a built-in shader of the same name.
  std::vector<std::vector<uint32_t>> override_code;
  auto make_module = [&](const uint32_t* code, size_t bytes, VkShaderModule& module, const char* name = nullptr) {
    if (name)
      if (auto o = cars::shader_mods::registry().find(name)) {
        override_code.push_back(std::move(*o));
        code = override_code.back().data();
        bytes = override_code.back().size() * sizeof(uint32_t);
        notes_.push_back(std::string("shader override: ") + name);
      }
    VkShaderModuleCreateInfo info{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    info.codeSize = bytes;
    info.pCode = code;
    return vkCreateShaderModule(r_.device_, &info, nullptr, &module);
  };
  VkShaderModule vert = VK_NULL_HANDLE, frag = VK_NULL_HANDLE, frag_opaque = VK_NULL_HANDLE, mask = VK_NULL_HANDLE;
  VK_TRY(make_module(kShowroom_vert_spv, sizeof(kShowroom_vert_spv), vert, "showroom.vert"), "showroom.vert");
  VK_TRY(make_module(kShowroom_frag_spv, sizeof(kShowroom_frag_spv), frag, "showroom.frag"), "showroom.frag");
  VK_TRY(make_module(kShowroom_opaque_frag_spv, sizeof(kShowroom_opaque_frag_spv), frag_opaque, "showroom_opaque.frag"),
         "showroom_opaque.frag");
  VK_TRY(make_module(kMask_frag_spv, sizeof(kMask_frag_spv), mask, "mask.frag"), "mask.frag");

  static_assert(sizeof(bake::Vertex) == 32);
  VkVertexInputBindingDescription binding{0, sizeof(bake::Vertex), VK_VERTEX_INPUT_RATE_VERTEX};
  const VkVertexInputAttributeDescription attributes[5] = {
      {0, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(bake::Vertex, position)},
      {1, 0, VK_FORMAT_R16G16B16A16_SNORM, offsetof(bake::Vertex, frame)},
      {2, 0, VK_FORMAT_R16G16_UNORM, offsetof(bake::Vertex, uv0)},
      {3, 0, VK_FORMAT_R16G16_UNORM, offsetof(bake::Vertex, uv1)},
      {4, 0, VK_FORMAT_R8G8B8A8_UNORM, offsetof(bake::Vertex, lighting)}};
  VkPipelineVertexInputStateCreateInfo vertex_input{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
  vertex_input.vertexBindingDescriptionCount = 1;
  vertex_input.pVertexBindingDescriptions = &binding;
  vertex_input.vertexAttributeDescriptionCount = 5;
  vertex_input.pVertexAttributeDescriptions = attributes;
  VkPipelineInputAssemblyStateCreateInfo assembly{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
  assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
  VkPipelineViewportStateCreateInfo viewport{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
  viewport.viewportCount = 1;
  viewport.scissorCount = 1;
  VkPipelineRasterizationStateCreateInfo raster{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
  raster.polygonMode = VK_POLYGON_MODE_FILL;
  // Both sides: the shader faces the normal towards the eye.
  raster.cullMode = VK_CULL_MODE_NONE;
  raster.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
  raster.lineWidth = 1.0f;
  const VkDynamicState dynamic_states[2] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
  VkPipelineDynamicStateCreateInfo dynamic{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
  dynamic.dynamicStateCount = 2;
  dynamic.pDynamicStates = dynamic_states;
  const VkDynamicState blend_const_states[3] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR,
                                                VK_DYNAMIC_STATE_BLEND_CONSTANTS};
  VkPipelineDynamicStateCreateInfo dynamic_blend_const{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
  dynamic_blend_const.dynamicStateCount = 3;
  dynamic_blend_const.pDynamicStates = blend_const_states;

  // Specialization constants for showroom.frag / world.frag / world.vert:
  //   0: kLinearOut      1: kReverseZ         2: kMobileFast
  //   3: kEnablePcss     4: kEnableHexTiling  5: kEnableCarDetail  6: kEnvProbe
  //   7: kWorldPassMode (0=opaque, 1=dither_opaque, 2=coverage, 3=alpha/water, 4=billboard)
  //   8: kThreeCascades  9: kEnableSsr
  //  10: kCarPassMode (0=player/full, 1=instanced_opaque, 2=glass_mul, 3=glass_add, 4=glass_blend)
  //  11: kDriveMode (true for instanced drive cars & env probe; false for player/glass so Autoshow works)
  //  12: kWorldDayOnly (true strips headlight/point-light/hub-room branches for daytime world passes)
  // Dead-code eliminates PCSS, Hex-Tiling, Car Detail, unused pass branches, 3-cascade shadows,
  // SSR gloss, MFD/damage/dirt/finishes on instanced cars, and lighting on glass_mul in QCC / Turnip IR3 / Metal AIR.
  const auto& gs = r_.graphics_settings();
#ifdef __ANDROID__
  // Enable kMobileFast dead-code elimination on Android low AND retail (non-PCSS) presets so
  // Adreno QCC/Turnip IR3 strips unused PCSS/hex/wheel-blur loops and maximizes wave occupancy.
  const VkBool32 mobile_fast = (low_memory_mode_ || gs.shadow_pcss == modern::ShadowPcss::kOff) ? VK_TRUE : VK_FALSE;
#else
  const VkBool32 mobile_fast = VK_FALSE;
#endif
  const VkBool32 enable_pcss = (gs.shadow_pcss != modern::ShadowPcss::kOff) ? VK_TRUE : VK_FALSE;
  const VkBool32 enable_hex = gs.hex_tiling ? VK_TRUE : VK_FALSE;
  const VkBool32 enable_car_detail = gs.car_detail ? VK_TRUE : VK_FALSE;
  const VkBool32 three_cascades = (r_.shadow_cascades_ >= 3u) ? VK_TRUE : VK_FALSE;
  const VkBool32 enable_ssr = (gs.ssr != modern::SsrQuality::kOff) ? VK_TRUE : VK_FALSE;
  struct SpecData {
    VkBool32 linear_out;
    VkBool32 reverse_z;
    VkBool32 mobile_fast;
    VkBool32 enable_pcss;
    VkBool32 enable_hex;
    VkBool32 enable_car_detail;
    VkBool32 env_probe;
    int32_t world_pass_mode;
    VkBool32 three_cascades;
    VkBool32 enable_ssr;
    int32_t car_pass_mode;
    VkBool32 drive_mode;
    VkBool32 world_day_only;
  };
  const VkSpecializationMapEntry vert_spec_entries[2] = {
      {1, offsetof(SpecData, reverse_z), sizeof(VkBool32)},
      {7, offsetof(SpecData, world_pass_mode), sizeof(int32_t)},
  };
  const VkSpecializationMapEntry car_vert_spec_entries[1] = {
      {10, offsetof(SpecData, car_pass_mode), sizeof(int32_t)},
  };
  const VkSpecializationMapEntry world_spec_entries[9] = {
      {0, offsetof(SpecData, linear_out), sizeof(VkBool32)},
      {2, offsetof(SpecData, mobile_fast), sizeof(VkBool32)},
      {3, offsetof(SpecData, enable_pcss), sizeof(VkBool32)},
      {4, offsetof(SpecData, enable_hex), sizeof(VkBool32)},
      {6, offsetof(SpecData, env_probe), sizeof(VkBool32)},
      {7, offsetof(SpecData, world_pass_mode), sizeof(int32_t)},
      {8, offsetof(SpecData, three_cascades), sizeof(VkBool32)},
      {9, offsetof(SpecData, enable_ssr), sizeof(VkBool32)},
      {12, offsetof(SpecData, world_day_only), sizeof(VkBool32)},
  };
  const VkSpecializationMapEntry car_spec_entries[10] = {
      {0, offsetof(SpecData, linear_out), sizeof(VkBool32)},
      {2, offsetof(SpecData, mobile_fast), sizeof(VkBool32)},
      {3, offsetof(SpecData, enable_pcss), sizeof(VkBool32)},
      {5, offsetof(SpecData, enable_car_detail), sizeof(VkBool32)},
      {6, offsetof(SpecData, env_probe), sizeof(VkBool32)},
      {8, offsetof(SpecData, three_cascades), sizeof(VkBool32)},
      {9, offsetof(SpecData, enable_ssr), sizeof(VkBool32)},
      {10, offsetof(SpecData, car_pass_mode), sizeof(int32_t)},
      {11, offsetof(SpecData, drive_mode), sizeof(VkBool32)},
      {12, offsetof(SpecData, world_day_only), sizeof(VkBool32)},
  };
  auto make_spec_data = [&](bool env_p, int32_t wmode, int32_t cmode = 0, bool dmode = false,
                            bool day_only = false, bool car_clean = false) -> SpecData {
    return {r_.post() ? VK_TRUE : VK_FALSE,
            r_.reverse_z() ? VK_TRUE : VK_FALSE,
            mobile_fast,
            car_clean ? VK_TRUE : (env_p ? VK_FALSE : enable_pcss),
            env_p ? VK_FALSE : enable_hex,
            env_p ? VK_FALSE : enable_car_detail,
            env_p ? VK_TRUE : VK_FALSE,
            wmode,
            three_cascades,
            env_p ? VK_FALSE : enable_ssr,
            cmode,
            dmode ? VK_TRUE : VK_FALSE,
            day_only ? VK_TRUE : VK_FALSE};
  };
  const SpecData spec_data_modes[10] = {
      make_spec_data(false, 0, 0, false, false),  // 0: opaque (night/all)
      make_spec_data(false, 1, 0, false, false),  // 1: dither_opaque (night/all)
      make_spec_data(false, 2, 0, false, false),  // 2: coverage (night/all)
      make_spec_data(false, 3, 0, false, false),  // 3: water/all
      make_spec_data(false, 4, 0, false, true),   // 4: billboard fast path
      make_spec_data(false, 0, 0, false, true),   // 5: opaque day-only
      make_spec_data(false, 1, 0, false, true),   // 6: dither_opaque day-only
      make_spec_data(false, 2, 0, false, true),   // 7: coverage day-only
      make_spec_data(false, 5, 0, false, false),  // 8: alpha/additive without sky/water
      make_spec_data(false, 5, 0, false, true),   // 9: alpha/additive day-only
  };
  const SpecData env_spec_data_modes[4] = {
      make_spec_data(true, 0, 0, true),
      make_spec_data(true, 1, 0, true),
      make_spec_data(true, 2, 0, true),
      make_spec_data(true, 3, 0, true),
  };
  const SpecData car_spec_data_modes[10] = {
      make_spec_data(false, 3, 0, false, false, false),  // 0: player/full opaque & cutout
      make_spec_data(false, 3, 1, true, false, false),   // 1: instanced AI/traffic opaque (night/all)
      make_spec_data(false, 3, 2, false, false, false),  // 2: glass_mul (lamp lens transmittance only)
      make_spec_data(false, 3, 3, false, false, false),  // 3: glass_add (lamp cover reflection only)
      make_spec_data(false, 3, 4, false, false, false),  // 4: glass_blend (windows, defrost lines, blur rims)
      make_spec_data(false, 3, 5, true, false, false),   // 5: player drive exterior opaque (night/all)
      make_spec_data(false, 3, 1, true, true, false),    // 6: instanced AI/traffic opaque (day-only)
      make_spec_data(false, 3, 5, true, true, false),    // 7: player drive exterior opaque (day-only)
      make_spec_data(false, 3, 5, true, true, true),     // 8: player drive exterior opaque (day-only + clean)
      make_spec_data(false, 3, 5, true, false, true),    // 9: player drive exterior opaque (night/braking + clean)
  };
  const SpecData world_vert_data[3] = {
      make_spec_data(false, 0),  // 0: main world.vert
      make_spec_data(false, 1),  // 1: shadow_opaque world.vert
      make_spec_data(false, 2),  // 2: shadow_cutout world.vert
  };
  const SpecData car_vert_data[3] = {
      make_spec_data(false, 0, 0),  // 0: full showroom.vert
      make_spec_data(false, 0, 1),  // 1: shadow_car showroom.vert
      make_spec_data(false, 0, 2),  // 2: lean mobile instanced showroom.vert
  };
  const VkSpecializationInfo vert_spec{uint32_t(std::size(vert_spec_entries)), vert_spec_entries, sizeof(SpecData),
                                       &world_vert_data[0]};
  const VkSpecializationInfo world_vert_shadow_op_spec{uint32_t(std::size(vert_spec_entries)), vert_spec_entries,
                                                       sizeof(SpecData), &world_vert_data[1]};
  const VkSpecializationInfo world_vert_shadow_cut_spec{uint32_t(std::size(vert_spec_entries)), vert_spec_entries,
                                                        sizeof(SpecData), &world_vert_data[2]};
  const VkSpecializationInfo car_vert_shadow_spec{uint32_t(std::size(car_vert_spec_entries)), car_vert_spec_entries,
                                                  sizeof(SpecData), &car_vert_data[1]};
  const VkSpecializationInfo car_vert_inst_spec{uint32_t(std::size(car_vert_spec_entries)), car_vert_spec_entries,
                                                sizeof(SpecData), &car_vert_data[2]};
  VkSpecializationInfo spec_modes[10];
  VkSpecializationInfo env_world_spec_modes[4];
  VkSpecializationInfo car_spec_modes[10];
  for (int m = 0; m < 10; ++m) {
    spec_modes[m] = {uint32_t(std::size(world_spec_entries)), world_spec_entries, sizeof(SpecData),
                     &spec_data_modes[m]};
  }
  for (int m = 0; m < 4; ++m) {
    env_world_spec_modes[m] = {uint32_t(std::size(world_spec_entries)), world_spec_entries, sizeof(SpecData),
                               &env_spec_data_modes[m]};
  }
  const VkSpecializationInfo env_car_spec{uint32_t(std::size(car_spec_entries)), car_spec_entries, sizeof(SpecData),
                                          &env_spec_data_modes[3]};
  for (int c = 0; c < 10; ++c) {
    car_spec_modes[c] = {uint32_t(std::size(car_spec_entries)), car_spec_entries, sizeof(SpecData),
                         &car_spec_data_modes[c]};
  }
  // The world's pipelines take a depth bias per draw (decals and road
  // paint over the surface they lie on; the rest 0).
  VkPipelineRasterizationStateCreateInfo raster_bias = raster;
  raster_bias.depthBiasEnable = VK_TRUE;
  const VkDynamicState bias_states[3] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR,
                                         VK_DYNAMIC_STATE_DEPTH_BIAS};
  VkPipelineDynamicStateCreateInfo dynamic_bias{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
  dynamic_bias.dynamicStateCount = 3;
  dynamic_bias.pDynamicStates = bias_states;
  const VkDynamicState vrs_states[3] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR,
                                        VK_DYNAMIC_STATE_FRAGMENT_SHADING_RATE_KHR};
  VkPipelineDynamicStateCreateInfo dynamic_vrs{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
  dynamic_vrs.dynamicStateCount = 3;
  dynamic_vrs.pDynamicStates = vrs_states;
  const VkDynamicState vrs_bias_states[4] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR,
                                             VK_DYNAMIC_STATE_DEPTH_BIAS, VK_DYNAMIC_STATE_FRAGMENT_SHADING_RATE_KHR};
  VkPipelineDynamicStateCreateInfo dynamic_bias_vrs{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
  dynamic_bias_vrs.dynamicStateCount = 4;
  dynamic_bias_vrs.pDynamicStates = vrs_bias_states;
  std::vector<std::function<VkResult(VkPipelineCache)>> tasks;
  tasks.reserve(24);
  auto queue_build = [&](VkShaderModule fragment, VkFormat color_format, VkSampleCountFlagBits samples,
                         bool depth_attachment, bool depth_write, int blend_mode, VkPipeline& out,
                         VkShaderModule vertex = VK_NULL_HANDLE,
                         const VkPipelineVertexInputStateCreateInfo* input = nullptr, bool coverage = false,
                         VkPipelineLayout pipe_layout = VK_NULL_HANDLE,
                         VkCullModeFlags cull_mode = VK_CULL_MODE_NONE, bool depth_equal = false,
                         bool color_out = true, bool is_env_probe = false, int world_pass_mode = 3,
                         int car_pass_mode = 0) {
    VkPipeline* dst = &out;
    tasks.emplace_back([&, fragment, color_format, samples, depth_attachment, depth_write, blend_mode, dst, vertex,
                        input, coverage, pipe_layout, cull_mode, depth_equal,
                        color_out, is_env_probe, world_pass_mode, car_pass_mode](VkPipelineCache cache) -> VkResult {
      const int wm = is_env_probe ? std::clamp(world_pass_mode, 0, 3) : std::clamp(world_pass_mode, 0, 9);
      const int cm = std::clamp(car_pass_mode, 0, 9);
      const VkSpecializationInfo* frag_spec =
          vertex ? (is_env_probe ? &env_world_spec_modes[wm] : &spec_modes[wm])
                 : (is_env_probe ? &env_car_spec : &car_spec_modes[cm]);
      const VkSpecializationInfo* v_spec =
          vertex ? &vert_spec
                 : ((mobile_fast == VK_TRUE && (cm == 1 || cm == 6)) ? &car_vert_inst_spec : nullptr);
      const VkPipelineShaderStageCreateInfo stages[2] = {
          {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_VERTEX_BIT,
           vertex ? vertex : vert, "main", v_spec},
          {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_FRAGMENT_BIT,
           fragment, "main", fragment == mask ? nullptr : frag_spec}};
      VkPipelineRasterizationStateCreateInfo rstate = vertex ? raster_bias : raster;
      rstate.cullMode = cull_mode;
      if (vertex) rstate.frontFace = VK_FRONT_FACE_CLOCKWISE;  // world_transform_ flips det = -1
      VkPipelineMultisampleStateCreateInfo multisample{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
      multisample.rasterizationSamples = samples;
      multisample.alphaToCoverageEnable = coverage && samples != VK_SAMPLE_COUNT_1_BIT;
      VkPipelineDepthStencilStateCreateInfo depth{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
      depth.depthTestEnable = depth_attachment;
      depth.depthWriteEnable = depth_write;
      depth.depthCompareOp =
          depth_equal ? VK_COMPARE_OP_EQUAL
                      : (r_.reverse_z() ? VK_COMPARE_OP_GREATER_OR_EQUAL : VK_COMPARE_OP_LESS_OR_EQUAL);
      VkPipelineColorBlendAttachmentState attachment{};
      attachment.colorWriteMask = (coverage && r_.post())
                                      ? (VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT)
                                      : (VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                                         VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT);
      if (blend_mode == 1 || blend_mode == 4) {
        // Premultiplied colour over what is behind; blend_mode == 4 (water) also writes surface gloss alpha for SSR.
        attachment.blendEnable = VK_TRUE;
        attachment.srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
        attachment.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        attachment.colorBlendOp = VK_BLEND_OP_ADD;
        attachment.srcAlphaBlendFactor = (blend_mode == 4) ? VK_BLEND_FACTOR_ONE : VK_BLEND_FACTOR_ZERO;
        attachment.dstAlphaBlendFactor =
            (blend_mode == 4) ? VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA : VK_BLEND_FACTOR_ONE;
        attachment.alphaBlendOp = VK_BLEND_OP_ADD;
      } else if (blend_mode == 2) {
        // Multiply blend (dst = src * dst): FH1 detail_glass_* Pass 1 & under-car contact shadow.
        attachment.blendEnable = VK_TRUE;
        attachment.srcColorBlendFactor = VK_BLEND_FACTOR_ZERO;
        attachment.dstColorBlendFactor = VK_BLEND_FACTOR_SRC_COLOR;
        attachment.colorBlendOp = VK_BLEND_OP_ADD;
        attachment.srcAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
        attachment.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
        attachment.alphaBlendOp = VK_BLEND_OP_ADD;
      } else if (blend_mode == 3) {
        // Additive blend (dst = src + dst): FH1 detail_glass_* Pass 2 reflection + sun glint.
        attachment.blendEnable = VK_TRUE;
        attachment.srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
        attachment.dstColorBlendFactor = VK_BLEND_FACTOR_ONE;
        attachment.colorBlendOp = VK_BLEND_OP_ADD;
        attachment.srcAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
        attachment.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
        attachment.alphaBlendOp = VK_BLEND_OP_ADD;
      } else if (blend_mode == 5) {
        // Constant-alpha fade blend (smooth traffic spawn/despawn fade-in/out without shader edits).
        attachment.blendEnable = VK_TRUE;
        attachment.srcColorBlendFactor = VK_BLEND_FACTOR_CONSTANT_ALPHA;
        attachment.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_ALPHA;
        attachment.colorBlendOp = VK_BLEND_OP_ADD;
        attachment.srcAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
        attachment.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
        attachment.alphaBlendOp = VK_BLEND_OP_ADD;
      }
      VkPipelineColorBlendStateCreateInfo blend{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
      blend.attachmentCount = color_out ? 1u : 0u;
      blend.pAttachments = color_out ? &attachment : nullptr;
      const VkFormat cf = color_format;
      VkPipelineRenderingCreateInfo rendering{VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
      rendering.colorAttachmentCount = color_out ? 1u : 0u;
      rendering.pColorAttachmentFormats = color_out ? &cf : nullptr;
      rendering.depthAttachmentFormat = depth_attachment ? r_.depth_format_ : VK_FORMAT_UNDEFINED;
      VkGraphicsPipelineCreateInfo info{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
      info.pNext = &rendering;
      info.stageCount = fragment ? 2u : 1u;
      info.pStages = stages;
      info.pVertexInputState = input ? input : &vertex_input;
      info.pInputAssemblyState = &assembly;
      info.pViewportState = &viewport;
      info.pRasterizationState = &rstate;
      info.pMultisampleState = &multisample;
      info.pDepthStencilState = &depth;
      info.pColorBlendState = &blend;
      const bool use_vrs = r_.vrs_supported() && color_out &&
                           ((blend_mode == 0) || (blend_mode == 1) || (blend_mode == 2) || (blend_mode == 3) ||
                            (dst == &world_alpha_) || (dst == &world_water_)) &&
                           samples == r_.samples_ &&
                           (dst != &env_world_opaque_) && (dst != &env_world_coverage_) && (dst != &env_car_opaque_);
      info.pDynamicState = (blend_mode == 5) ? &dynamic_blend_const
                                             : (vertex ? (use_vrs ? &dynamic_bias_vrs : &dynamic_bias)
                                                       : (use_vrs ? &dynamic_vrs : &dynamic));
      info.layout = pipe_layout ? pipe_layout : pipeline_layout_;
      return vkCreateGraphicsPipelines(r_.device_, cache, 1, &info, nullptr, dst);
    });
  };

  const VkCullModeFlags cull_back = r_.backface_cull() ? VK_CULL_MODE_BACK_BIT : VK_CULL_MODE_NONE;
  // Discard-free Early-Z car pipelines for solid opaque panels; dedicated lean pipeline for instanced AI/traffic;
  // full showroom.frag for grilles/cutouts/spinning spokes; specialized glass pipelines with back-face culling on covers.
  queue_build(frag_opaque, r_.scene_format(), r_.samples_, true, true, 0, opaque_, VK_NULL_HANDLE, nullptr, false,
              VK_NULL_HANDLE, cull_back, false, true, false, 3, 0);
  if (r_.z_prepass())
    queue_build(frag_opaque, r_.scene_format(), r_.samples_, true, false, 0, opaque_after_z_, VK_NULL_HANDLE, nullptr,
                false, VK_NULL_HANDLE, cull_back, true, true, false, 3, 0);
  queue_build(frag_opaque, r_.scene_format(), r_.samples_, true, true, 0, opaque_drive_, VK_NULL_HANDLE, nullptr, false,
              VK_NULL_HANDLE, cull_back, false, true, false, 3, 5);
  queue_build(frag_opaque, r_.scene_format(), r_.samples_, true, true, 0, opaque_drive_day_, VK_NULL_HANDLE, nullptr,
              false, VK_NULL_HANDLE, cull_back, false, true, false, 3, 7);
  queue_build(frag_opaque, r_.scene_format(), r_.samples_, true, true, 0, opaque_drive_clean_, VK_NULL_HANDLE, nullptr,
              false, VK_NULL_HANDLE, cull_back, false, true, false, 3, 8);
  queue_build(frag_opaque, r_.scene_format(), r_.samples_, true, true, 0, opaque_drive_night_clean_, VK_NULL_HANDLE,
              nullptr, false, VK_NULL_HANDLE, cull_back, false, true, false, 3, 9);
  if (r_.z_prepass())
    queue_build(frag_opaque, r_.scene_format(), r_.samples_, true, false, 0, opaque_drive_after_z_, VK_NULL_HANDLE,
                nullptr, false, VK_NULL_HANDLE, cull_back, true, true, false, 3, 5);
  queue_build(frag_opaque, r_.scene_format(), r_.samples_, true, true, 0, opaque_inst_, VK_NULL_HANDLE, nullptr, false,
              VK_NULL_HANDLE, cull_back, false, true, false, 3, 1);
  queue_build(frag_opaque, r_.scene_format(), r_.samples_, true, true, 0, opaque_inst_day_, VK_NULL_HANDLE, nullptr,
              false, VK_NULL_HANDLE, cull_back, false, true, false, 3, 6);
  if (r_.z_prepass())
    queue_build(frag_opaque, r_.scene_format(), r_.samples_, true, false, 0, opaque_inst_after_z_, VK_NULL_HANDLE,
                nullptr, false, VK_NULL_HANDLE, cull_back, true, true, false, 3, 1);
  // CAR-27: Enable MSAA alpha-to-coverage on car cutout badges/grilles for crisp edges.
  queue_build(frag, r_.scene_format(), r_.samples_, true, true, 0, opaque_cutout_, VK_NULL_HANDLE, nullptr, true,
              VK_NULL_HANDLE, cull_back, false, true, false, 3, 0);
  if (r_.z_prepass())
    queue_build(frag, r_.scene_format(), r_.samples_, true, false, 0, opaque_cutout_after_z_, VK_NULL_HANDLE, nullptr,
                true, VK_NULL_HANDLE, cull_back, true, true, false, 3, 0);
  queue_build(frag, r_.scene_format(), r_.samples_, true, false, 5, opaque_fade_, VK_NULL_HANDLE, nullptr, false,
              VK_NULL_HANDLE, cull_back, false, true, false, 3, 0);
  if (r_.z_prepass() || r_.rt_supported())
    queue_build(VK_NULL_HANDLE, r_.scene_format(), r_.samples_, true, true, 0, car_z_prepass_, VK_NULL_HANDLE, nullptr,
                false, VK_NULL_HANDLE, cull_back, false, false);
  queue_build(frag, r_.scene_format(), r_.samples_, true, false, 1, glass_, VK_NULL_HANDLE, nullptr, false,
              VK_NULL_HANDLE, VK_CULL_MODE_NONE, false, true, false, 3, 4);
  queue_build(frag, r_.scene_format(), r_.samples_, true, false, 2, glass_mul_, VK_NULL_HANDLE, nullptr, false,
              VK_NULL_HANDLE, cull_back, false, true, false, 3, 2);
  queue_build(frag, r_.scene_format(), r_.samples_, true, false, 3, glass_add_, VK_NULL_HANDLE, nullptr, false,
              VK_NULL_HANDLE, cull_back, false, true, false, 3, 3);
  if (!guest_)
    queue_build(frag_opaque, r_.bloom_format(), VK_SAMPLE_COUNT_1_BIT, true, true, 0, env_car_opaque_,
                VK_NULL_HANDLE, nullptr, false, VK_NULL_HANDLE, VK_CULL_MODE_NONE, false, true, true);
  queue_build(mask, VK_FORMAT_R8_UNORM, r_.samples_, false, false, 0, mask_);

  // Under-car contact / drop shadow pipeline (drive mode multiply-blended quad).
  VkResult result = VK_SUCCESS;
  VkShaderModule cs_v = VK_NULL_HANDLE, cs_f = VK_NULL_HANDLE;
  if (!guest_) {
    if (!contact_shadow_pipe_layout_) {
      VkPushConstantRange cs_push{VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, 96};
      VkPipelineLayoutCreateInfo cs_pl{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
      cs_pl.setLayoutCount = 1;
      cs_pl.pSetLayouts = &frame_layout_;
      cs_pl.pushConstantRangeCount = 1;
      cs_pl.pPushConstantRanges = &cs_push;
      result = vkCreatePipelineLayout(r_.device_, &cs_pl, nullptr, &contact_shadow_pipe_layout_);
    }
    if (result == VK_SUCCESS)
      result = make_module(kContact_shadow_vert_spv, sizeof(kContact_shadow_vert_spv), cs_v, "contact_shadow.vert");
    if (result == VK_SUCCESS)
      result = make_module(kContact_shadow_frag_spv, sizeof(kContact_shadow_frag_spv), cs_f, "contact_shadow.frag");
    if (result == VK_SUCCESS) {
      tasks.emplace_back([&, cs_v, cs_f](VkPipelineCache cache) -> VkResult {
        VkPipelineVertexInputStateCreateInfo empty_vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
        const VkPipelineShaderStageCreateInfo stages[2] = {
            {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_VERTEX_BIT, cs_v, "main",
             nullptr},
            {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_FRAGMENT_BIT, cs_f,
             "main", nullptr}};
        VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
        ms.rasterizationSamples = r_.samples_;
        VkPipelineDepthStencilStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
        ds.depthTestEnable = VK_TRUE;
        ds.depthWriteEnable = VK_FALSE;
        ds.depthCompareOp = r_.reverse_z() ? VK_COMPARE_OP_GREATER_OR_EQUAL : VK_COMPARE_OP_LESS_OR_EQUAL;
        VkPipelineColorBlendAttachmentState att{};
        att.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT |
                             VK_COLOR_COMPONENT_A_BIT;
        att.blendEnable = VK_TRUE;
        att.srcColorBlendFactor = VK_BLEND_FACTOR_ZERO;
        att.dstColorBlendFactor = VK_BLEND_FACTOR_SRC_COLOR;
        att.colorBlendOp = VK_BLEND_OP_ADD;
        att.srcAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
        att.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
        att.alphaBlendOp = VK_BLEND_OP_ADD;
        VkPipelineColorBlendStateCreateInfo bl{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
        bl.attachmentCount = 1;
        bl.pAttachments = &att;
        const VkFormat sc_fmt = r_.scene_format();
        VkPipelineRenderingCreateInfo rend{VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
        rend.colorAttachmentCount = 1;
        rend.pColorAttachmentFormats = &sc_fmt;
        rend.depthAttachmentFormat = r_.depth_format_;
        VkGraphicsPipelineCreateInfo pci{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
        pci.pNext = &rend;
        pci.stageCount = 2;
        pci.pStages = stages;
        pci.pVertexInputState = &empty_vi;
        pci.pInputAssemblyState = &assembly;
        pci.pViewportState = &viewport;
        pci.pRasterizationState = &raster_bias;
        pci.pMultisampleState = &ms;
        pci.pDepthStencilState = &ds;
        pci.pColorBlendState = &bl;
        pci.pDynamicState = &dynamic_bias;
        pci.layout = contact_shadow_pipe_layout_;
        return vkCreateGraphicsPipelines(r_.device_, cache, 1, &pci, nullptr, &contact_shadow_pipe_);
      });
    }
  }
  // The textured world (world.vert / world.frag + discard-free world_opaque.frag):
  // opaque (Early-Z), dithered opaque, alpha to coverage, and blended with depth writes off.
  VkShaderModule world_vert = VK_NULL_HANDLE, world_frag = VK_NULL_HANDLE, world_opaque_frag = VK_NULL_HANDLE;
  if (result == VK_SUCCESS) result = make_module(kWorld_vert_spv, sizeof(kWorld_vert_spv), world_vert, "world.vert");
  if (result == VK_SUCCESS) result = make_module(kWorld_frag_spv, sizeof(kWorld_frag_spv), world_frag, "world.frag");
  if (result == VK_SUCCESS)
    result = make_module(kWorld_opaque_frag_spv, sizeof(kWorld_opaque_frag_spv), world_opaque_frag, "world_opaque.frag");
  VkVertexInputBindingDescription world_binding{0, sizeof(WorldVertex), VK_VERTEX_INPUT_RATE_VERTEX};
  const VkVertexInputAttributeDescription world_attributes[7] = {
      {0, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(WorldVertex, position)},
      {1, 0, VK_FORMAT_R8G8B8A8_SNORM, offsetof(WorldVertex, normal)},
      {2, 0, VK_FORMAT_R32G32_SFLOAT, offsetof(WorldVertex, uv0)},
      {3, 0, VK_FORMAT_R32G32_SFLOAT, offsetof(WorldVertex, uv1)},
      {4, 0, VK_FORMAT_R8G8B8A8_UNORM, offsetof(WorldVertex, colour)},
      {5, 0, VK_FORMAT_R16G16B16A16_SINT, offsetof(WorldVertex, centre)},
      {6, 0, VK_FORMAT_R16G16_SFLOAT, offsetof(WorldVertex, uv2)}};
  VkPipelineVertexInputStateCreateInfo world_input{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
  world_input.vertexBindingDescriptionCount = 1;
  world_input.pVertexBindingDescriptions = &world_binding;
  world_input.vertexAttributeDescriptionCount = 7;
  world_input.pVertexAttributeDescriptions = world_attributes;
  if (result == VK_SUCCESS) {
    queue_build(world_opaque_frag, r_.scene_format(), r_.samples_, true, true, 0, world_opaque_, world_vert,
                &world_input, false, world_pipeline_layout_, cull_back, false, true, false, 0);
    queue_build(world_opaque_frag, r_.scene_format(), r_.samples_, true, true, 0, world_opaque_day_, world_vert,
                &world_input, false, world_pipeline_layout_, cull_back, false, true, false, 5);
    if (r_.z_prepass())
      queue_build(world_opaque_frag, r_.scene_format(), r_.samples_, true, false, 0, world_opaque_after_z_, world_vert,
                  &world_input, false, world_pipeline_layout_, cull_back, true, true, false, 0);
    queue_build(world_frag, r_.scene_format(), r_.samples_, true, true, 0, world_opaque_dither_, world_vert,
                &world_input, false, world_pipeline_layout_, cull_back, false, true, false, 1);
    queue_build(world_frag, r_.scene_format(), r_.samples_, true, true, 0, world_opaque_dither_day_, world_vert,
                &world_input, false, world_pipeline_layout_, cull_back, false, true, false, 6);
    if (r_.z_prepass() || r_.rt_supported())
      queue_build(VK_NULL_HANDLE, r_.scene_format(), r_.samples_, true, true, 0, world_z_prepass_, world_vert,
                  &world_input, false, world_pipeline_layout_, cull_back, false, false, false, 0);
    queue_build(world_frag, r_.scene_format(), r_.samples_, true, true, 0, world_coverage_, world_vert, &world_input,
                true, world_pipeline_layout_, VK_CULL_MODE_NONE, false, true, false, 2);
    queue_build(world_frag, r_.scene_format(), r_.samples_, true, true, 0, world_coverage_day_, world_vert, &world_input,
                true, world_pipeline_layout_, VK_CULL_MODE_NONE, false, true, false, 7);
    queue_build(world_frag, r_.scene_format(), r_.samples_, true, true, 0, world_billboard_, world_vert, &world_input,
                true, world_pipeline_layout_, VK_CULL_MODE_NONE, false, true, false, 4);
    queue_build(world_frag, r_.scene_format(), r_.samples_, true, false, 1, world_alpha_, world_vert, &world_input,
                false, world_pipeline_layout_, VK_CULL_MODE_NONE, false, true, false, 8);
    queue_build(world_frag, r_.scene_format(), r_.samples_, true, false, 1, world_alpha_day_, world_vert, &world_input,
                false, world_pipeline_layout_, VK_CULL_MODE_NONE, false, true, false, 9);
    // Lake water writes surface depth (while blending over already-rendered lake bed) so
    // depth_resolved_ / Hi-Z / SSR trace from the water surface instead of the underwater bed.
    queue_build(world_frag, r_.scene_format(), r_.samples_, true, true, 4, world_water_, world_vert, &world_input,
                false, world_pipeline_layout_, VK_CULL_MODE_NONE, false, true, false, 3);
    if (!guest_) {
      const VkFormat env_fmt = r_.bloom_format();
      queue_build(world_opaque_frag, env_fmt, VK_SAMPLE_COUNT_1_BIT, true, true, 0,
                  env_world_opaque_, world_vert, &world_input, false, world_pipeline_layout_, cull_back, false, true,
                  true, 0);
      queue_build(world_frag, env_fmt, VK_SAMPLE_COUNT_1_BIT, true, true, 0,
                  env_world_coverage_, world_vert, &world_input, true, world_pipeline_layout_, VK_CULL_MODE_NONE, false,
                  true, true, 2);
    }
  }
  // The sun shadow pass (ours): depth only into the shadow map, biased;
  // opaque casters with no fragment shader, cut-outs alpha-tested.
  VkShaderModule shadow_frag = VK_NULL_HANDLE;
  auto queue_shadow = [&](VkShaderModule vertex, VkShaderModule fragment,
                          const VkPipelineVertexInputStateCreateInfo* input, VkPipelineLayout pipe_layout,
                          VkCullModeFlags cull_mode, VkPipeline& out,
                          const VkSpecializationInfo* vert_spec_ov = nullptr) {
    VkPipeline* dst = &out;
    tasks.emplace_back([&, vertex, fragment, input, pipe_layout, cull_mode, dst, vert_spec_ov](VkPipelineCache cache) -> VkResult {
      const VkPipelineShaderStageCreateInfo stages[2] = {
          {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_VERTEX_BIT, vertex, "main",
           vert_spec_ov},
          {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_FRAGMENT_BIT, fragment,
           "main", nullptr}};
      VkPipelineMultisampleStateCreateInfo multisample{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
      multisample.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
      VkPipelineDepthStencilStateCreateInfo depth{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
      depth.depthTestEnable = VK_TRUE;
      depth.depthWriteEnable = VK_TRUE;
      depth.depthCompareOp = VK_COMPARE_OP_LESS_OR_EQUAL;
      VkPipelineRasterizationStateCreateInfo biased = raster;
      biased.cullMode = cull_mode;
      biased.depthClampEnable = r_.depth_clamp_supported() ? VK_TRUE : VK_FALSE;
      // Note: m_shadow * world_transform_ has det = (-1)*(-1) = +1 (CCW front faces),
      // so shadow_world_ keeps raster's default VK_FRONT_FACE_COUNTER_CLOCKWISE to
      // rasterize sun-facing hill slopes and buildings rather than culling them.
      biased.depthBiasEnable = VK_TRUE;
      // Car shadow casters use tighter bias + two-sided culling (det(m_shadow) = -1 flips winding)
      // so sun-facing tyres, lower sills, and fenders cast airtight grounded shadows down to the road.
      // WLD-24: Gentler world hardware shadow bias (2.0 / 2.2) paired with tuned receiver normal-offset
      // reduces peter-panning at thin walls and roadside fences.
      const bool is_car_shadow = (vertex == vert);
      biased.depthBiasConstantFactor = is_car_shadow ? 1.0f : 2.0f;
      biased.depthBiasSlopeFactor = is_car_shadow ? 1.5f : 2.2f;
      VkPipelineColorBlendStateCreateInfo blend{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
      VkPipelineRenderingCreateInfo rendering{VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
      rendering.depthAttachmentFormat = Renderer::kShadowFormat;
      VkGraphicsPipelineCreateInfo info{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
      info.pNext = &rendering;
      info.stageCount = fragment ? 2 : 1;
      info.pStages = stages;
      info.pVertexInputState = input;
      info.pInputAssemblyState = &assembly;
      info.pViewportState = &viewport;
      info.pRasterizationState = &biased;
      info.pMultisampleState = &multisample;
      info.pDepthStencilState = &depth;
      info.pColorBlendState = &blend;
      info.pDynamicState = &dynamic;
      info.layout = pipe_layout;
      return vkCreateGraphicsPipelines(r_.device_, cache, 1, &info, nullptr, dst);
    });
  };
  if (result == VK_SUCCESS) {
    result = make_module(kShadow_frag_spv, sizeof(kShadow_frag_spv), shadow_frag, "shadow.frag");
    if (result == VK_SUCCESS) {
      queue_shadow(world_vert, VK_NULL_HANDLE, &world_input, world_pipeline_layout_, cull_back, shadow_world_,
                   &world_vert_shadow_op_spec);
      queue_shadow(world_vert, shadow_frag, &world_input, world_pipeline_layout_, VK_CULL_MODE_NONE, shadow_cutout_,
                   &world_vert_shadow_cut_spec);
      queue_shadow(vert, VK_NULL_HANDLE, &vertex_input, pipeline_layout_, VK_CULL_MODE_NONE, shadow_car_,
                   &car_vert_shadow_spec);
    }
  }
  bool pipes_ok = true;
  if (result == VK_SUCCESS) {
    pipes_ok = r_.compile_pipelines_parallel(tasks, error);
  }
  if (cs_v) vkDestroyShaderModule(r_.device_, cs_v, nullptr);
  if (cs_f) vkDestroyShaderModule(r_.device_, cs_f, nullptr);
  if (shadow_frag) vkDestroyShaderModule(r_.device_, shadow_frag, nullptr);
  if (world_vert) vkDestroyShaderModule(r_.device_, world_vert, nullptr);
  if (world_frag) vkDestroyShaderModule(r_.device_, world_frag, nullptr);
  if (world_opaque_frag) vkDestroyShaderModule(r_.device_, world_opaque_frag, nullptr);
  vkDestroyShaderModule(r_.device_, vert, nullptr);
  vkDestroyShaderModule(r_.device_, frag, nullptr);
  if (frag_opaque) vkDestroyShaderModule(r_.device_, frag_opaque, nullptr);
  vkDestroyShaderModule(r_.device_, mask, nullptr);
  VK_TRY(result, "showroom pipelines");
  return pipes_ok;
}

bool Showroom::rebuild_msaa_pipelines(std::string& error) {
  if (!r_.device_ || guest_) return true;
  r_.wait_idle();
  VkDevice d = r_.device_;
  for (VkPipeline* p : {&opaque_, &opaque_after_z_, &opaque_drive_, &opaque_drive_day_, &opaque_drive_clean_,
                        &opaque_drive_night_clean_, &opaque_drive_after_z_,
                        &opaque_inst_, &opaque_inst_day_, &opaque_inst_after_z_, &opaque_cutout_,
                        &opaque_cutout_after_z_, &opaque_fade_,
                        &car_z_prepass_, &glass_, &glass_mul_, &glass_add_,
                        &env_car_opaque_, &mask_, &contact_shadow_pipe_, &world_opaque_, &world_opaque_day_,
                        &world_opaque_after_z_, &world_opaque_dither_, &world_opaque_dither_day_, &world_z_prepass_,
                        &world_coverage_, &world_coverage_day_, &world_billboard_, &world_alpha_, &world_alpha_day_,
                        &world_water_,
                        &env_world_opaque_, &env_world_coverage_, &shadow_world_, &shadow_cutout_, &shadow_car_}) {
    if (*p) {
      vkDestroyPipeline(d, *p, nullptr);
      *p = VK_NULL_HANDLE;
    }
  }
  if (!create_pipelines(error)) return false;
  if (gpu_world_ && !gpu_world_->rebuild_pipelines(error)) return false;
  if (!rebuild_sky_msaa_pipelines(error)) return false;
  if (!rebuild_glow_msaa_pipeline(error)) return false;
  if (!rebuild_vfx_msaa_pipelines(error)) return false;
  return true;
}

int run_precompile_shaders(int argc, char** argv) {
  std::filesystem::path play_dir;
  std::filesystem::path cache_path;
  uint32_t msaa = 4;
  bool post_on = true;
  bool low_preset = false;
  bool validation = std::getenv("SHIFT_VALIDATION") != nullptr;
  for (int i = 1; i < argc; ++i) {
    const std::string a = argv[i];
    auto next = [&]() -> const char* { return i + 1 < argc ? argv[++i] : ""; };
    if (a == "--play") play_dir = next();
    else if (a == "--cache" || a == "--pipeline-cache") cache_path = next();
    else if (a == "--msaa") msaa = uint32_t(std::max(1, std::atoi(next())));
    else if (a == "--no-post") post_on = false;
    else if (a == "--validation") validation = true;
    else if (a == "--preset") {
      const std::string p = next();
      if (p == "low" || p == "low-power") {
        low_preset = true;
        msaa = 1;
      }
    }
  }

  Renderer::Options ropts{};
  ropts.window = nullptr;
  ropts.validation = validation;
  ropts.msaa = msaa;
  ropts.reverse_z = true;
  ropts.backface_cull = true;
  ropts.z_prepass = true;
  ropts.post.enabled = post_on;
  ropts.post.bloom = post_on && !low_preset;
  ropts.shadow.size = low_preset ? 1024u : 2048u;
  ropts.shadow.radius = low_preset ? 40.0f : 60.0f;
  ropts.shadow.taps = low_preset ? 1u : 4u;
  ropts.shadow.cascades = low_preset ? 2u : 3u;
  if (const char* pc_env = std::getenv("SHIFT_PIPELINE_CACHE"); pc_env && *pc_env) {
    ropts.pipeline_cache_path = pc_env;
  } else if (!cache_path.empty()) {
    ropts.pipeline_cache_path = cache_path;
  } else if (!play_dir.empty()) {
    ropts.pipeline_cache_path = play_dir / "cache" / "vk_pipeline_cache.bin";
  } else {
    ropts.pipeline_cache_path = std::filesystem::path("out") / "cache" / "vk_pipeline_cache.bin";
  }

  const auto t0 = std::chrono::steady_clock::now();
  Renderer renderer;
  std::string err;
  if (!renderer.init(ropts, err)) {
    std::fprintf(stderr, "carview --precompile-shaders: renderer init failed: %s\n", err.c_str());
    return 1;
  }
  const bool had_cache = renderer.pipeline_cache_loaded();
  int compiled_groups = 1;  // Renderer base + post + modern + UI

  {
    Showroom showroom(renderer);
    showroom.set_low_memory_mode(low_preset);
    showroom.init_minimal_for_precompile();
    if (!showroom.upload(err)) {
      std::fprintf(stderr, "carview --precompile-shaders: showroom upload failed: %s\n", err.c_str());
      return 1;
    }
    ++compiled_groups;  // Showroom car/world/shadow/contact_shadow/env_prefilter + WorldGpu

    // Sky + Stars (provide 1 dummy star so stars_pipe_ is also compiled).
    world::RealTimeSkyAssets dummy_sky{};
    dummy_sky.stars.emplace_back();
    std::string sky_err;
    if (showroom.upload_sky(dummy_sky, sky_err)) ++compiled_groups;
    else std::fprintf(stderr, "carview --precompile-shaders: sky note: %s\n", sky_err.c_str());

    // Car lights glow pipeline.
    std::string cl_err;
    if (showroom.upload_carlights({}, cl_err)) ++compiled_groups;
    else std::fprintf(stderr, "carview --precompile-shaders: carlights note: %s\n", cl_err.c_str());

    // VFX particles (alpha + additive) + skidmarks pipelines.
    std::string vfx_err;
    if (showroom.init_vfx(nullptr, vfx_err)) ++compiled_groups;
    else std::fprintf(stderr, "carview --precompile-shaders: vfx note: %s\n", vfx_err.c_str());

    // Hardware Ray Tracing / Path Tracing compute pipelines (when supported by device).
    if (renderer.rt_supported()) {
      std::string rt_err;
      if (showroom.precompile_rt_pipelines(rt_err)) ++compiled_groups;
      else std::fprintf(stderr, "carview --precompile-shaders: RT note: %s\n", rt_err.c_str());
    }
  }

  renderer.save_pipeline_cache(false);
  const double total_ms =
      std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
  std::printf("[aot] precompiled %d pipeline groups (msaa=%u, rt=%s, cache=%s) in %.1f ms -> %s (%.1f KiB)\n",
              compiled_groups, renderer.sample_count(), renderer.rt_supported() ? "yes" : "no",
              had_cache ? "warm" : "cold", total_ms, ropts.pipeline_cache_path.string().c_str(),
              double(renderer.pipeline_cache_bytes()) / 1024.0);
  return 0;
}


}  // namespace carview
