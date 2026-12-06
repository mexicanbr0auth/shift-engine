#include "showroom_internal.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <unordered_set>
#include <cstdlib>
#include <limits>

namespace carview {

bool Showroom::upload(std::string& error) {
  modern::WorldMemoryBudget mem_budget =
      modern::choose_world_memory_budget(r_.device_local_bytes(), low_memory_mode_, reflection_rate_);
#ifdef __ANDROID__
  // Android devices share unified RAM across CPU & GPU, so device_local_bytes
  // reports total RAM rather than dedicated VRAM. Keep generous texture LRU
  // headroom (Festival/Beaumont draws use 600+ textures) so active world textures
  // never thrash or evict mid-drive, while keeping total memory well below LMK.
  mem_budget.vertex_arena_bytes = std::min<uint64_t>(mem_budget.vertex_arena_bytes, low_memory_mode_ ? (64ULL << 20) : (96ULL << 20));
  mem_budget.texture_lru_bytes = std::min<uint64_t>(mem_budget.texture_lru_bytes, low_memory_mode_ ? (96ULL << 20) : (160ULL << 20));
  mem_budget.texture_lru_count = std::min<uint32_t>(mem_budget.texture_lru_count, low_memory_mode_ ? 1024u : 1536u);
  mem_budget.dyn_env_size = low_memory_mode_ ? 64u : 128u;
  mem_budget.dyn_env_mips = low_memory_mode_ ? 7u : 8u;
#endif
  dyn_env_size_ = mem_budget.dyn_env_size;
  dyn_env_mips_ = std::min(mem_budget.dyn_env_mips, kDynEnvMips);
  {
    std::lock_guard<std::mutex> lock(world_textures_mutex_);
    if (!world_budget_explicit_) {
      uint64_t max_bytes = mem_budget.texture_lru_bytes;
      size_t max_count = mem_budget.texture_lru_count;
      if (uint64_t mb = 0; parse_env_u64("SHIFT_WORLD_TEX_BUDGET_MB", mb) &&
                            mb <= (std::numeric_limits<uint64_t>::max() >> 20))
        max_bytes = mb << 20;
      if (uint64_t cnt = 0; parse_env_u64("SHIFT_WORLD_TEX_MAX_COUNT", cnt) &&
                            cnt <= std::numeric_limits<size_t>::max())
        max_count = size_t(cnt);
      if (max_count > 0 && r_.gpu_driven_supported()) {
        max_count = std::min<size_t>(max_count, WorldGpu::kMaxTextures - 128u);
      }
      world_lru_.set_budget(max_bytes, max_count);
    }
  }
  const auto pipe_t0 = std::chrono::steady_clock::now();
  if (!r_.ensure_shadow_map(error) || !create_pipelines(error)) return false;
  pipeline_compile_ms_ += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - pipe_t0).count();
  // Merge rigid bodywork draws (identical material/push state) into contiguous index runs.
  // Guest cars merge all non-wheel/non-cockpit draws; player car merges non-animated, non-glass
  // solid bodywork draws (keeping detachable panels & back-to-front sorted glass panes separate).
  if (!indices_.empty() && (!draws_.empty() || !far_draws_.empty())) {
    std::vector<uint32_t> merged_indices;
    merged_indices.reserve(indices_.size());
    auto compact_list = [&](std::vector<Draw>& list) {
      if (list.size() <= 1) {
        for (auto& d : list) {
          const uint32_t nf = uint32_t(merged_indices.size());
          merged_indices.insert(merged_indices.end(), indices_.begin() + d.first_index,
                                indices_.begin() + d.first_index + d.index_count);
          d.first_index = nf;
        }
        return;
      }
      std::vector<Draw> out;
      out.reserve(list.size());
      auto can_merge = [&](const Draw& d) {
        if (d.cockpit_role >= 0 || d.detached || d.is_blur_rim || d.is_static_spoke) return false;
        if (!guest_) {
          if (d.anim_part != 0 || d.glass) return false;
          // Preserve distinct part_name/bounds for exhaust tips, mirrors, and non-interior
          // cockpit subparts used by exhaust_tips(), mirror region painting, and rear-mirror clipping.
          // kInterior (klass==4) is skipped by record_player_mirror_rear() so same-material rigid
          // cabin subparts can safely merge, and MergeKey already keys on (wheel, spins, is_rotor)
          // so identical-material sub-draws on each wheel safely merge too.
          const uint32_t d_kl = uint32_t(d.push.params[0] + 0.5f);
          const std::string& pn = d.part_name;
          if (pn.find("exhaust") != std::string::npos || pn.find("mirror") != std::string::npos) {
            return false;
          }
          if (d_kl != 4u &&
              (pn.find("interior") != std::string::npos || pn.find("cockpit") != std::string::npos ||
               pn.find("dash") != std::string::npos || pn.find("seat") != std::string::npos ||
               pn.find("steering") != std::string::npos)) {
            return false;
          }
        }
        return true;
      };
      struct MergeKey {
        int wheel;
        bool spins;
        bool is_rotor;
        bool glass;
        bool is_cover;
        bool uses_atlas;
        uint8_t lod_group;
        decltype(Draw::lamp_channel) lamp_channel;
        decltype(Draw::textures) textures;
        ShowroomPush push;
        bool operator==(const MergeKey& o) const noexcept {
          return wheel == o.wheel && spins == o.spins && is_rotor == o.is_rotor && glass == o.glass &&
                 is_cover == o.is_cover && uses_atlas == o.uses_atlas && lod_group == o.lod_group &&
                 lamp_channel == o.lamp_channel && textures == o.textures &&
                 std::memcmp(&push, &o.push, sizeof(ShowroomPush)) == 0;
        }
      };
      struct MergeKeyHash {
        size_t operator()(const MergeKey& k) const noexcept {
          uint64_t h = 14695981039346656037ull;
          auto mix = [&](const void* p, size_t n) {
            const auto* b = static_cast<const uint8_t*>(p);
            for (size_t i = 0; i < n; ++i) {
              h ^= b[i];
              h *= 1099511628211ull;
            }
          };
          mix(&k.wheel, sizeof(k.wheel));
          mix(&k.spins, sizeof(k.spins));
          mix(&k.is_rotor, sizeof(k.is_rotor));
          mix(&k.glass, sizeof(k.glass));
          mix(&k.is_cover, sizeof(k.is_cover));
          mix(&k.uses_atlas, sizeof(k.uses_atlas));
          mix(&k.lod_group, sizeof(k.lod_group));
          mix(&k.lamp_channel, sizeof(k.lamp_channel));
          mix(k.textures.data(), k.textures.size() * sizeof(k.textures[0]));
          mix(&k.push, sizeof(k.push));
          return size_t(h);
        }
      };
      auto fits_unorm = [](const float uv[4]) -> bool {
        const float u0 = uv[0], u1 = uv[0] + uv[1];
        const float v0 = uv[2], v1 = uv[2] + uv[3];
        return std::min(u0, u1) >= -1e-4f && std::max(u0, u1) <= 1.0001f &&
               std::min(v0, v1) >= -1e-4f && std::max(v0, v1) <= 1.0001f;
      };
      auto is_id_uv = [](const float uv[4]) -> bool {
        return std::fabs(uv[0]) < 1e-6f && std::fabs(uv[1] - 1.0f) < 1e-6f &&
               std::fabs(uv[2]) < 1e-6f && std::fabs(uv[3] - 1.0f) < 1e-6f;
      };
      struct Group {
        bool mergeable = false;
        std::vector<size_t> indices;
      };
      std::vector<Group> groups;
      groups.reserve(list.size());
      std::unordered_map<MergeKey, size_t, MergeKeyHash> group_by_key;
      group_by_key.reserve(list.size());
      for (size_t i = 0; i < list.size(); ++i) {
        if (!can_merge(list[i])) {
          groups.push_back({false, {i}});
          continue;
        }
        // On guest/AI cars, showroom_frag.glsl ignores region paint submat (1=hood, 2=wing, 3=mirrors)
        // under kIsInstPass: normalize to 0 so all same-material painted body panels merge into 1 draw.
        if (guest_ && !list[i].glass && uint32_t(list[i].push.params[0] + 0.5f) == 1u) {
          const uint32_t sm = uint32_t(std::max(list[i].push.params[2], 0.0f) + 0.5f);
          if (sm >= 1u && sm <= 3u) list[i].push.params[2] = 0.0f;
        }
        // Normalize in-range [0,1] UV transforms in the merge key so multi-part car panels
        // (hood, doors, fenders, bumpers, roof, trunk, glass) sharing a material collapse into
        // a single draw call (baking per-part UV boxes into UNORM16 vertices only when merged).
        ShowroomPush key_push = list[i].push;
        const uint32_t fl = uint32_t(std::lround(key_push.params[1]));
        const uint32_t sm = uint32_t(std::max(key_push.params[2], 0.0f) + 0.5f);
        if (fits_unorm(key_push.uv0)) {
          key_push.uv0[0] = 0.0f, key_push.uv0[1] = 1.0f, key_push.uv0[2] = 0.0f, key_push.uv0[3] = 1.0f;
        }
        if (((fl & kFlagMirror) == 0u) && (sm != 16u) && fits_unorm(key_push.uv1)) {
          key_push.uv1[0] = 0.0f, key_push.uv1[1] = 1.0f, key_push.uv1[2] = 0.0f, key_push.uv1[3] = 1.0f;
        }
        MergeKey key{list[i].wheel, list[i].spins, list[i].is_rotor, list[i].glass, list[i].is_cover,
                     list[i].uses_atlas, list[i].lod_group, list[i].lamp_channel, list[i].textures, key_push};
        auto [it, inserted] = group_by_key.emplace(key, groups.size());
        if (inserted) {
          groups.push_back({true, {i}});
        } else {
          groups[it->second].indices.push_back(i);
        }
      }
      auto append_rebased = [&](const Draw& src) {
        const uint32_t base_v = uint32_t(src.vertex_offset);
        for (uint32_t k = 0; k < src.index_count; ++k) {
          merged_indices.push_back(indices_[src.first_index + k] + base_v);
        }
      };
      auto append_baked_uv = [&](const Draw& src, bool bake0, bool bake1) {
        const bool need0 = bake0 && !is_id_uv(src.push.uv0);
        const bool need1 = bake1 && !is_id_uv(src.push.uv1);
        if (!need0 && !need1) {
          append_rebased(src);
          return;
        }
        const uint32_t base_v = uint32_t(src.vertex_offset);
        std::unordered_map<uint32_t, uint32_t> remap;
        remap.reserve(src.index_count / 2u + 8u);
        auto xform_u16 = [](uint16_t raw, float off, float scl) -> uint16_t {
          const float v = off + scl * (float(raw) * (1.0f / 65535.0f));
          return uint16_t(std::clamp(std::lround(v * 65535.0f), 0l, 65535l));
        };
        for (uint32_t k = 0; k < src.index_count; ++k) {
          const uint32_t old_vi = indices_[src.first_index + k] + base_v;
          auto [it, ins] = remap.emplace(old_vi, uint32_t(vertices_.size()));
          if (ins) {
            bake::Vertex v = vertices_[old_vi];
            if (need0) {
              v.uv0[0] = xform_u16(v.uv0[0], src.push.uv0[0], src.push.uv0[1]);
              v.uv0[1] = xform_u16(v.uv0[1], src.push.uv0[2], src.push.uv0[3]);
            }
            if (need1) {
              v.uv1[0] = xform_u16(v.uv1[0], src.push.uv1[0], src.push.uv1[1]);
              v.uv1[1] = xform_u16(v.uv1[1], src.push.uv1[2], src.push.uv1[3]);
            }
            vertices_.push_back(v);
          }
          merged_indices.push_back(it->second);
        }
      };
      for (const auto& g : groups) {
        if (!g.mergeable || g.indices.size() == 1u) {
          Draw d = list[g.indices[0]];
          const uint32_t nf = uint32_t(merged_indices.size());
          merged_indices.insert(merged_indices.end(), indices_.begin() + d.first_index,
                                indices_.begin() + d.first_index + d.index_count);
          d.first_index = nf;
          out.push_back(std::move(d));
          continue;
        }
        Draw acc = list[g.indices[0]];
        bool diff_uv0 = false, diff_uv1 = false;
        for (size_t gi = 1; gi < g.indices.size(); ++gi) {
          const auto& o = list[g.indices[gi]];
          if (std::memcmp(acc.push.uv0, o.push.uv0, sizeof(acc.push.uv0)) != 0) diff_uv0 = true;
          if (std::memcmp(acc.push.uv1, o.push.uv1, sizeof(acc.push.uv1)) != 0) diff_uv1 = true;
        }
        if (diff_uv0) {
          acc.push.uv0[0] = 0.0f, acc.push.uv0[1] = 1.0f, acc.push.uv0[2] = 0.0f, acc.push.uv0[3] = 1.0f;
        }
        if (diff_uv1) {
          acc.push.uv1[0] = 0.0f, acc.push.uv1[1] = 1.0f, acc.push.uv1[2] = 0.0f, acc.push.uv1[3] = 1.0f;
        }
        const uint32_t nf = uint32_t(merged_indices.size());
        for (size_t idx : g.indices) {
          if (diff_uv0 || diff_uv1) append_baked_uv(list[idx], diff_uv0, diff_uv1);
          else append_rebased(list[idx]);
          for (int k = 0; k < 3; ++k) {
            acc.part_min[size_t(k)] = std::min(acc.part_min[size_t(k)], list[idx].part_min[size_t(k)]);
            acc.part_max[size_t(k)] = std::max(acc.part_max[size_t(k)], list[idx].part_max[size_t(k)]);
          }
        }
        for (int k = 0; k < 3; ++k) {
          acc.centre[size_t(k)] = 0.5f * (acc.part_min[size_t(k)] + acc.part_max[size_t(k)]);
        }
        acc.first_index = nf;
        acc.index_count = uint32_t(merged_indices.size()) - nf;
        acc.vertex_offset = 0;
        acc.anim_part = 0;
        out.push_back(std::move(acc));
      }
      list.swap(out);
    };
    compact_list(draws_);
    compact_list(far_draws_);
    // Build a single contiguous rigid opaque body shadow span from far_draws_ (when present,
    // else draws_) so each car casts its entire rigid body shadow in 1 draw call. Per-wheel /
    // animated shadow slices are collected after sort_car_draws() so draw indices stay valid.
    shadow_body_first_ = 0;
    shadow_body_count_ = 0;
    shadow_wheel_slices_.clear();
    {
      const auto& ssrc = !far_draws_.empty() ? far_draws_ : draws_;
      bool have_body_m = false;
      shadow_body_first_ = uint32_t(merged_indices.size());
      for (uint32_t di = 0; di < uint32_t(ssrc.size()); ++di) {
        const auto& d = ssrc[di];
        if (d.glass || d.detached || d.is_blur_rim || d.cockpit_role >= 0) continue;
        if (!guest_ && have_drive_lod1_ && (d.lod_group == 1u || d.lod_group == 3u)) continue;
        const uint32_t kl = uint32_t(d.push.params[0] + 0.5f);
#ifdef __ANDROID__
        if (kl == 4u || kl == 5u || kl == 8u) continue;
#else
        if (kl == 5u || kl == 8u) continue;
#endif
        const bool rigid_body = (d.wheel < 0) && (guest_ || d.anim_part == 0);
        if (rigid_body && (!have_body_m || std::memcmp(d.push.model, shadow_body_model_, sizeof(shadow_body_model_)) == 0)) {
          if (!have_body_m) {
            std::memcpy(shadow_body_model_, d.push.model, sizeof(shadow_body_model_));
            have_body_m = true;
          }
          const uint32_t base_v = uint32_t(d.vertex_offset);
          for (uint32_t k = 0; k < d.index_count; ++k) {
            merged_indices.push_back(merged_indices[d.first_index + k] + base_v);
          }
        }
      }
      shadow_body_count_ = uint32_t(merged_indices.size()) - shadow_body_first_;
    }
    indices_.swap(merged_indices);
  }
  // Always allocate shadow UBO rings & descriptor sets on the host even if booted with
  // --shadows off (low-power/smooth-60), so toggling shadows ON live in Graphics Settings works.
  const bool shadows = !guest_;
  if (shadows && (!create_ubo_ring(shadow_frame_buffer_, sizeof(ShowroomFrame), Renderer::kFramesInFlight, error) ||
                  !create_ubo_ring(shadow_frame_mid_buffer_, sizeof(ShowroomFrame), Renderer::kFramesInFlight, error) ||
                  !create_ubo_ring(shadow_frame_far_buffer_, sizeof(ShowroomFrame), Renderer::kFramesInFlight, error))) {
    error = "shadow frame buffer";
    return false;
  }
  const VkBufferUsageFlags rt_geom_flags =
      r_.rt_supported()
          ? (VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT |
             VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR |
             VK_BUFFER_USAGE_STORAGE_BUFFER_BIT)
          : 0u;
  // Batch vertex + index upload into one staging buffer and a single submit_once
  // to halve synchronous GPU fence waits when spawning cars / traffic / AI guests.
  bool geom_uploaded = false;
  {
    const VkDeviceSize vb_bytes = vertices_.size() * sizeof(bake::Vertex);
    const VkDeviceSize ib_bytes = indices_.size() * sizeof(uint32_t);
    const VkDeviceSize ib_off = (vb_bytes + 15ull) & ~15ull;
    const VkDeviceSize total_bytes = ib_off + ib_bytes;
    Renderer::Buffer staging;
    if (total_bytes > 0 &&
        r_.create_buffer(total_bytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                         VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, staging)) {
      void* mapped = nullptr;
      if (vmaMapMemory(r_.allocator_, staging.allocation, &mapped) == VK_SUCCESS) {
        auto* dst = static_cast<uint8_t*>(mapped);
        if (vb_bytes > 0) std::memcpy(dst, vertices_.data(), size_t(vb_bytes));
        if (ib_bytes > 0) std::memcpy(dst + ib_off, indices_.data(), size_t(ib_bytes));
        vmaUnmapMemory(r_.allocator_, staging.allocation);
        if (r_.create_buffer(vb_bytes, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT | rt_geom_flags,
                             VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, vertex_buffer_) &&
            r_.create_buffer(ib_bytes, VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT | rt_geom_flags,
                             VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, index_buffer_)) {
          geom_uploaded = r_.submit_once([&](VkCommandBuffer cmd) {
            if (vb_bytes > 0) {
              VkBufferCopy vc{0, 0, vb_bytes};
              vkCmdCopyBuffer(cmd, staging.buffer, vertex_buffer_.buffer, 1, &vc);
            }
            if (ib_bytes > 0) {
              VkBufferCopy ic{ib_off, 0, ib_bytes};
              vkCmdCopyBuffer(cmd, staging.buffer, index_buffer_.buffer, 1, &ic);
            }
          });
        }
      }
      r_.destroy_buffer(staging);
    }
  }
  if (!geom_uploaded ||
      (!guest_ && !create_ubo_ring(frame_buffer_, sizeof(ShowroomFrame), Renderer::kFramesInFlight, error)) ||
      (!guest_ && !create_ubo_ring(headlights_ubo_, sizeof(HeadlightUbo), Renderer::kFramesInFlight, error)) ||
      (!guest_ && !create_dyn_buffer(overlay_buf_, kMaxOverlayVertices * sizeof(WorldVertex), error)) ||
      (!guest_ && !create_dyn_buffer(car_inst_buf_, kMaxCarInstances * sizeof(CarInstanceGpu), error,
                                     VK_BUFFER_USAGE_STORAGE_BUFFER_BIT))) {
    error = "showroom buffers";
    return false;
  }
  {
    bake::Texture flat_n;
    flat_n.format = bake::TextureFormat::kRgba8;
    flat_n.levels.push_back({1, 1, {128, 128, 255, 255}});
    bake::Texture def_cookie;
    def_cookie.format = bake::TextureFormat::kRgba8;
    def_cookie.levels.push_back({1, 1, {255, 255, 255, 255}});
    bake::Texture black;
    black.name = "@black";
    black.levels.push_back({1, 1, {0, 0, 0, 255}});
    bake::Texture fb_dirt_p, fb_dirt_m, fb_glass;
    fb_dirt_p.format = fb_dirt_m.format = fb_glass.format = bake::TextureFormat::kRgba8;
    fb_dirt_p.levels.push_back({1, 1, {96, 74, 52, 255}});
    fb_dirt_m.levels.push_back({1, 1, {180, 180, 180, 255}});
    fb_glass.levels.push_back({1, 1, {0, 0, 0, 0}});

    auto find_shared = [&](const char* name) -> const bake::Texture* {
      for (const auto& st : shared_.textures)
        if (st.name == name) return &st;
      return nullptr;
    };

    gpu_textures_.resize(textures_.size());
    std::vector<TextureUploadItem> batch;
    batch.reserve(textures_.size() + 5);
    batch.push_back({&flat_n, false, &flat_normal_tex_, false});
    if (!guest_) batch.push_back({&def_cookie, false, &headlight_cookie_, false});
    for (size_t i = 0; i < textures_.size(); ++i) {
      if (i == 1) {
        batch.push_back({&black, false, &gpu_textures_[i], false});
        continue;
      }
      const auto* t = textures_[i].texture;
      // Consume .shiftbake v4 Xenos fetch-constant sRGB flag while preserving linear guards for legacy v3 packs.
      bool srgb = t ? t->srgb : true;
      if (t) {
        if (t->format == bake::TextureFormat::kBc4 || t->format == bake::TextureFormat::kBc5 ||
            t->format == bake::TextureFormat::kR8) {
          srgb = false;
        } else {
          const std::string tn = lower(t->name);
          if (tn.find("_nrm") != std::string::npos || tn.find("normal") != std::string::npos ||
              tn.find("_bump") != std::string::npos || tn.find("dirt_mask") != std::string::npos ||
              tn.find("sparkle") != std::string::npos || tn.find("_occ") != std::string::npos ||
              tn == "livery_mask") {
            srgb = false;
          }
        }
      }
      batch.push_back({t, srgb, &gpu_textures_[i], true});
    }
    const bake::Texture* car_dm_tex = nullptr;
    if (!guest_) {
      const bake::Texture* sd_p = find_shared("dirt_pattern.xds");
      const bake::Texture* sd_m = find_shared("dirt_mask.xds");
      const bake::Texture* sd_g = find_shared("glass_texture.xds");
      batch.push_back({sd_p ? sd_p : &fb_dirt_p, sd_p != nullptr, &shared_dirt_pattern_, true});
      batch.push_back({sd_m ? sd_m : &fb_dirt_m, false, &shared_dirt_mask_, true});
      batch.push_back({sd_g ? sd_g : &fb_glass, false, &shared_glass_crack_, true});
      // Per-car dirt_mask.xds (if present in the car archive/bake).
      for (const auto& tx : car_.textures) {
        const std::string tn = lower(tx.name);
        if (tn == "dirt_mask.xds" || tn == "dirt_mask_lod0.xds") {
          car_dm_tex = &tx;
          break;
        }
      }
      if (car_dm_tex) {
        batch.push_back({car_dm_tex, false, &car_dirt_mask_, false});
      }
    }
    if (!upload_textures_batch(batch, error)) return false;
    has_car_dirt_mask_ = (car_dm_tex != nullptr && car_dirt_mask_.view != VK_NULL_HANDLE);
    sync_paint_shader_uniforms();
  }
  // Persist geometry counts and exhaust tip exits before releasing CPU vectors.
  uploaded_triangle_count_ = indices_.size() / 3;
  uploaded_vertex_count_ = vertices_.size();
  if (!guest_ && !have_cached_exhaust_tips_) {
    cached_exhaust_tips_local_ = exhaust_tips_local();
    have_cached_exhaust_tips_ = true;
  }
  // Free CPU-side geometry and decoded texture pixels once resident on GPU.
  // Keep vertices_/indices_ when hardware RT is supported so BLAS builds still work.
  if (!r_.rt_supported()) {
    std::vector<bake::Vertex>().swap(vertices_);
    std::vector<uint32_t>().swap(indices_);
  }
  std::vector<TextureRef>().swap(textures_);
  std::vector<bake::Model>().swap(car_.models);
  std::vector<bake::Model>().swap(wheel_.models);
  std::vector<bake::Model>().swap(shared_.models);
  std::vector<bake::Texture>().swap(wheel_.textures);
  std::vector<bake::Texture>().swap(shared_.textures);
  if (guest_) {
    std::vector<bake::Texture>().swap(car_.textures);
  }
  if (!guest_ && !upload_environment(error)) return false;
  if (!guest_ && !init_dynamic_reflections(error)) return false;

  VkSamplerCreateInfo sampler{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
  sampler.magFilter = VK_FILTER_LINEAR;
  sampler.minFilter = VK_FILTER_LINEAR;
  sampler.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
  sampler.addressModeU = sampler.addressModeV = sampler.addressModeW = VK_SAMPLER_ADDRESS_MODE_REPEAT;
  sampler.maxLod = r_.sampler_max_lod();
  sampler.mipLodBias = r_.sampler_mip_bias();
  if (r_.sampler_anisotropy() > 1.0f) {
    sampler.anisotropyEnable = VK_TRUE;
    sampler.maxAnisotropy = r_.sampler_anisotropy();
  }
  VK_TRY(vkCreateSampler(r_.device_, &sampler, nullptr, &sampler_), "vkCreateSampler");
  {
    VkSamplerCreateInfo cs = sampler;
    cs.addressModeU = cs.addressModeV = cs.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    cs.anisotropyEnable = VK_FALSE;
    cs.maxAnisotropy = 1.0f;
    cs.mipLodBias = 0.0f;
    VK_TRY(vkCreateSampler(r_.device_, &cs, nullptr, &world_clamp_sampler_), "vkCreateSampler(world_clamp)");
  }

  // One material set per distinct (slot 0, slot 1, livery, normal_map, damage_map),
  // plus pre-allocated sets for alternate factory liveries and blur_rim wheel0..3.xds tiers.
  std::vector<uint32_t> alt_atlas_indices;
  for (const auto& col : car_.car.colours) {
    for (const std::string& m : {col.atlas_lod0, col.atlas_lod}) {
      if (m.empty()) continue;
      if (auto it = texture_by_key_.find("car:" + m); it != texture_by_key_.end() && it->second != UINT32_MAX) {
        if (std::find(alt_atlas_indices.begin(), alt_atlas_indices.end(), it->second) == alt_atlas_indices.end()) {
          alt_atlas_indices.push_back(it->second);
        }
      }
    }
  }
  std::array<uint32_t, 4> wheel_blur_tex{UINT32_MAX, UINT32_MAX, UINT32_MAX, UINT32_MAX};
  {
    const char* const kWheelBlurNames[4] = {"wheel:wheel0.xds", "wheel:wheel1.xds", "wheel:wheel2.xds", "wheel:wheel3.xds"};
    for (int t = 0; t < 4; ++t) {
      if (auto it = texture_by_key_.find(kWheelBlurNames[t]); it != texture_by_key_.end()) {
        wheel_blur_tex[size_t(t)] = it->second;
      }
    }
  }
  for (auto& d : draws_) {
    auto [it, inserted] = descriptor_by_textures_.emplace(d.textures, uint32_t(descriptor_by_textures_.size()));
    d.descriptor = it->second;
    if (d.uses_atlas) {
      for (uint32_t alt_t0 : alt_atlas_indices) {
        if (alt_t0 == d.textures[0]) continue;
        std::array<uint32_t, 5> alt_k = d.textures;
        alt_k[0] = alt_t0;
        descriptor_by_textures_.emplace(alt_k, uint32_t(descriptor_by_textures_.size()));
      }
    }
    if (d.is_blur_rim) {
      for (int t = 0; t < 4; ++t) {
        if (wheel_blur_tex[size_t(t)] != UINT32_MAX) {
          std::array<uint32_t, 5> bk = d.textures;
          bk[1] = wheel_blur_tex[size_t(t)];
          auto [bit, binserted] = descriptor_by_textures_.emplace(bk, uint32_t(descriptor_by_textures_.size()));
          d.blur_descriptors[size_t(t)] = bit->second;
        }
      }
    }
  }
  for (auto& d : far_draws_) {
    auto [it, inserted] = descriptor_by_textures_.emplace(d.textures, uint32_t(descriptor_by_textures_.size()));
    d.descriptor = it->second;
  }
  // Sort car draws exterior-opaque-first, secondary-sorted by descriptor set, so Adreno LRZ
  // rejects occluded cabin interior & calipers behind exterior bodywork and minimizes set binds.
  auto sort_car_draws = [](std::vector<Draw>& list) {
    auto layer_rank = [](const Draw& d) -> int {
      if (d.glass) return 4;
      const uint32_t kl = uint32_t(d.push.params[0] + 0.5f);
      if (kl == 1u || kl == 9u || kl == 10u || kl == 3u) return 0;  // kPaint, kChrome, kCarbon, kLamp (exterior shell)
      if (kl == 0u || kl == 6u || kl == 7u) return 1;               // kOpaque, kTyre, kRim
      if (kl == 8u) return 2;                                       // kCaliper
      return 3;                                                     // kInterior, kGauge
    };
    std::stable_sort(list.begin(), list.end(), [&](const Draw& a, const Draw& b) {
      const int ra = layer_rank(a), rb = layer_rank(b);
      if (ra != rb) return ra < rb;
      return a.descriptor < b.descriptor;
    });
  };
  sort_car_draws(draws_);
  sort_car_draws(far_draws_);
  {
    const auto& ssrc = !far_draws_.empty() ? far_draws_ : draws_;
    shadow_wheel_slices_.clear();
    for (uint32_t di = 0; di < uint32_t(ssrc.size()); ++di) {
      const auto& d = ssrc[di];
      if (d.glass || d.detached || d.is_blur_rim || d.cockpit_role >= 0) continue;
      if (!guest_ && have_drive_lod1_ && (d.lod_group == 1u || d.lod_group == 3u)) continue;
      const uint32_t kl = uint32_t(d.push.params[0] + 0.5f);
#ifdef __ANDROID__
      if (kl == 4u || kl == 5u || kl == 8u) continue;
#else
      if (kl == 5u || kl == 8u) continue;
#endif
      const bool rigid_body = (d.wheel < 0) && (guest_ || d.anim_part == 0);
      const bool in_merged_body =
          (shadow_body_count_ > 0) && rigid_body &&
          (std::memcmp(d.push.model, shadow_body_model_, sizeof(shadow_body_model_)) == 0);
      if (!in_merged_body) {
        shadow_wheel_slices_.push_back({d.first_index, d.index_count, d.vertex_offset, di});
      }
    }
  }
  const uint32_t sets = uint32_t(descriptor_by_textures_.size());
  const VkDescriptorPoolSize mat_sizes[1] = {{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, std::max(1u, sets) * 5}};
  VkDescriptorPoolCreateInfo mat_pool{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
  mat_pool.maxSets = std::max(1u, sets);
  mat_pool.poolSizeCount = 1;
  mat_pool.pPoolSizes = mat_sizes;
  VK_TRY(vkCreateDescriptorPool(r_.device_, &mat_pool, nullptr, &material_pool_), "material descriptor pool");
  VkDescriptorSetAllocateInfo alloc{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
  if (!guest_) {
    // Frame/offscreen pool (per-slot frame/shadow/env sets + spare sets for zero-stall car hot-swaps).
    const VkDescriptorPoolSize sizes[3] = {{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 512},
                                           {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 2560},
                                           {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 256}};
    VkDescriptorPoolCreateInfo pool{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pool.flags = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT;
    pool.maxSets = 256;
    pool.poolSizeCount = 3;
    pool.pPoolSizes = sizes;
    VK_TRY(vkCreateDescriptorPool(r_.device_, &pool, nullptr, &pool_), "vkCreateDescriptorPool");
    VkDescriptorSetLayout flayouts[kMaxEnvViews];
    for (uint32_t i = 0; i < kMaxEnvViews; ++i) flayouts[i] = frame_layout_;
    alloc.descriptorPool = pool_;
    alloc.descriptorSetCount = Renderer::kFramesInFlight;
    alloc.pSetLayouts = flayouts;
    VK_TRY(vkAllocateDescriptorSets(r_.device_, &alloc, frame_sets_dip_), "frame sets");
    frame_set_ = frame_sets_dip_[0];
    if (shadows) {
      VK_TRY(vkAllocateDescriptorSets(r_.device_, &alloc, shadow_sets_), "shadow frame sets");
      VK_TRY(vkAllocateDescriptorSets(r_.device_, &alloc, shadow_sets_mid_), "shadow mid frame sets");
      VK_TRY(vkAllocateDescriptorSets(r_.device_, &alloc, shadow_sets_far_), "shadow far frame sets");
      shadow_set_ = shadow_sets_[0];
      shadow_set_mid_ = shadow_sets_mid_[0];
      shadow_set_far_ = shadow_sets_far_[0];
    }
    if (dyn_env_ready_) {
      alloc.descriptorSetCount = kMaxEnvViews;
      for (uint32_t s = 0; s < Renderer::kFramesInFlight; ++s) {
        VK_TRY(vkAllocateDescriptorSets(r_.device_, &alloc, env_frame_sets_[s]), "env frame sets");
      }
      env_frame_set_ = env_frame_sets_[0][0];
      if (env_prefilter_set_layout_ && dyn_env_mip0_cube_) {
        VkDescriptorSetAllocateInfo palloc{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        palloc.descriptorPool = pool_;
        palloc.descriptorSetCount = 1;
        palloc.pSetLayouts = &env_prefilter_set_layout_;
        VK_TRY(vkAllocateDescriptorSets(r_.device_, &palloc, &env_prefilter_set_), "env prefilter set");
        VkDescriptorImageInfo pinfo{sampler_, dyn_env_mip0_cube_, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        VkWriteDescriptorSet pw{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        pw.dstSet = env_prefilter_set_;
        pw.dstBinding = 0;
        pw.descriptorCount = 1;
        pw.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        pw.pImageInfo = &pinfo;
        vkUpdateDescriptorSets(r_.device_, 1, &pw, 0, nullptr);
      }
    }
    // Populate all per-slot frame, shadow cascade, and offscreen env/mirror descriptor sets.
    VkImageView main_cube_view = environment_.view;
    if (dyn_env_ready_ && r_.post()) {
      main_cube_view = dyn_env_.view;
      dyn_env_bound_ = true;
    }
    const VkImageView main_mirror_view =
        (dyn_env_ready_ && mirror_tex_.view) ? mirror_tex_.view : gpu_textures_[1].view;
    for (uint32_t s = 0; s < Renderer::kFramesInFlight; ++s) {
      write_frame_set(frame_sets_dip_[s], s, frame_buffer_.buf.buffer, frame_buffer_.offset(s), main_cube_view,
                      sampler_, headlight_cookie_.view, main_mirror_view);
      if (shadows) {
        write_frame_set(shadow_sets_[s], s, shadow_frame_buffer_.buf.buffer, shadow_frame_buffer_.offset(s),
                        environment_.view, sampler_, headlight_cookie_.view, gpu_textures_[1].view);
        write_frame_set(shadow_sets_mid_[s], s, shadow_frame_mid_buffer_.buf.buffer, shadow_frame_mid_buffer_.offset(s),
                        environment_.view, sampler_, headlight_cookie_.view, gpu_textures_[1].view);
        write_frame_set(shadow_sets_far_[s], s, shadow_frame_far_buffer_.buf.buffer, shadow_frame_far_buffer_.offset(s),
                        environment_.view, sampler_, headlight_cookie_.view, gpu_textures_[1].view);
      }
      if (dyn_env_ready_) {
        for (uint32_t v = 0; v < kMaxEnvViews; ++v) {
          const uint32_t ring_idx = s * kMaxEnvViews + v;
          write_frame_set(env_frame_sets_[s][v], s, env_frame_buffer_.buf.buffer, env_frame_buffer_.offset(ring_idx),
                          environment_.view, sampler_, headlight_cookie_.view, gpu_textures_[1].view);
        }
      }
    }
  }
  material_sets_.resize(sets);
  std::vector<VkDescriptorSetLayout> layouts(sets, material_layout_);
  alloc.descriptorPool = material_pool_;
  alloc.descriptorSetCount = sets;
  alloc.pSetLayouts = layouts.data();
  if (sets > 0) {
    VK_TRY(vkAllocateDescriptorSets(r_.device_, &alloc, material_sets_.data()), "material sets");
  }
  for (const auto& [textures, index] : descriptor_by_textures_) {
    VkDescriptorImageInfo images[5];
    VkWriteDescriptorSet writes[5];
    for (uint32_t b = 0; b < 5; ++b) {
      VkImageView view = VK_NULL_HANDLE;
      if (b < 3) {
        view = gpu_textures_[textures[b]].view;
      } else if (b == 3) {
        view = (textures[3] != UINT32_MAX && textures[3] < gpu_textures_.size())
                   ? gpu_textures_[textures[3]].view
                   : flat_normal_tex_.view;
      } else {
        view = (textures[4] != UINT32_MAX && textures[4] < gpu_textures_.size())
                   ? gpu_textures_[textures[4]].view
                   : gpu_textures_[textures[0]].view;
      }
      images[b] = {sampler_, view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
      writes[b] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
      writes[b].dstSet = material_sets_[index];
      writes[b].dstBinding = b;
      writes[b].descriptorCount = 1;
      writes[b].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
      writes[b].pImageInfo = &images[b];
    }
    vkUpdateDescriptorSets(r_.device_, 5, writes, 0, nullptr);
  }

  if (!guest_ && r_.gpu_driven_supported() && !std::getenv("SHIFT_NO_ARENA")) {
    // The GPU-driven world: arenas for the resident draws, bindless textures, compute culling.
    WorldGpu::Setup gs;
    gs.frame_layout = frame_layout_;
    gs.sampler = sampler_;
    gs.white = gpu_textures_[0].view;
    gs.black = gpu_textures_[1].view;
    gs.flat_normal = flat_normal_tex_.view;
    uint64_t vb_bytes = mem_budget.vertex_arena_bytes;
    if (uint64_t mb = 0; parse_env_u64("SHIFT_WORLD_ARENA_MB", mb) && mb >= 16 && mb <= 2048) vb_bytes = mb << 20;
    gs.vertex_capacity = uint32_t(vb_bytes / sizeof(WorldVertex));
    // Typical world meshes average ~1.5-2.0 indices per unique vertex; 2x gives >5x Colorado headroom
    // while halving static index arena VRAM (e.g. 85 MiB vs 341 MiB).
    gs.index_capacity = gs.vertex_capacity * 2;
    gs.retire = [this](std::function<void()> f) { retire(std::move(f)); };
    auto gw = std::make_unique<WorldGpu>(r_);
    std::string gerr;
    const auto wg_t0 = std::chrono::steady_clock::now();
    if (gw->init(gs, gerr)) {
      gpu_world_ = std::move(gw);
      if (auto hv = gpu_world_->hiz_raw_view()) r_.set_hiz_preview_view(hv);
    } else {
      notes_.push_back("GPU-driven world off: " + gerr);
    }
    pipeline_compile_ms_ +=
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - wg_t0).count();
  }
  if (guest_) return true;
  upload_ring_.r = &r_;
#ifdef __APPLE__
  // Keep MoltenVK 120 Hz frames smooth while draining newly streamed cliff/terrain textures quickly
  // (images are pre-created off-thread and transitions are batched into 2 barriers).
  upload_budget_ms_ = 0.95;
#elif defined(__ANDROID__)
  // Unified LPDDR5X on modern Android SoCs handles batched deferred copies quickly (images are
  // pre-created off-thread and transitions batch into 2 barriers); 1.1 ms keeps 60/120 Hz smooth
  // without 13 ms cmd_record spikes while draining newly streamed hill/terrain textures promptly.
  upload_budget_ms_ = 1.1;
#else
  upload_budget_ms_ = 1.8;  // <= 2.0 ms/frame streaming upload budget (override via SHIFT_UPLOAD_BUDGET_MS)
#endif
  if (const char* ub = std::getenv("SHIFT_UPLOAD_BUDGET_MS"); ub && *ub) {
    const double v = std::atof(ub);
    if (v >= 0.0 && v <= 50.0) upload_budget_ms_ = v;
  }
  // Eagerly pre-compile ALL RT/PT compute pipelines & RT scene during startup when RT is enabled
  // (eliminates 100+ ms Frame 0 lazy shader compilation & seq_ib submit_once stall).
  if (r_.rt_supported() && r_.active_rt_mode() != rt::RtMode::kOff) {
    std::string rt_err;
    const auto rt_t0 = std::chrono::steady_clock::now();
    if (!precompile_rt_pipelines(rt_err)) {
      notes_.push_back("RT startup pre-compile note: " + rt_err);
    }
    pipeline_compile_ms_ +=
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - rt_t0).count();
  }
  SceneHooks hooks;
  hooks.before = [this](VkCommandBuffer cmd) {
    ++world_frame_;
    const uint32_t fslot = r_.frame_slot();
    if (frame_sets_dip_[fslot]) frame_set_ = frame_sets_dip_[fslot];
    if (shadow_sets_[fslot]) shadow_set_ = shadow_sets_[fslot];
    if (shadow_sets_mid_[fslot]) shadow_set_mid_ = shadow_sets_mid_[fslot];
    if (shadow_sets_far_[fslot]) shadow_set_far_ = shadow_sets_far_[fslot];
    release_retired();
    pump_deferred_uploads(cmd);
    if (world_lit_) {
      // The drive / outdoor hub preview: both the player car and guest instances
      // (Event Car Select, Garage, Autoshow, AI/traffic) need world sun & up populated
      // even when draw_car_ is false (otherwise opaque_inst_ normalizes zero drive.xyz -> NaN!).
      for (int k = 0; k < 3; ++k) frame_.key_light[k] = world_sun_[k], frame_.drive[k] = world_up_[k];
      frame_.key_light[3] = 1.0f;
      frame_.fill_light[3] = 0.0f;
      frame_.options[0] = 1.0f;
      frame_.drive[3] = 1.0f;
      for (int k = 0; k < 3; ++k) frame_.tint[k] = frame_.reflect_tint[k] = 1.0f;
    } else {
      frame_.drive[3] = 0.0f;
    }
    apply_tod_to_frame();
    // Game-space basis in render space (columns 0..2 of world_transform_) + real time for water ripples.
    for (int k = 0; k < 3; ++k) {
      frame_.env_basis_x[k] = world_transform_[0 + k];
      frame_.env_basis_y[k] = world_transform_[4 + k];
      frame_.env_basis_z[k] = world_transform_[8 + k];
    }
    frame_.env_basis_x[3] = tod_real_time_;
    frame_.env_basis_y[3] = wind_dir_[0];
    frame_.env_basis_z[3] = wind_dir_[1];
    if (sky_ready_) record_sky_before(cmd);
    record_lights_before(cmd);
    const bool shadows = shadows_on();
    if (shadows) {
      place_shadow();
    } else {
      std::memset(frame_.shadow_matrix, 0, sizeof frame_.shadow_matrix);
      std::memset(frame_.shadow_matrix_mid, 0, sizeof frame_.shadow_matrix_mid);
      std::memset(frame_.shadow_matrix_far, 0, sizeof frame_.shadow_matrix_far);
      std::memset(frame_.shadow, 0, sizeof frame_.shadow);
      std::memset(frame_.shadow_bias, 0, sizeof frame_.shadow_bias);
      frame_.shadow_far_bias[0] = frame_.shadow_far_bias[1] = 0.0f;
      frame_.shadow_mid_bias[0] = frame_.shadow_mid_bias[1] = frame_.shadow_mid_bias[2] = 0.0f;
      frame_.shadow_mid_bias[3] = 2.0f;
      shadow_drawn_ = shadow_cars_ = 0;
    }
    // Cockpit near-clip distance in shadow_bias.y prevents exterior lamp/streetlamp glows bleeding into cockpit.
    frame_.shadow_bias[1] = cockpit_camera_active_ ? 2.1f : 0.0f;
    // Mikkelsen Hex-Tiling toggle in shadow_bias.z (organic Colorado terrain breakup on high/ultra).
    frame_.shadow_bias[2] = r_.graphics_settings().hex_tiling ? 1.0f : 0.0f;
    // Phase B SOTA frame params: car detail, brake rotor thermal glow, temporal jitter, SSR active.
    frame_.phase_b_params[0] = r_.graphics_settings().car_detail ? 1.0f : 0.0f;
    frame_.phase_b_params[1] = rotor_glow_;
    frame_.phase_b_params[2] = r_.stochastic_jitter();
    frame_.phase_b_params[3] = (r_.graphics_settings().ssr != modern::SsrQuality::kOff) ? 1.0f : 0.0f;
    // Frame-exact sun screen-space projection for optical god rays & lens flare in post.frag
    // plus view-space sun direction (valid at all camera angles) for Screen-Space Contact Shadows (SSCS).
    if (world_lit_ && r_.options_.post.enabled) {
      const float sx = world_sun_[0], sy = world_sun_[1], sz = world_sun_[2];
      const float slen = std::sqrt(sx * sx + sy * sy + sz * sz);
      if (slen > 1e-4f) {
        const float dx = sx / slen, dy = sy / slen, dz = sz / slen;
        const float px = frame_.eye[0] + dx * 1000.0f;
        const float py = frame_.eye[1] + dy * 1000.0f;
        const float pz = frame_.eye[2] + dz * 1000.0f;
        const float* vp = frame_.view_projection;
        const float cx = vp[0] * px + vp[4] * py + vp[8] * pz + vp[12];
        const float cy = vp[1] * px + vp[5] * py + vp[9] * pz + vp[13];
        const float cw = vp[3] * px + vp[7] * py + vp[11] * pz + vp[15];
        const float sun_up = dx * world_up_[0] + dy * world_up_[1] + dz * world_up_[2];
        const float elev_fade = std::clamp((sun_up + 0.02f) / 0.10f, 0.0f, 1.0f);
        // Reconstruct unit view-space sun direction from P * (V * dir).
        const float cdx = vp[0] * dx + vp[4] * dy + vp[8] * dz;
        const float cdy = vp[1] * dx + vp[5] * dy + vp[9] * dz;
        const float cdw = vp[3] * dx + vp[7] * dy + vp[11] * dz;
        const float p00 = std::fabs(r_.cam_proj00_) > 1e-4f ? r_.cam_proj00_ : 1.0f;
        const float p11 = std::fabs(r_.cam_proj11_) > 1e-4f ? r_.cam_proj11_ : -1.0f;
        const float svx = cdx / p00, svy = cdy / p11, svz = -cdw;
        const float svlen = std::sqrt(svx * svx + svy * svy + svz * svz);
        if (svlen > 1e-5f) {
          r_.options_.post.sun_view_dir[0] = svx / svlen;
          r_.options_.post.sun_view_dir[1] = svy / svlen;
          r_.options_.post.sun_view_dir[2] = svz / svlen;
        }
        r_.options_.post.sun_elev_vis = elev_fade;
        if (cw > 1e-4f && elev_fade > 0.001f) {
          const float nx = cx / cw, ny = cy / cw;
          r_.options_.post.sun_screen_uv[0] = nx * 0.5f + 0.5f;
          r_.options_.post.sun_screen_uv[1] = ny * 0.5f + 0.5f;
          const float off = std::max(std::fabs(nx) - 0.85f, std::fabs(ny) - 0.85f);
          const float edge_fade = std::clamp(1.0f - std::max(off, 0.0f) / 0.70f, 0.0f, 1.0f);
          r_.options_.post.sun_visibility = elev_fade * edge_fade;
        } else {
          r_.options_.post.sun_visibility = 0.0f;
        }
        // Populate Phase B Volumetric Sun Shafts / Aerial Perspective / Night Headlight Cones state.
        if (r_.graphics_settings().volumetric_fog != modern::VolumetricFog::kOff) {
          Renderer::VolumetricState vs{};
          // General 4x4 matrix inverse for column-major frame_.view_projection.
          const float* m = frame_.view_projection;
          float inv[16];
          inv[0] = m[5]*m[10]*m[15] - m[5]*m[11]*m[14] - m[9]*m[6]*m[15] + m[9]*m[7]*m[14] + m[13]*m[6]*m[11] - m[13]*m[7]*m[10];
          inv[4] = -m[4]*m[10]*m[15] + m[4]*m[11]*m[14] + m[8]*m[6]*m[15] - m[8]*m[7]*m[14] - m[12]*m[6]*m[11] + m[12]*m[7]*m[10];
          inv[8] = m[4]*m[9]*m[15] - m[4]*m[11]*m[13] - m[8]*m[5]*m[15] + m[8]*m[7]*m[13] + m[12]*m[5]*m[11] - m[12]*m[7]*m[9];
          inv[12] = -m[4]*m[9]*m[14] + m[4]*m[10]*m[13] + m[8]*m[5]*m[14] - m[8]*m[6]*m[13] - m[12]*m[5]*m[10] + m[12]*m[6]*m[9];
          inv[1] = -m[1]*m[10]*m[15] + m[1]*m[11]*m[14] + m[9]*m[2]*m[15] - m[9]*m[3]*m[14] - m[13]*m[2]*m[11] + m[13]*m[3]*m[10];
          inv[5] = m[0]*m[10]*m[15] - m[0]*m[11]*m[14] - m[8]*m[2]*m[15] + m[8]*m[3]*m[14] + m[12]*m[2]*m[11] - m[12]*m[3]*m[10];
          inv[9] = -m[0]*m[9]*m[15] + m[0]*m[11]*m[13] + m[8]*m[1]*m[15] - m[8]*m[3]*m[13] - m[12]*m[1]*m[11] + m[12]*m[3]*m[9];
          inv[13] = m[0]*m[9]*m[14] - m[0]*m[10]*m[13] - m[8]*m[1]*m[14] + m[8]*m[2]*m[13] + m[12]*m[1]*m[10] - m[12]*m[2]*m[9];
          inv[2] = m[1]*m[6]*m[15] - m[1]*m[7]*m[14] - m[5]*m[2]*m[15] + m[5]*m[3]*m[14] + m[13]*m[2]*m[7] - m[13]*m[3]*m[6];
          inv[6] = -m[0]*m[6]*m[15] + m[0]*m[7]*m[14] + m[4]*m[2]*m[15] - m[4]*m[3]*m[14] - m[12]*m[2]*m[7] + m[12]*m[3]*m[6];
          inv[10] = m[0]*m[5]*m[15] - m[0]*m[7]*m[13] - m[4]*m[1]*m[15] + m[4]*m[3]*m[13] + m[12]*m[1]*m[7] - m[12]*m[3]*m[5];
          inv[14] = -m[0]*m[5]*m[14] + m[0]*m[6]*m[13] + m[4]*m[1]*m[14] - m[4]*m[2]*m[13] - m[12]*m[1]*m[6] + m[12]*m[2]*m[5];
          inv[3] = -m[1]*m[6]*m[11] + m[1]*m[7]*m[10] + m[5]*m[2]*m[11] - m[5]*m[3]*m[10] - m[9]*m[2]*m[7] + m[9]*m[3]*m[6];
          inv[7] = m[0]*m[6]*m[11] - m[0]*m[7]*m[10] - m[4]*m[2]*m[11] + m[4]*m[3]*m[10] + m[8]*m[2]*m[7] - m[8]*m[3]*m[6];
          inv[11] = -m[0]*m[5]*m[11] + m[0]*m[7]*m[9] + m[4]*m[1]*m[11] - m[4]*m[3]*m[9] - m[8]*m[1]*m[7] + m[8]*m[3]*m[5];
          inv[15] = m[0]*m[5]*m[10] - m[0]*m[6]*m[9] - m[4]*m[1]*m[10] + m[4]*m[2]*m[9] + m[8]*m[1]*m[6] - m[8]*m[2]*m[5];
          const float det = m[0]*inv[0] + m[1]*inv[4] + m[2]*inv[8] + m[3]*inv[12];
          if (std::fabs(det) > 1e-12f) {
            const float inv_det = 1.0f / det;
            for (int k = 0; k < 16; ++k) vs.inv_view_proj[k] = inv[k] * inv_det;
          }
          std::memcpy(vs.shadow_matrix, frame_.shadow_matrix, sizeof vs.shadow_matrix);
          std::memcpy(vs.shadow_matrix_mid, frame_.shadow_matrix_mid, sizeof vs.shadow_matrix_mid);
          std::memcpy(vs.shadow_matrix_far, frame_.shadow_matrix_far, sizeof vs.shadow_matrix_far);
          vs.eye_time[0] = frame_.eye[0];
          vs.eye_time[1] = frame_.eye[1];
          vs.eye_time[2] = frame_.eye[2];
          vs.eye_time[3] = tod_real_time_;
          vs.sun_dir_vis[0] = dx;
          vs.sun_dir_vis[1] = dy;
          vs.sun_dir_vis[2] = dz;
          vs.sun_dir_vis[3] = elev_fade;
          const bool has_tod = frame_.sun_color[3] >= 0.0f;
          vs.sun_col_str[0] = has_tod ? std::max(frame_.fog_scatter[0], frame_.sun_color[0] * 0.75f) : 1.0f;
          vs.sun_col_str[1] = has_tod ? std::max(frame_.fog_scatter[1], frame_.sun_color[1] * 0.65f) : 0.80f;
          vs.sun_col_str[2] = has_tod ? std::max(frame_.fog_scatter[2], frame_.sun_color[2] * 0.50f) : 0.50f;
          vs.sun_col_str[3] = std::max(r_.options_.post.god_ray_strength, 0.42f);
          vs.fog_col_dens[0] = has_tod ? frame_.fog_color[0] : 0.09f;
          vs.fog_col_dens[1] = has_tod ? frame_.fog_color[1] : 0.14f;
          vs.fog_col_dens[2] = has_tod ? frame_.fog_color[2] : 0.15f;
          vs.fog_col_dens[3] = has_tod ? std::clamp(frame_.fog_params[0] * 2.2f, 0.0005f, 0.006f) : 0.0012f;
          vs.shadow_p[0] = frame_.shadow[0];
          vs.shadow_p[1] = frame_.shadow_mid_bias[1];
          vs.shadow_p[2] = vol_night_factor_;
          vs.shadow_p[3] = float(vol_beam_count_);
          vs.up_eyey[0] = world_up_[0];
          vs.up_eyey[1] = world_up_[1];
          vs.up_eyey[2] = world_up_[2];
          vs.up_eyey[3] = tod_eye_game_y_;
          vs.height_p[0] = frame_.fog_params[1];
          vs.height_p[1] = frame_.fog_params[2];
          vs.height_p[2] = frame_.fog_params[3];
          vs.height_p[3] = 0.0f;
          for (uint32_t bi = 0; bi < vol_beam_count_ && bi < 8u; ++bi) vs.beams[bi] = vol_beams_[bi];
          r_.set_volumetric_state(vs);
        }
      }
    }
    // Flush queued smashable prop index hides/restores before env-cubemap, mirror, Z-prepass,
    // shadows, and main world draws so smashed props vanish on the exact impact frame everywhere.
    flush_world_index_patches(cmd);
    if (world_lit_ && dyn_env_ready_) {
      record_env_and_mirror(cmd);
    }
    frame_.shadow_far_bias[2] = (dyn_env_bound_ && dyn_env_initialized_) ? 1.0f : 0.0f;
    frame_.shadow_far_bias[3] = mirror_valid_ ? 1.0f : 0.0f;
    update_frame(cmd);
    record_world_cull(cmd);
    // Pack traffic / AI car instances for hardware instancing (main pass + shadow pass).
    if (!instances_.empty() && car_inst_buf_.ready()) {
      auto* dst = static_cast<CarInstanceGpu*>(car_inst_buf_.data());
      thread_local std::vector<Showroom*> groups;
      groups.clear();
      for (const auto& in : instances_) {
        if (in.car && std::find(groups.begin(), groups.end(), in.car) == groups.end()) groups.push_back(in.car);
      }
      uint32_t written = 0;
      for (Showroom* g : groups) {
        auto write_one = [&](const Instance& in) {
          if (written >= kMaxCarInstances) return;
          CarInstanceGpu& ci = dst[written++];
          std::memcpy(ci.model, in.model, sizeof ci.model);
          for (int k = 0; k < 3; ++k) ci.stripe[k] = g->stripe_[k];
          // CAR-29: Per-instance paint finish override in stripe.w (0 = default, 1..8 = PaintFinish + 1).
          ci.stripe[3] = (in.paint_finish >= 0 && in.paint_finish < int(cars::PaintFinish::kCount))
                             ? float(int(in.paint_finish) + 1)
                             : 0.0f;
          const float fa = std::clamp(in.fade_alpha, 0.0f, 1.0f);
          ci.pad[0] = fa;
          // Pack per-instance 4 damage zones (6-bit each -> exact 24-bit int in float32),
          // scratch intensity, and (body_dirt, tyre_dirt) (8-bit each -> exact 16-bit int in float32).
          const uint32_t dz0 = uint32_t(std::clamp(int(std::lround(in.damage_zones[0] * 63.0f)), 0, 63));
          const uint32_t dz1 = uint32_t(std::clamp(int(std::lround(in.damage_zones[1] * 63.0f)), 0, 63));
          const uint32_t dz2 = uint32_t(std::clamp(int(std::lround(in.damage_zones[2] * 63.0f)), 0, 63));
          const uint32_t dz3 = uint32_t(std::clamp(int(std::lround(in.damage_zones[3] * 63.0f)), 0, 63));
          ci.pad[1] = float(dz0 | (dz1 << 6u) | (dz2 << 12u) | (dz3 << 18u));
          ci.pad[2] = std::clamp(in.damage_scratch, 0.0f, 1.0f);
          const uint32_t bd8 = uint32_t(std::clamp(int(std::lround(in.body_dirt * 255.0f)), 0, 255));
          const uint32_t td8 = uint32_t(std::clamp(int(std::lround(in.tyre_dirt * 255.0f)), 0, 255));
          ci.pad[3] = float(bd8 | (td8 << 8u));
          const drive::LampShaderVectors& active_lamps = in.has_lamps ? in.lamps : g->lamp_vectors_;
          for (uint32_t ch = 0; ch < 30; ++ch) {
            if (ch == 0) {
              if (in.has_paint) {
                ci.lamp_rgb[0][0] = in.paint_rgb[0];
                ci.lamp_rgb[0][1] = in.paint_rgb[1];
                ci.lamp_rgb[0][2] = in.paint_rgb[2];
                ci.lamp_rgb[0][3] = 1.0f;
              } else {
                ci.lamp_rgb[0][0] = ci.lamp_rgb[0][1] = ci.lamp_rgb[0][2] = ci.lamp_rgb[0][3] = 0.0f;
              }
            } else {
              const auto rgb = drive::evaluate_lamp_emission(static_cast<drive::LampChannel>(ch), active_lamps,
                                                             g->lamp_colors_);
              ci.lamp_rgb[ch][0] = rgb[0] * fa, ci.lamp_rgb[ch][1] = rgb[1] * fa, ci.lamp_rgb[ch][2] = rgb[2] * fa,
              ci.lamp_rgb[ch][3] = 1.0f;
            }
          }
        };
        // Pack fully opaque instances first (fast batched draw), then fading instances.
        for (const auto& in : instances_)
          if (in.car == g && in.fade_alpha >= 0.99f) write_one(in);
        for (const auto& in : instances_)
          if (in.car == g && in.fade_alpha < 0.99f) write_one(in);
      }
      ++car_inst_buf_.ver;
      dyn_sync(car_inst_buf_, VkDeviceSize(written) * sizeof(CarInstanceGpu));
    } else if (!instances_.empty()) {
      // Fallback per-guest frame upload when instanced SSBO is unavailable.
      std::vector<Showroom*> seen;
      for (const auto& in : instances_) {
        if (!in.car || !in.car->frame_buffer_.ready() ||
            std::find(seen.begin(), seen.end(), in.car) != seen.end())
          continue;
        seen.push_back(in.car);
        in.car->frame_ = frame_;
        for (int i = 0; i < 4; ++i) in.car->frame_.stripe[i] = in.car->stripe_[i];
        const bool guest_has_dyn =
            dyn_env_bound_ && dyn_env_initialized_ && dyn_env_.view && in.car->bound_dyn_env_view_ == dyn_env_.view;
        in.car->frame_.shadow_far_bias[2] = guest_has_dyn ? 1.0f : 0.0f;
        in.car->frame_.shadow_far_bias[3] = 0.0f;
        in.car->update_frame(cmd);
        if (shadows && in.car->shadow_sets_[fslot]) {
          in.car->shadow_set_ = in.car->shadow_sets_[fslot];
          in.car->shadow_frame_ = shadow_frame_;
          in.car->write_frame_ubo(in.car->shadow_frame_buffer_, fslot, in.car->shadow_frame_);
          if (in.car->shadow_sets_mid_[fslot]) {
            in.car->shadow_set_mid_ = in.car->shadow_sets_mid_[fslot];
            in.car->shadow_frame_mid_ = shadow_frame_mid_;
            in.car->write_frame_ubo(in.car->shadow_frame_mid_buffer_, fslot, in.car->shadow_frame_mid_);
          }
          if (in.car->shadow_sets_far_[fslot]) {
            in.car->shadow_set_far_ = in.car->shadow_sets_far_[fslot];
            in.car->shadow_frame_far_ = shadow_frame_far_;
            in.car->write_frame_ubo(in.car->shadow_frame_far_buffer_, fslot, in.car->shadow_frame_far_);
          }
        }
      }
    }
    if (shadows) {
      write_frame_ubo(shadow_frame_buffer_, fslot, shadow_frame_);
      if (shadow_frame_mid_buffer_.ready())
        write_frame_ubo(shadow_frame_mid_buffer_, fslot, shadow_frame_mid_);
      if (shadow_frame_far_buffer_.ready())
        write_frame_ubo(shadow_frame_far_buffer_, fslot, shadow_frame_far_);
      record_shadow(cmd);
      r_.mark(cmd, "shadows");
    }
    if (r_.active_rt_mode() != rt::RtMode::kOff) {
      if (!rt_scene_ && !rt_init_failed_) {
        auto sc = std::make_unique<RtScene>(r_);
        std::string rt_err;
        if (sc->init([this](std::function<void()> fn) { retire(std::move(fn)); }, rt_err)) {
          rt_scene_ = std::move(sc);
        } else {
          rt_init_failed_ = true;
          notes_.push_back("RT scene init failed: " + rt_err);
        }
      }
      if (rt_scene_ && rt_scene_->ready()) {
        rt_scene_->record_update(cmd, *this);
        r_.mark(cmd, "rt_bvh");
      }
    }
    const uint32_t cur_tgen = r_.target_recreate_count();
    if (vfx_ready_ && particle_set_ && r_.depth_resolved_view() &&
        (r_.depth_resolved_view() != particle_bound_depth_ || particle_bound_target_gen_ != cur_tgen)) {
      particle_bound_depth_ = r_.depth_resolved_view();
      particle_bound_target_gen_ = cur_tgen;
      // WLD-31: Bind dedicated NEAREST + CLAMP_TO_EDGE depth sampler for D32_SFLOAT scene_depth.
      VkDescriptorImageInfo depth_info{particle_depth_sampler_ ? particle_depth_sampler_ : particle_sampler_,
                                       particle_bound_depth_,
                                       VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL};
      VkWriteDescriptorSet wd{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
      wd.dstSet = particle_set_;
      wd.dstBinding = 1;
      wd.descriptorCount = 1;
      wd.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
      wd.pImageInfo = &depth_info;
      vkUpdateDescriptorSets(r_.device_, 1, &wd, 0, nullptr);
    }
  };
  hooks.draw_z_prepass = [this](VkCommandBuffer cmd) {
    record_z_prepass(cmd);
  };
  hooks.draw = [this](VkCommandBuffer cmd) {
    car_draws_ = 0;
    r_.mark(cmd, "setup");
    // Draw opaque player car + nearby opponent cars BEFORE world opaque to prime
    // hardware LRZ / early-Z over the ~15-25% foreground silhouette covered by cars.
    record_driver_draw(cmd);
    if (!guest_) r_.mark(cmd, "driver");
    const VkPipeline car_op = (r_.z_prepass() && opaque_after_z_) ? opaque_after_z_ : opaque_;
    if (draw_car_) record_draws(cmd, car_op, glass_, 1);
    if (!guest_) r_.mark(cmd, "car_player");
    // record_z_prepass renders world + player car (draws_) only, so instanced
    // opponents must keep standard depth testing instead of VK_COMPARE_OP_EQUAL.
    record_all_instances(cmd, false, 1);
    if (!guest_) r_.mark(cmd, "car_inst");
    record_world_opaque(cmd);
    if (!guest_) r_.mark(cmd, "world_opaque");
    // WLD-05: Draw opaque/cutout debris, rigid .pgeo props & spectators pre-sky; draw
    // alpha-blended balloon flames, festival searchlights & fading debris post-sky.
    record_debris_opaque(cmd);
    record_showcase_draw(cmd);
    if (world_textured_ && sky_ready_ && !sky_hidden_) {
      record_sky_draw(cmd);
      r_.mark(cmd, "sky");
    }
    record_world_blended(cmd);
    record_debris_blended(cmd);
    if (!guest_) r_.mark(cmd, "world_blended");
    // Draw tire skidmarks and car contact shadows AFTER blended road decals/transitions
    // (before car glass) so road transitions never paint over skidmarks or contact shadows.
    record_skidmarks_draw(cmd);
    record_contact_shadows(cmd);
    r_.mark(cmd, "contact_shadow");
    // CAR-19: Sort transparent car glass back-to-front relative to the camera eye.
    // In cockpit view, draw all rival/traffic glass first and player interior glass last.
    // In exterior view, draw farther rivals -> player car -> closer rivals.
    if (cockpit_camera_active_) {
      record_all_instances(cmd, r_.z_prepass(), 2, 0);
      if (draw_car_) record_draws(cmd, car_op, glass_, 2);
    } else {
      record_all_instances(cmd, r_.z_prepass(), 2, 1);
      if (draw_car_) record_draws(cmd, car_op, glass_, 2);
      record_all_instances(cmd, r_.z_prepass(), 2, 2);
    }
    record_glows_draw(cmd);
    r_.mark(cmd, "car_glass");
  };
  hooks.has_particles = [this]() -> bool {
    return vfx_ready_ && (particle_alpha_count_ > 0 || particle_add_count_ > 0);
  };
  hooks.particle_render_area = [this](uint32_t rw, uint32_t rh, VkRect2D& out) -> bool {
    return compute_particle_render_area(rw, rh, out);
  };
  hooks.draw_particles = [this](VkCommandBuffer cmd) {
    record_particles_draw(cmd);
  };
  hooks.build_hiz = [this](VkCommandBuffer cmd, VkImageView dv, uint32_t w, uint32_t h, bool rev) {
    if (arena_on() && gpu_world_) gpu_world_->record_hiz(cmd, dv, w, h, rev);
  };
  hooks.record_rt = [this](VkCommandBuffer cmd, VkImage hdr_img, VkImageView hdr_view, VkImageView depth_view,
                           VkImageView motion_view, uint32_t w, uint32_t h) {
    if (r_.active_rt_mode() == rt::RtMode::kOff || !rt_scene_ || !rt_scene_->ready()) return;
    if (!rt_pipeline_ && !rt_init_failed_) {
      auto pipe = std::make_unique<RtPipeline>(r_);
      VkDescriptorSetLayout bl_layout = gpu_world_ ? gpu_world_->bindless_layout() : VK_NULL_HANDLE;
      VkImageView fb_white = !gpu_textures_.empty() ? gpu_textures_[0].view : VK_NULL_HANDLE;
      std::string rt_err;
      // Pass VK_NULL_HANDLE so RtPipeline binds its own immutable linear_sampler_ on fallback
      // layouts and never holds a dangling reference if Showroom::rebuild_sampler() replaces sampler_.
      if (pipe->init(bl_layout, VK_NULL_HANDLE, fb_white, rt_err,
                     [this](std::function<void()> fn) { retire(std::move(fn)); })) {
        rt_pipeline_ = std::move(pipe);
      } else {
        rt_init_failed_ = true;
        add_note("RT pipeline init failed: " + rt_err);
      }
    }
    if (rt_pipeline_ && rt_pipeline_->ready()) {
      rt_pipeline_->record(cmd, *this, *rt_scene_, hdr_img, hdr_view, depth_view, motion_view, w, h);
    }
  };
  hooks.on_scene_format_changed = [this](std::string& err) -> bool { return rebuild_msaa_pipelines(err); };
  hooks.clear[0] = 0.09f;
  hooks.clear[1] = 0.095f;
  hooks.clear[2] = 0.105f;
  r_.set_scene(hooks);
  return true;
}


bool Showroom::create_dyn_buffer(DynBuffer& d, VkDeviceSize cap, std::string& error, VkBufferUsageFlags usage) {
  const VkMemoryPropertyFlags host_flags = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
  d.cap = cap;
  if (!r_.create_buffer(cap * Renderer::kFramesInFlight, usage, host_flags, d.buf) ||
      vmaMapMemory(r_.allocator_, d.buf.allocation, &d.gpu) != VK_SUCCESS) {
    error = "dynamic vertex buffer";
    d.gpu = nullptr;
    return false;
  }
  d.cpu.assign(size_t(cap), 0);
  d.ver = 1;
  for (auto& v : d.slot_ver) v = 0;
  return true;
}

void Showroom::destroy_dyn_buffer(DynBuffer& d) {
  if (d.gpu) vmaUnmapMemory(r_.allocator_, d.buf.allocation);
  d.gpu = nullptr;
  r_.destroy_buffer(d.buf);
  d.cpu.clear();
}

VkDeviceSize Showroom::dyn_sync(DynBuffer& d, VkDeviceSize used_bytes) {
  const uint32_t slot = r_.frame_slot();
  const VkDeviceSize at = d.cap * slot;
  if (d.slot_ver[slot] != d.ver && d.gpu) {
    // This slot's previous frame is done (draw_frame waited its fence).
    std::memcpy(static_cast<uint8_t*>(d.gpu) + at, d.cpu.data(), size_t(std::min(used_bytes, d.cap)));
    d.slot_ver[slot] = d.ver;
  }
  return at;
}

Showroom::UploadRingGuard::~UploadRingGuard() {
  if (!r || !r->allocator_) return;
  for (auto& s : slots) {
    if (s.mapped) {
      vmaUnmapMemory(r->allocator_, s.staging.allocation);
      s.mapped = nullptr;
    }
    r->destroy_buffer(s.staging);
    s.capacity = 0;
  }
}

bool Showroom::init_minimal_for_precompile() {
  vertices_.assign(3, bake::Vertex{});
  indices_ = {0, 1, 2};
  textures_.clear();
  textures_.push_back({nullptr});  // 0: built-in white
  textures_.push_back({nullptr});  // 1: built-in black
  draws_.clear();
  far_draws_.clear();
  shadow_body_first_ = 0;
  shadow_body_count_ = 0;
  shadow_wheel_slices_.clear();
  Draw d{};
  d.first_index = 0;
  d.index_count = 3;
  d.textures = {0, 0, 1, UINT32_MAX, UINT32_MAX};
  draws_.push_back(d);
  return true;
}

bool Showroom::precompile_rt_pipelines(std::string& error) {
  if (!r_.rt_supported()) return true;
  if (!rt_scene_ && !rt_init_failed_) {
    auto sc = std::make_unique<RtScene>(r_);
    if (sc->init([this](std::function<void()> fn) { retire(std::move(fn)); }, error)) {
      rt_scene_ = std::move(sc);
    } else {
      rt_init_failed_ = true;
      return false;
    }
  }
  if (!rt_pipeline_ && !rt_init_failed_) {
    auto pipe = std::make_unique<RtPipeline>(r_);
    VkDescriptorSetLayout bl_layout = gpu_world_ ? gpu_world_->bindless_layout() : VK_NULL_HANDLE;
    VkImageView fb_white = !gpu_textures_.empty() ? gpu_textures_[0].view : VK_NULL_HANDLE;
    if (pipe->init(bl_layout, VK_NULL_HANDLE, fb_white, error,
                   [this](std::function<void()> fn) { retire(std::move(fn)); })) {
      rt_pipeline_ = std::move(pipe);
    } else {
      rt_init_failed_ = true;
      return false;
    }
  }
  return true;
}

bool Showroom::prewarm_rt_targets(uint32_t width, uint32_t height) {
  if (!rt_pipeline_ || !rt_pipeline_->ready()) return true;
  return rt_pipeline_->prewarm_targets(width, height);
}

void Showroom::queue_deferred_world_texture(std::shared_ptr<const WorldTextureData> tex) {
  if (!tex || tex->texture.levels.empty()) return;
  const uint32_t rec = tex->record;
  {
    std::lock_guard<std::mutex> lock(world_textures_mutex_);
    if (world_textures_.count(rec)) return;
  }
  {
    std::lock_guard<std::mutex> qlock(deferred_uploads_mutex_);
    if (queued_deferred_records_.count(rec)) return;
  }
  DeferredWorldTexture entry;
  entry.data = std::move(tex);
  if (entry.data && entry.data->cutout_alpha >= 0) {
    std::lock_guard<std::mutex> clock(cutout_cache_mutex_);
    cutout_cache_[entry.data->record] = (entry.data->cutout_alpha != 0);
  }
  VkDeviceSize total = 0;
  entry.levels = texture_chain(entry.data->texture, total);
  if (!entry.levels) return;
  const auto cap = texture_cap();
  entry.skip = modern::texture_levels_to_skip(entry.data->texture.levels[0].width,
                                              entry.data->texture.levels[0].height, entry.levels, cap);
  bake::Texture converted;
  std::string conversion_error;
  if (!prepare_texture_upload(entry.data->texture, entry.data->srgb, entry.levels, entry.skip,
                              converted, conversion_error)) {
    add_note(std::move(conversion_error));
    return;
  }
  if (!converted.levels.empty()) {
    auto data = std::make_shared<WorldTextureData>();
    data->record = rec;
    data->cutout_alpha = entry.data->cutout_alpha;
    data->srgb = converted.srgb;
    data->texture = std::move(converted);
    entry.levels = uint32_t(data->texture.levels.size());
    entry.skip = 0;
    entry.data = std::move(data);
  }
  // Pre-create VkImage + VkImageView off the render thread (thread-safe Vulkan/VMA device calls)
  // so pump_deferred_uploads() does zero MTLTexture/vmaCreateImage work on the 120 Hz render thread.
  // On Emscripten WebGPU, GPUDevice lives exclusively on the render pthread; pump_deferred_uploads()
  // creates the image on that thread when entry.precreated.image is null.
#ifndef __EMSCRIPTEN__
  if (r_.device_ && r_.allocator_) {
    std::string why;
    if (!create_texture_image(entry.data->texture, entry.data->srgb, entry.levels, entry.precreated, why,
                              entry.skip)) {
      r_.destroy_image(entry.precreated);
      entry.precreated = {};
    }
  }
#endif
  std::lock_guard<std::mutex> lock(deferred_uploads_mutex_);
  if (!queued_deferred_records_.insert(rec).second) {
    if (entry.precreated.image) r_.destroy_image(entry.precreated);
    return;
  }
  deferred_world_textures_.push_back(std::move(entry));
}

size_t Showroom::deferred_upload_queue_size() const {
  std::lock_guard<std::mutex> lock(deferred_uploads_mutex_);
  return deferred_world_textures_.size();
}

bool Showroom::has_or_queued_world_texture(uint32_t record) const {
  if (record == kNoWorldTexture) return false;
  {
    std::lock_guard<std::mutex> lock(world_textures_mutex_);
    if (world_textures_.count(record)) return true;
  }
  std::lock_guard<std::mutex> qlock(deferred_uploads_mutex_);
  return queued_deferred_records_.count(record) != 0;
}

void Showroom::pump_deferred_uploads(VkCommandBuffer cmd) {
  {
    std::lock_guard<std::mutex> lock(deferred_uploads_mutex_);
    if (deferred_world_textures_.empty()) return;
  }
  constexpr VkDeviceSize kDefaultRingBytes = 4ull << 20;  // 4 MiB per frame-in-flight ring slot
  const uint32_t slot_idx = r_.frame_slot() % Renderer::kFramesInFlight;
  UploadRingSlot& ring = upload_ring_.slots[slot_idx];
  if (!ring.mapped) {
    if (!r_.create_buffer(kDefaultRingBytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                          VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, ring.staging) ||
        vmaMapMemory(r_.allocator_, ring.staging.allocation, &ring.mapped) != VK_SUCCESS) {
      ring.mapped = nullptr;
      r_.destroy_buffer(ring.staging);
      return;
    }
    ring.capacity = kDefaultRingBytes;
  }
#ifdef __ANDROID__
  constexpr VkDeviceSize kMaxFrameBytes = 1ull << 20;  // 1 MiB/frame cap avoids 120 Hz DMA & cmd_record spikes
  constexpr uint32_t kMaxTexturesPerFrame = 4;
#elif defined(__APPLE__)
  constexpr VkDeviceSize kMaxFrameBytes = 2ull << 20;  // 2 MiB/frame cap to prevent MoltenVK streaming spikes
  constexpr uint32_t kMaxTexturesPerFrame = 6;
#else
  constexpr VkDeviceSize kMaxFrameBytes = 16ull << 20;  // 16 MiB/frame on desktop PCIe
  constexpr uint32_t kMaxTexturesPerFrame = 48;
#endif
  const auto budget_t0 = std::chrono::steady_clock::now();
  VkDeviceSize cursor = 0;
  struct PendingCopy {
    uint32_t record = 0;
    GpuTexture image;
    VkDescriptorSet set = VK_NULL_HANDLE;
    uint32_t kept_levels = 0;
    uint32_t first_copy = 0;
    uint32_t copy_count = 0;
    VkDeviceSize kept_bytes = 0;
  };
  std::vector<PendingCopy> batch;
  batch.reserve(kMaxTexturesPerFrame);
  std::vector<VkBufferImageCopy> all_copies;
  all_copies.reserve(size_t(kMaxTexturesPerFrame) * 10u);
  std::vector<uint32_t> uploaded_records;
  uploaded_records.reserve(kMaxTexturesPerFrame);

  for (;;) {
    if (batch.size() >= kMaxTexturesPerFrame) break;
    if (upload_budget_ms_ > 0.0 && !batch.empty()) {
      const double elapsed_ms =
          std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - budget_t0).count();
      if (elapsed_ms >= upload_budget_ms_) break;
    }
    DeferredWorldTexture entry;
    {
      std::lock_guard<std::mutex> lock(deferred_uploads_mutex_);
      if (deferred_world_textures_.empty()) break;
      entry = std::move(deferred_world_textures_.front());
      deferred_world_textures_.pop_front();
      if (entry.data) queued_deferred_records_.erase(entry.data->record);
    }
    if (!entry.data || entry.data->texture.levels.empty()) {
      if (entry.precreated.image) r_.destroy_image(entry.precreated);
      continue;
    }
    bool already_resident = false;
    {
      std::lock_guard<std::mutex> lock(world_textures_mutex_);
      already_resident = (world_textures_.count(entry.data->record) != 0);
    }
    if (!already_resident) {
      for (const auto& pc : batch) {
        if (pc.record == entry.data->record) {
          already_resident = true;
          break;
        }
      }
    }
    if (already_resident) {
      if (entry.precreated.image) r_.destroy_image(entry.precreated);
      continue;
    }
    uint32_t levels = entry.levels;
    if (!levels) {
      VkDeviceSize total = 0;
      levels = texture_chain(entry.data->texture, total);
    }
    if (!levels) {
      if (entry.precreated.image) r_.destroy_image(entry.precreated);
      continue;
    }
    uint32_t skip = entry.skip;
    if (skip >= levels) {
      skip = modern::texture_levels_to_skip(entry.data->texture.levels[0].width,
                                            entry.data->texture.levels[0].height, levels, texture_cap());
    }
    if (skip >= levels) skip = levels - 1;
    VkDeviceSize kept = 0;
    for (uint32_t l = skip; l < levels; ++l) kept += entry.data->texture.levels[l].data.size();
    const VkDeviceSize aligned_cursor = (cursor + 15ull) & ~15ull;
    if (cursor > 0 && (aligned_cursor + kept > kMaxFrameBytes || aligned_cursor + kept > ring.capacity)) {
      // Put back at front for next frame so we never stall or exceed frame/ring budget.
      std::lock_guard<std::mutex> lock(deferred_uploads_mutex_);
      queued_deferred_records_.insert(entry.data->record);
      deferred_world_textures_.push_front(std::move(entry));
      break;
    }
    if (aligned_cursor + kept > ring.capacity) {
      // Single texture larger than 4 MiB: grow this slot's ring buffer cleanly (slot fence already signaled).
      vmaUnmapMemory(r_.allocator_, ring.staging.allocation);
      ring.mapped = nullptr;
      r_.destroy_buffer(ring.staging);
      ring.capacity = 0;
      const VkDeviceSize new_cap =
          std::max<VkDeviceSize>(kDefaultRingBytes, VkDeviceSize((uint64_t(kept) + 65535ull) & ~65535ull));
      if (!r_.create_buffer(new_cap, VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, ring.staging) ||
          vmaMapMemory(r_.allocator_, ring.staging.allocation, &ring.mapped) != VK_SUCCESS) {
        ring.mapped = nullptr;
        r_.destroy_buffer(ring.staging);
        std::lock_guard<std::mutex> lock(deferred_uploads_mutex_);
        queued_deferred_records_.insert(entry.data->record);
        deferred_world_textures_.push_front(std::move(entry));
        break;
      }
      ring.capacity = new_cap;
    }

    GpuTexture image = entry.precreated;
    entry.precreated = {};
    std::string why;
    if (!image.image) {
      if (!create_texture_image(entry.data->texture, entry.data->srgb, levels, image, why, skip)) {
        r_.destroy_image(image);
        add_note("deferred world texture " + entry.data->texture.name + ": " + why);
        continue;
      }
    }
    VkDescriptorSet set = VK_NULL_HANDLE;
    if (!gpu_world_) {
      const bool is_cut = (entry.data->cutout_alpha > 0);
      if (!create_world_single_set(image.view, set, why, is_cut)) {
        r_.destroy_image(image);
        add_note("deferred world texture " + entry.data->texture.name + ": " + why);
        continue;
      }
    }

    VkDeviceSize write_at = aligned_cursor;
    auto* dst = static_cast<uint8_t*>(ring.mapped);
    const uint32_t first_copy = uint32_t(all_copies.size());
    for (uint32_t l = skip; l < levels; ++l) {
      const auto& level = entry.data->texture.levels[l];
      std::memcpy(dst + write_at, level.data.data(), level.data.size());
      VkBufferImageCopy copy{};
      copy.bufferOffset = write_at;
      copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, l - skip, 0, 1};
      copy.imageExtent = {level.width, level.height, 1};
      all_copies.push_back(copy);
      write_at += level.data.size();
    }
    PendingCopy pc{};
    pc.record = entry.data->record;
    pc.image = image;
    pc.set = set;
    pc.kept_levels = levels - skip;
    pc.first_copy = first_copy;
    pc.copy_count = uint32_t(all_copies.size()) - first_copy;
    pc.kept_bytes = kept;
    batch.push_back(pc);
    uploaded_records.push_back(pc.record);
    cursor = write_at;
  }

  const uint32_t uploaded_count = uint32_t(batch.size());
  if (uploaded_count > 0) {
    // Batch all pre-copy and post-copy layout transitions into 2 pipeline barriers instead of 2*N.
    std::vector<VkImageMemoryBarrier2> barriers(uploaded_count);
    for (uint32_t i = 0; i < uploaded_count; ++i) {
      VkImageMemoryBarrier2& b = barriers[i];
      b = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
      b.srcStageMask = VK_PIPELINE_STAGE_2_NONE;
      b.dstStageMask = VK_PIPELINE_STAGE_2_COPY_BIT;
      b.dstAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
      b.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
      b.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
      b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
      b.image = batch[i].image.image;
      b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, batch[i].kept_levels, 0, 1};
    }
    VkDependencyInfo dep{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    dep.imageMemoryBarrierCount = uploaded_count;
    dep.pImageMemoryBarriers = barriers.data();
    vkCmdPipelineBarrier2(cmd, &dep);

    for (uint32_t i = 0; i < uploaded_count; ++i) {
      vkCmdCopyBufferToImage(cmd, ring.staging.buffer, batch[i].image.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                             batch[i].copy_count, all_copies.data() + batch[i].first_copy);
    }

    for (uint32_t i = 0; i < uploaded_count; ++i) {
      VkImageMemoryBarrier2& b = barriers[i];
      b.srcStageMask = VK_PIPELINE_STAGE_2_COPY_BIT;
      b.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
      b.dstStageMask = VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
      b.dstAccessMask = VK_ACCESS_2_SHADER_SAMPLED_READ_BIT;
      b.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
      b.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    }
    vkCmdPipelineBarrier2(cmd, &dep);

    VkDeviceSize total_kept = 0;
    {
      std::lock_guard<std::mutex> lock(world_textures_mutex_);
      for (const auto& pc : batch) {
        world_textures_[pc.record] = pc.image;
        if (pc.set) world_sets_[pc.record] = pc.set;
        world_lru_.insert(pc.record, pc.image.bytes, world_frame_);
        if (gpu_world_) gpu_world_->add_texture(pc.record, pc.image.view);
        total_kept += pc.kept_bytes;
      }
      ++world_upload_gen_;
    }
    world_staging_bytes_.fetch_add(uint64_t(total_kept), std::memory_order_relaxed);
  }
  if (uploaded_count > 0 && arena_on()) {
    bool needs_table_refresh = gpu_table_refresh_pending_ || (gpu_table_white_ > 0 || gpu_table_layer_fallback_ > 0);
    if (!needs_table_refresh && !gpu_table_missing_textures_.empty()) {
      for (uint32_t rec : uploaded_records) {
        if (gpu_table_missing_textures_.count(rec)) {
          needs_table_refresh = true;
          break;
        }
      }
    }
    if (needs_table_refresh) {
      bool queue_empty = false;
      {
        std::lock_guard<std::mutex> lock(deferred_uploads_mutex_);
        queue_empty = deferred_world_textures_.empty();
      }
      if (queue_empty || (world_frame_ & 3ull) == 0ull) {
        gpu_table_refresh_pending_ = false;
        gpu_table_dirty_ = true;
      } else {
        gpu_table_refresh_pending_ = true;
      }
    }
  } else if (gpu_table_refresh_pending_ && arena_on()) {
    gpu_table_refresh_pending_ = false;
    gpu_table_dirty_ = true;
  }
}

bool Showroom::rebuild_sampler(std::string& error) {
  if (!r_.device_ || !sampler_) return true;
  r_.wait_idle();
  VkSamplerCreateInfo si{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
  si.magFilter = VK_FILTER_LINEAR;
  si.minFilter = VK_FILTER_LINEAR;
  si.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
  si.addressModeU = si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_REPEAT;
  si.maxLod = r_.sampler_max_lod();
  si.mipLodBias = r_.sampler_mip_bias();
  if (r_.sampler_anisotropy() > 1.0f) {
    si.anisotropyEnable = VK_TRUE;
    si.maxAnisotropy = r_.sampler_anisotropy();
  }
  VkSampler next_sampler = VK_NULL_HANDLE;
  VK_TRY(vkCreateSampler(r_.device_, &si, nullptr, &next_sampler), "rebuild sampler");
  VkSampler old_sampler = sampler_;
  sampler_ = next_sampler;

  if (gpu_world_) gpu_world_->set_sampler(sampler_);

  // Rebind car material descriptor sets (preserving active custom livery on paint binding 2).
  if (!gpu_textures_.empty()) {
    const VkImageView fb = gpu_textures_[0].view;
    const VkImageView fb_black = gpu_textures_.size() > 1 ? gpu_textures_[1].view : fb;
    const VkImageView fb_norm = flat_normal_tex_.view ? flat_normal_tex_.view : fb;
    std::set<uint32_t> custom_livery_descs;
    if (custom_livery_active_ && custom_livery_img_.view) {
      for (const auto& d : draws_) {
        if (MaterialClass(uint32_t(d.push.params[0] + 0.5f)) == MaterialClass::kPaint) {
          custom_livery_descs.insert(d.descriptor);
        }
      }
    }
    for (const auto& [key, idx] : descriptor_by_textures_) {
      if (idx >= material_sets_.size() || !material_sets_[idx]) continue;
      const bool use_custom_livery = custom_livery_descs.count(idx) != 0;
      VkDescriptorImageInfo imgs[5];
      VkWriteDescriptorSet writes[5]{};
      for (uint32_t b = 0; b < 5; ++b) {
        VkImageView view = (b == 3) ? fb_norm : (b == 4 ? fb_black : fb);
        if (b == 2 && use_custom_livery) {
          view = custom_livery_img_.view;
        } else if (key[b] != UINT32_MAX && key[b] < gpu_textures_.size() && gpu_textures_[key[b]].view) {
          view = gpu_textures_[key[b]].view;
        }
        imgs[b] = {sampler_, view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        writes[b] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        writes[b].dstSet = material_sets_[idx];
        writes[b].dstBinding = b;
        writes[b].descriptorCount = 1;
        writes[b].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        writes[b].pImageInfo = &imgs[b];
      }
      vkUpdateDescriptorSets(r_.device_, 5, writes, 0, nullptr);
    }
  }

  // Rebind frame sets (env cube, static cube, cookie, mirror, dirt/glass).
  if (gpu_textures_.size() >= 2) {
    const VkImageView main_cube_view =
        bound_dyn_env_view_ ? bound_dyn_env_view_
                            : ((dyn_env_bound_ && dyn_env_.view) ? dyn_env_.view : environment_.view);
    const VkImageView main_mirror_view =
        (dyn_env_ready_ && mirror_tex_.view) ? mirror_tex_.view : gpu_textures_[1].view;
    for (uint32_t s = 0; s < Renderer::kFramesInFlight; ++s) {
      if (frame_sets_dip_[s]) {
        write_frame_set(frame_sets_dip_[s], s, frame_buffer_.buf.buffer, frame_buffer_.offset(s), main_cube_view,
                        sampler_, headlight_cookie_.view, main_mirror_view);
      }
      if (frame_sets_fullbeam_[s]) {
        const VkImageView fb_cookie = headlight_cookie_full_.view ? headlight_cookie_full_.view : headlight_cookie_.view;
        write_frame_set(frame_sets_fullbeam_[s], s, frame_buffer_.buf.buffer, frame_buffer_.offset(s), main_cube_view,
                        sampler_, fb_cookie, main_mirror_view);
      }
      if (!guest_) {
        if (shadow_sets_[s]) {
          write_frame_set(shadow_sets_[s], s, shadow_frame_buffer_.buf.buffer, shadow_frame_buffer_.offset(s),
                          environment_.view, sampler_, headlight_cookie_.view, gpu_textures_[1].view);
        }
        if (shadow_sets_mid_[s]) {
          write_frame_set(shadow_sets_mid_[s], s, shadow_frame_mid_buffer_.buf.buffer,
                          shadow_frame_mid_buffer_.offset(s), environment_.view, sampler_, headlight_cookie_.view,
                          gpu_textures_[1].view);
        }
        if (shadow_sets_far_[s]) {
          write_frame_set(shadow_sets_far_[s], s, shadow_frame_far_buffer_.buf.buffer,
                          shadow_frame_far_buffer_.offset(s), environment_.view, sampler_, headlight_cookie_.view,
                          gpu_textures_[1].view);
        }
        for (uint32_t v = 0; v < kMaxEnvViews; ++v) {
          if (env_frame_sets_[s][v]) {
            const uint32_t ring_idx = s * kMaxEnvViews + v;
            write_frame_set(env_frame_sets_[s][v], s, env_frame_buffer_.buf.buffer,
                            env_frame_buffer_.offset(ring_idx), environment_.view, sampler_, headlight_cookie_.view,
                            gpu_textures_[1].view);
          }
        }
      }
    }
  }

  // Rebind ALL 8 bindings of non-bindless world & actor descriptor sets so no binding keeps old_sampler.
  if (!guest_ && gpu_textures_.size() >= 2) {
    const VkImageView white = gpu_textures_[0].view;
    const VkImageView black = gpu_textures_[1].view;
    const VkImageView flat_n = flat_normal_tex_.view ? flat_normal_tex_.view : white;
    const VkImageView defaults[8] = {white, white, white, black, flat_n, white, white, white};
    auto rebind_world_single = [&](VkDescriptorSet ds, VkImageView view0, VkImageView view3) {
      if (!ds || !view0) return;
      const VkImageView views[8] = {view0, white, white, view3, flat_n, white, white, white};
      VkDescriptorImageInfo imgs[8];
      VkWriteDescriptorSet writes[8]{};
      const VkSampler macro_samp = r_.sampler_ ? r_.sampler_ : sampler_;
      const VkSampler clamp_samp = world_clamp_sampler_ ? world_clamp_sampler_ : macro_samp;
      for (uint32_t b = 0; b < 8; ++b) {
        const VkSampler samp = (b == 3 || b == 5) ? clamp_samp : (b == 2 ? macro_samp : sampler_);
        imgs[b] = {samp, views[b], VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        writes[b] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        writes[b].dstSet = ds;
        writes[b].dstBinding = b;
        writes[b].descriptorCount = 1;
        writes[b].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        writes[b].pImageInfo = &imgs[b];
      }
      vkUpdateDescriptorSets(r_.device_, 8, writes, 0, nullptr);
    };
    {
      std::lock_guard<std::mutex> lock(world_textures_mutex_);
      for (const auto& [rec, ds] : world_sets_) {
        if (!ds) continue;
        auto it = world_textures_.find(rec);
        const VkImageView v0 = (it != world_textures_.end() && it->second.view) ? it->second.view : white;
        rebind_world_single(ds, v0, black);
      }
      for (const auto& [records, ds] : world_layer_sets_) {
        if (!ds) continue;
        VkDescriptorImageInfo imgs[8];
        VkWriteDescriptorSet writes[8]{};
        for (uint32_t b = 0; b < 8; ++b) {
          VkImageView view = defaults[b];
          if (records[b] != kNoWorldTexture) {
            if (auto it = world_textures_.find(records[b]); it != world_textures_.end() && it->second.view) {
              view = it->second.view;
            }
          }
          const VkSampler macro_samp = r_.sampler_ ? r_.sampler_ : sampler_;
          const VkSampler clamp_samp = world_clamp_sampler_ ? world_clamp_sampler_ : macro_samp;
          const VkSampler samp = (b == 3 || b == 5) ? clamp_samp : (b == 2 ? macro_samp : sampler_);
          imgs[b] = {samp, view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
          writes[b] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
          writes[b].dstSet = ds;
          writes[b].dstBinding = b;
          writes[b].descriptorCount = 1;
          writes[b].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
          writes[b].pImageInfo = &imgs[b];
        }
        vkUpdateDescriptorSets(r_.device_, 8, writes, 0, nullptr);
      }
    }
    if (world_white_set_) rebind_world_single(world_white_set_, white, black);
    if (driver_tex_set_ && driver_tex_.view) rebind_world_single(driver_tex_set_, driver_tex_.view, black);
    for (int i = 0; i < 2; ++i) {
      if (driver_traffic_tex_set_[i] && driver_traffic_tex_[i].view) {
        rebind_world_single(driver_traffic_tex_set_[i], driver_traffic_tex_[i].view, black);
      }
    }
    if (spectator_set_ && spectator_atlas_.view) {
      rebind_world_single(spectator_set_, spectator_atlas_.view, spectator_atlas_.view);
    }
    if (showcase_tex_set_ && showcase_tex_.view) rebind_world_single(showcase_tex_set_, showcase_tex_.view, black);
    for (const auto& [name, ds] : pgeo_tex_sets_) {
      if (!ds) continue;
      auto it = pgeo_textures_.find(name);
      const VkImageView v0 = (it != pgeo_textures_.end() && it->second.view) ? it->second.view : white;
      rebind_world_single(ds, v0, black);
    }
  }

  // Rebind sky (6 discs), glow, prefilter, and skidmark descriptor sets.
  if (sky_ready_ && sky_sun_.view) {
    for (int disc = 0; disc < 6; ++disc) {
      const VkImageView disc_view = (disc == 0) ? sky_sun_.view : sky_moons_[disc - 1].view;
      const VkImageView views[11] = {
          disc_view ? disc_view : sky_sun_.view,
          sky_dither_.view,
          sky_far_f_.view,
          sky_far_b_.view,
          sky_far_mask_.view,
          sky_close_ad_f_.view,
          sky_close_ad_b_.view,
          sky_close_am_f_.view,
          sky_close_am_b_.view,
          sky_close_tb_f_.view,
          sky_close_tb_b_.view,
      };
      const VkSampler sky_samp = r_.sampler_ ? r_.sampler_ : sampler_;
      auto upd_sky = [&](VkDescriptorSet ds) {
        if (!ds) return;
        VkDescriptorImageInfo imgs[11];
        VkWriteDescriptorSet w[11]{};
        for (uint32_t b = 0; b < 11; ++b) {
          imgs[b] = {sky_samp, views[b], VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
          w[b] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
          w[b].dstSet = ds;
          w[b].dstBinding = b + 1;
          w[b].descriptorCount = 1;
          w[b].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
          w[b].pImageInfo = &imgs[b];
        }
        vkUpdateDescriptorSets(r_.device_, 11, w, 0, nullptr);
      };
      upd_sky(sky_sets_[disc]);
      upd_sky(env_sky_sets_[disc]);
    }
  }
  if (carlights_ready_ && glow_set_) {
    VkDescriptorImageInfo imgs[7];
    for (int i = 0; i < 7; ++i) {
      imgs[i] = {sampler_, glow_tex_[i].view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    }
    VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    w.dstSet = glow_set_;
    w.dstBinding = 0;
    w.descriptorCount = 7;
    w.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    w.pImageInfo = imgs;
    vkUpdateDescriptorSets(r_.device_, 1, &w, 0, nullptr);
  }
  if (dyn_env_ready_ && dyn_env_mip0_cube_ && env_prefilter_set_) {
    VkDescriptorImageInfo pinfo{sampler_, dyn_env_mip0_cube_, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    w.dstSet = env_prefilter_set_;
    w.dstBinding = 0;
    w.descriptorCount = 1;
    w.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    w.pImageInfo = &pinfo;
    vkUpdateDescriptorSets(r_.device_, 1, &w, 0, nullptr);
  }
  if (vfx_ready_ && skid_sampler_ && skid_sets_[0] && skid_sets_[1] && skid_asphalt_tex_.view && skid_rut_tex_.view) {
    VkSamplerCreateInfo ssamp{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    ssamp.magFilter = VK_FILTER_LINEAR;
    ssamp.minFilter = VK_FILTER_LINEAR;
    ssamp.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
    ssamp.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    ssamp.addressModeV = VK_SAMPLER_ADDRESS_MODE_REPEAT;
    ssamp.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    ssamp.maxLod = r_.sampler_max_lod();
    ssamp.mipLodBias = r_.sampler_mip_bias();
    ssamp.anisotropyEnable = r_.sampler_anisotropy() > 1.0f ? VK_TRUE : VK_FALSE;
    ssamp.maxAnisotropy = r_.sampler_anisotropy();
    VkSampler next_skid = VK_NULL_HANDLE;
    if (vkCreateSampler(r_.device_, &ssamp, nullptr, &next_skid) == VK_SUCCESS) {
      VkDescriptorImageInfo imgs[2] = {
          {next_skid, skid_asphalt_tex_.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
          {next_skid, skid_rut_tex_.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL}};
      VkWriteDescriptorSet w[2]{};
      for (uint32_t i = 0; i < 2; ++i) {
        w[i] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        w[i].dstSet = skid_sets_[i];
        w[i].dstBinding = 0;
        w[i].descriptorCount = 1;
        w[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        w[i].pImageInfo = &imgs[i];
      }
      vkUpdateDescriptorSets(r_.device_, 2, w, 0, nullptr);
      vkDestroySampler(r_.device_, skid_sampler_, nullptr);
      skid_sampler_ = next_skid;
    }
  }
  vkDestroySampler(r_.device_, old_sampler, nullptr);

  if (!guest_ && !instances_.empty()) {
    std::vector<Showroom*> seen;
    for (const auto& in : instances_) {
      if (!in.car || in.car == this) continue;
      if (std::find(seen.begin(), seen.end(), in.car) != seen.end()) continue;
      seen.push_back(in.car);
      std::string gerr;
      (void)in.car->rebuild_sampler(gerr);
    }
  }
  return true;
}


}  // namespace carview
