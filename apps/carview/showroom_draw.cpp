#include "showroom_internal.h"

#include "world/world_anim.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <unordered_map>

namespace carview {

namespace {

struct DrivingLineAnchor {
  bool active = false;
  bool has_anchor = false;
  double prev_wx = 0.0;
  double prev_wz = 0.0;
  double ref_wx = 0.0;
  double ref_wz = 0.0;
  double ref_s = 0.0;
  double base_s = 0.0;
};

std::unordered_map<const Showroom*, DrivingLineAnchor>& driving_line_anchors() {
  static std::unordered_map<const Showroom*, DrivingLineAnchor> anchors;
  return anchors;
}

bool same_pos3(const float a[3], const float b[3]) {
  return std::fabs(a[0] - b[0]) < 1e-4f && std::fabs(a[1] - b[1]) < 1e-4f && std::fabs(a[2] - b[2]) < 1e-4f;
}

}  // namespace

void Showroom::set_background(float r, float g, float b) {
  r_.scene_.clear[0] = r;
  r_.scene_.clear[1] = g;
  r_.scene_.clear[2] = b;
  r_.scene_.clear[3] = 1.0f;
}

void Showroom::set_world_overlay(std::span<const WorldVertex> triangles) {
  const size_t n = std::min(triangles.size(), kMaxOverlayVertices);
  const size_t tri_n = (n / 3) * 3;
  overlay_cpu_.assign(triangles.begin(), triangles.begin() + ptrdiff_t(tri_n));
  overlay_count_ = uint32_t(tri_n);
  overlay_dirty_ = true;

  auto& anchor = driving_line_anchors()[this];
  anchor.active = false;
  if (tri_n < 6 || (tri_n % 6) != 0) {
    anchor.has_anchor = false;
    return;
  }
  // Detect driving/braking line quad strip emitted by drive::build_driving_line_mesh:
  // each quad is (al, ar, br, al, br, bl). When explicit spline UVs (uv0.x = +-1,
  // uv0.y = continuous arc length s) are already supplied, keep exact lift & UVs
  // without heuristic anchor tracking or kLiftDropM cancellation.
  const auto& v0 = overlay_cpu_[0];
  const auto& v1 = overlay_cpu_[1];
  const auto& v2 = overlay_cpu_[2];
  const auto& v3 = overlay_cpu_[3];
  const auto& v4 = overlay_cpu_[4];
  const bool is_quad_strip = same_pos3(v0.position, v3.position) && same_pos3(v2.position, v4.position);
  if (is_quad_strip && std::fabs(v0.uv0[0] + 1.0f) < 1e-3f && std::fabs(v1.uv0[0] - 1.0f) < 1e-3f) {
    anchor.active = true;
    anchor.has_anchor = false;
    const size_t quad_count = tri_n / 6;
    for (size_t q = 0; q < quad_count; ++q) {
      const size_t base = q * 6;
      const float p_a = float(q) / float(quad_count);
      const float p_b = float(q + 1) / float(quad_count);
      overlay_cpu_[base + 0].uv1[0] = p_a;
      overlay_cpu_[base + 1].uv1[0] = p_a;
      overlay_cpu_[base + 2].uv1[0] = p_b;
      overlay_cpu_[base + 3].uv1[0] = p_a;
      overlay_cpu_[base + 4].uv1[0] = p_b;
      overlay_cpu_[base + 5].uv1[0] = p_b;
    }
    return;
  }
  if (!is_quad_strip || v0.uv0[0] != 0.0f || v0.uv0[1] != 0.0f) {
    anchor.has_anchor = false;
    return;
  }

  constexpr float kLiftDropM = 0.045f;      // 0.08 m -> ~0.035 m (~3.5 cm) crown-safe hover above asphalt
  constexpr double kChevronPitchM = 2.6;    // matches world_frag.glsl kChevronPitch
  constexpr double kWrapPeriodM = kChevronPitchM * 100.0;

  const size_t quad_count = tri_n / 6;
  struct QuadSpan {
    double ax = 0.0, az = 0.0;
    double bx = 0.0, bz = 0.0;
    double loc_a = 0.0, loc_b = 0.0;
    double seg_len = 0.0;
    bool continuous = false;
  };
  std::vector<QuadSpan> spans(quad_count);
  double s_local_accum = 0.0;
  double prev_bx_l = 0.0;
  double prev_bz_l = 0.0;
  for (size_t q = 0; q < quad_count; ++q) {
    const size_t base = q * 6;
    const auto& al = overlay_cpu_[base + 0];
    const auto& ar = overlay_cpu_[base + 1];
    const auto& br = overlay_cpu_[base + 2];
    const auto& bl = overlay_cpu_[base + 5];
    const double ax = 0.5 * (double(al.position[0]) + double(ar.position[0]));
    const double az = 0.5 * (double(al.position[2]) + double(ar.position[2]));
    const double bx = 0.5 * (double(bl.position[0]) + double(br.position[0]));
    const double bz = 0.5 * (double(bl.position[2]) + double(br.position[2]));
    bool continuous = false;
    if (q > 0) {
      const double gap = std::hypot(ax - prev_bx_l, az - prev_bz_l);
      if (gap > 0.02) {
        s_local_accum += gap;
      } else {
        continuous = true;
      }
    }
    const double seg_len = std::hypot(bx - ax, bz - az);
    spans[q] = {ax, az, bx, bz, s_local_accum, s_local_accum + seg_len, seg_len, continuous};
    s_local_accum += seg_len;
    prev_bx_l = bx;
    prev_bz_l = bz;
  }

  const double wx0 = spans[0].ax + world_origin_[0];
  const double wz0 = spans[0].az + world_origin_[1];
  const double fx0 = spans[0].bx - spans[0].ax;
  const double fz0 = spans[0].bz - spans[0].az;
  const double flen0 = std::hypot(fx0, fz0);

  auto wrap_s = [&](double s) -> double {
    double w = std::fmod(s, kWrapPeriodM);
    if (w < 0.0) w += kWrapPeriodM;
    return w;
  };

  bool matched_ref = false;
  double ref_proj_local = 0.0;
  if (anchor.has_anchor) {
    const double rlx = anchor.ref_wx - world_origin_[0];
    const double rlz = anchor.ref_wz - world_origin_[1];
    double best_d2 = 1e30;
    double best_s = 0.0;
    for (size_t q = 0; q < quad_count; ++q) {
      const auto& sp = spans[q];
      const double vx = sp.bx - sp.ax;
      const double vz = sp.bz - sp.az;
      const double len2 = vx * vx + vz * vz;
      double t = 0.0;
      if (len2 > 1e-8) {
        t = std::clamp(((rlx - sp.ax) * vx + (rlz - sp.az) * vz) / len2, 0.0, 1.0);
      }
      const double px = sp.ax + t * vx;
      const double pz = sp.az + t * vz;
      const double dx = rlx - px;
      const double dz = rlz - pz;
      const double d2 = dx * dx + dz * dz;
      if (d2 < best_d2) {
        best_d2 = d2;
        best_s = sp.loc_a + t * sp.seg_len;
      }
    }
    if (best_d2 <= 3.0 * 3.0) {
      // Lock chevron phase directly to a fixed world-space reference point on the centerline:
      // eliminates per-frame chord drift on curves and BrakingOnly/GPS re-slicing slip.
      anchor.base_s = wrap_s(anchor.ref_s - best_s);
      ref_proj_local = best_s;
      matched_ref = true;
    } else if (flen0 > 1e-4) {
      const double dx = wx0 - anchor.prev_wx;
      const double dz = wz0 - anchor.prev_wz;
      const double step_dist = std::hypot(dx, dz);
      if (step_dist < 40.0) {
        const double ds = (dx * fx0 + dz * fz0) / flen0;
        anchor.base_s = wrap_s(anchor.base_s + ds);
      } else {
        anchor.base_s = 0.0;
      }
    } else {
      anchor.base_s = 0.0;
    }
  } else {
    anchor.base_s = 0.0;
  }

  // Pick or advance the fixed world-space reference point ~22 m ahead along the strip
  // whenever initializing, resetting, or approaching within 4 m of the current anchor.
  if (!matched_ref || ref_proj_local < 4.0) {
    const double target_s = std::min(s_local_accum * 0.5, 22.0);
    double pick_lx = spans[0].ax;
    double pick_lz = spans[0].az;
    double pick_s = 0.0;
    for (size_t q = 0; q < quad_count; ++q) {
      const auto& sp = spans[q];
      if (target_s <= sp.loc_b || q + 1 == quad_count) {
        const double t = sp.seg_len > 1e-6 ? std::clamp((target_s - sp.loc_a) / sp.seg_len, 0.0, 1.0) : 0.0;
        pick_lx = sp.ax + t * (sp.bx - sp.ax);
        pick_lz = sp.az + t * (sp.bz - sp.az);
        pick_s = sp.loc_a + t * sp.seg_len;
        break;
      }
    }
    anchor.ref_wx = pick_lx + world_origin_[0];
    anchor.ref_wz = pick_lz + world_origin_[1];
    anchor.ref_s = wrap_s(anchor.base_s + pick_s);
  }
  anchor.prev_wx = wx0;
  anchor.prev_wz = wz0;
  anchor.has_anchor = true;
  anchor.active = true;

  auto seat_edge = [&](WorldVertex& left, WorldVertex& right) {
    left.position[1] -= kLiftDropM;
    right.position[1] -= kLiftDropM;
  };

  WorldVertex prev_bl{};
  WorldVertex prev_br{};
  bool has_prev_edge = false;
  for (size_t q = 0; q < quad_count; ++q) {
    const size_t base = q * 6;
    WorldVertex al = overlay_cpu_[base + 0];
    WorldVertex ar = overlay_cpu_[base + 1];
    WorldVertex br = overlay_cpu_[base + 2];
    WorldVertex bl = overlay_cpu_[base + 5];

    const auto& sp = spans[q];
    const double s_a = anchor.base_s + sp.loc_a;
    const double s_b = anchor.base_s + sp.loc_b;
    const double loc_a = sp.loc_a;
    const double loc_b = sp.loc_b;

    seat_edge(al, ar);
    seat_edge(bl, br);
    if (has_prev_edge && sp.continuous) {
      al.position[0] = prev_bl.position[0];
      al.position[1] = prev_bl.position[1];
      al.position[2] = prev_bl.position[2];
      ar.position[0] = prev_br.position[0];
      ar.position[1] = prev_br.position[1];
      ar.position[2] = prev_br.position[2];
    }
    const float fx = float(sp.bx - sp.ax);
    const float fz = float(sp.bz - sp.az);
    if (fx * fx + fz * fz > 1e-6f) {
      // Prevent inner-edge bowtie folding on tight hairpins so adjacent translucent quads
      // never overlap and double-blend.
      if ((bl.position[0] - al.position[0]) * fx + (bl.position[2] - al.position[2]) * fz < 0.0f) {
        bl.position[0] = al.position[0];
        bl.position[2] = al.position[2];
      }
      if ((br.position[0] - ar.position[0]) * fx + (br.position[2] - ar.position[2]) * fz < 0.0f) {
        br.position[0] = ar.position[0];
        br.position[2] = ar.position[2];
      }
    }
    prev_bl = bl;
    prev_br = br;
    has_prev_edge = true;

    const float p_a = float(q) / float(quad_count);
    const float p_b = float(q + 1) / float(quad_count);
    al.uv0[0] = -1.0f;
    al.uv0[1] = float(s_a);
    al.uv1[0] = p_a;
    al.uv1[1] = float(loc_a);
    ar.uv0[0] = 1.0f;
    ar.uv0[1] = float(s_a);
    ar.uv1[0] = p_a;
    ar.uv1[1] = float(loc_a);
    bl.uv0[0] = -1.0f;
    bl.uv0[1] = float(s_b);
    bl.uv1[0] = p_b;
    bl.uv1[1] = float(loc_b);
    br.uv0[0] = 1.0f;
    br.uv0[1] = float(s_b);
    br.uv1[0] = p_b;
    br.uv1[1] = float(loc_b);
    for (WorldVertex* vert : {&al, &ar, &bl, &br}) {
      vert->normal[0] = 0;
      vert->normal[1] = 127;
      vert->normal[2] = 0;
    }

    overlay_cpu_[base + 0] = al;
    overlay_cpu_[base + 1] = ar;
    overlay_cpu_[base + 2] = br;
    overlay_cpu_[base + 3] = al;
    overlay_cpu_[base + 4] = br;
    overlay_cpu_[base + 5] = bl;
  }
}

bool Showroom::create_ubo_ring(MappedRing& ring, VkDeviceSize elem_size, uint32_t slots, std::string& error) {
  destroy_ubo_ring(ring);
  VkPhysicalDeviceProperties props{};
  if (r_.physical_) vkGetPhysicalDeviceProperties(r_.physical_, &props);
  const VkDeviceSize align = std::max<VkDeviceSize>(256u, VkDeviceSize(props.limits.minUniformBufferOffsetAlignment));
  const VkDeviceSize stride = (elem_size + align - 1u) & ~(align - 1u);
  if (!r_.create_buffer(stride * slots, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT,
                        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, ring.buf)) {
    error = "ubo ring buffer";
    return false;
  }
  if (vmaMapMemory(r_.allocator_, ring.buf.allocation, &ring.mapped) != VK_SUCCESS || !ring.mapped) {
    r_.destroy_buffer(ring.buf);
    ring.mapped = nullptr;
    error = "ubo ring map";
    return false;
  }
  ring.stride = stride;
  ring.slots = slots;
  return true;
}

void Showroom::destroy_ubo_ring(MappedRing& ring) {
  if (ring.buf.allocation && ring.mapped) vmaUnmapMemory(r_.allocator_, ring.buf.allocation);
  r_.destroy_buffer(ring.buf);
  ring.mapped = nullptr;
  ring.stride = 0;
  ring.slots = 0;
}

void Showroom::write_frame_ubo(MappedRing& ring, uint32_t slot, const ShowroomFrame& f) const {
  if (!ring.ready() || slot >= ring.slots) return;
  ShowroomFrame copy = f;
  for (int k = 0; k < 4; ++k) {
    copy.cockpit_mfd[k] = cockpit_mfd_[k];
    copy.cockpit_mfd_ext[k] = cockpit_mfd_ext_[k];
    copy.damage_corners[k] = damage_corners_[k];
    copy.paint_shader_a[k] = paint_shader_a_[k];
    copy.paint_shader_b[k] = paint_shader_b_[k];
    copy.paint_shader_c[k] = paint_shader_c_[k];
    copy.paint_shader_d[k] = paint_shader_d_[k];
    copy.rim_shader[k] = rim_shader_[k];
    copy.rim_tint_dirt[k] = rim_tint_dirt_[k];
  }
  copy.cockpit_mfd_ext[3] = std::clamp(lamp_vectors_.dynamic_lights_2[0], 0.0f, 1.0f);
  // WLD-20: Propagate TrackSettings.xml WindDirection into env_basis_y/z.w for foliage/tree shaders.
  copy.env_basis_y[3] = wind_dir_[0];
  copy.env_basis_z[3] = wind_dir_[1];
  for (int r = 0; r < 3; ++r) {
    for (int k = 0; k < 4; ++k) {
      copy.region_two_tone[r][k] = region_two_tone_[r][k];
      copy.region_finish[r][k] = region_finish_[r][k];
    }
  }
  std::memcpy(ring.ptr(slot), &copy, sizeof(ShowroomFrame));
}

void Showroom::write_frame_set(VkDescriptorSet dst, uint32_t slot, VkBuffer ubo_buf, VkDeviceSize ubo_off,
                               VkImageView cube_view, VkSampler cube_sampler, VkImageView cookie_view,
                               VkImageView mirror_view) const {
  if (!dst || !r_.device_) return;
  VkDescriptorBufferInfo buffer{ubo_buf, ubo_off, sizeof(ShowroomFrame)};
  VkDescriptorImageInfo cube{cube_sampler ? cube_sampler : sampler_, cube_view,
                             VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
  VkDescriptorImageInfo static_cube{sampler_, environment_.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
  VkDescriptorImageInfo map{r_.shadow_sampler_, r_.shadow_map_.view,
                            VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL};
  VkDescriptorImageInfo map_raw{r_.shadow_raw_sampler_, r_.shadow_map_.view,
                                VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL};
  VkDescriptorImageInfo cookie{sampler_, cookie_view ? cookie_view : headlight_cookie_.view,
                               VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
  const uint32_t hl_slot = headlights_ubo_.slots > 0 ? (slot % headlights_ubo_.slots) : 0u;
  VkDescriptorBufferInfo hl_buf{headlights_ubo_.buf.buffer, headlights_ubo_.offset(hl_slot), sizeof(HeadlightUbo)};
  VkDescriptorImageInfo mir{sampler_, mirror_view ? mirror_view : gpu_textures_[1].view,
                            VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
  VkDescriptorBufferInfo inst_buf{guest_ ? empty_inst_ssbo_.buffer : car_inst_buf_.buf.buffer, 0, VK_WHOLE_SIZE};
  VkDescriptorImageInfo dirt_p{sampler_, shared_dirt_pattern_.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
  const VkImageView dm_view = (has_car_dirt_mask_ && car_dirt_mask_.view) ? car_dirt_mask_.view : shared_dirt_mask_.view;
  VkDescriptorImageInfo dirt_m{sampler_, dm_view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
  VkDescriptorImageInfo gcrack{sampler_, shared_glass_crack_.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
  VkWriteDescriptorSet writes[12]{};
  for (int i = 0; i < 12; ++i) {
    writes[i] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    writes[i].dstSet = dst;
    writes[i].dstBinding = uint32_t(i);
    writes[i].descriptorCount = 1;
  }
  writes[0].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, writes[0].pBufferInfo = &buffer;
  writes[1].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, writes[1].pImageInfo = &cube;
  writes[2].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, writes[2].pImageInfo = &map;
  writes[3].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, writes[3].pImageInfo = &cookie;
  writes[4].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, writes[4].pBufferInfo = &hl_buf;
  writes[5].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, writes[5].pImageInfo = &mir;
  writes[6].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, writes[6].pBufferInfo = &inst_buf;
  writes[7].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, writes[7].pImageInfo = &static_cube;
  writes[8].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, writes[8].pImageInfo = &dirt_p;
  writes[9].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, writes[9].pImageInfo = &dirt_m;
  writes[10].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, writes[10].pImageInfo = &gcrack;
  writes[11].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, writes[11].pImageInfo = &map_raw;
  vkUpdateDescriptorSets(r_.device_, 12, writes, 0, nullptr);
}

void Showroom::refresh_shadow_descriptors() {
  if (!r_.device_ || !r_.shadow_map_.view || !r_.shadow_sampler_ || !r_.shadow_raw_sampler_) return;
  VkDescriptorImageInfo map{r_.shadow_sampler_, r_.shadow_map_.view,
                            VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL};
  VkDescriptorImageInfo map_raw{r_.shadow_raw_sampler_, r_.shadow_map_.view,
                                VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL};
  auto upd = [&](VkDescriptorSet ds) {
    if (!ds) return;
    VkWriteDescriptorSet w[2]{};
    w[0] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    w[0].dstSet = ds;
    w[0].dstBinding = 2;
    w[0].descriptorCount = 1;
    w[0].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    w[0].pImageInfo = &map;
    w[1] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    w[1].dstSet = ds;
    w[1].dstBinding = 11;
    w[1].descriptorCount = 1;
    w[1].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    w[1].pImageInfo = &map_raw;
    vkUpdateDescriptorSets(r_.device_, 2, w, 0, nullptr);
  };
  for (uint32_t s = 0; s < Renderer::kFramesInFlight; ++s) {
    upd(frame_sets_dip_[s]);
    upd(frame_sets_fullbeam_[s]);
    upd(shadow_sets_[s]);
    upd(shadow_sets_mid_[s]);
    upd(shadow_sets_far_[s]);
    for (uint32_t v = 0; v < kMaxEnvViews; ++v) upd(env_frame_sets_[s][v]);
  }
  shadow_atlas_valid_ = false;
  for (const auto& in : instances_) {
    if (in.car && in.car != this) in.car->refresh_shadow_descriptors();
  }
}

void Showroom::update_frame(VkCommandBuffer /*cmd*/) {
  write_frame_ubo(frame_buffer_, r_.frame_slot(), frame_);
  if (overlay_buf_.ready()) {
    if (overlay_dirty_) {
      overlay_dirty_ = false;
      if (!overlay_cpu_.empty()) {
        const size_t bytes = std::min(overlay_cpu_.size() * sizeof(WorldVertex), size_t(overlay_buf_.cap));
        std::memcpy(overlay_buf_.data(), overlay_cpu_.data(), bytes);
        ++overlay_buf_.ver;
      }
    }
    if (overlay_count_ > 0) {
      overlay_vb_offset_ = dyn_sync(overlay_buf_, VkDeviceSize(overlay_count_) * sizeof(WorldVertex));
    }
  }
}


void Showroom::record_draws(VkCommandBuffer cmd, VkPipeline opaque, VkPipeline glass, int pass_mode) {
  VkDeviceSize zero = 0;
  vkCmdBindVertexBuffers(cmd, 0, 1, &vertex_buffer_.buffer, &zero);
  vkCmdBindIndexBuffer(cmd, index_buffer_.buffer, 0, VK_INDEX_TYPE_UINT32);
  vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline_layout_, 0, 1, &frame_set_, 0,
                          nullptr);
  uint32_t bound_desc = UINT32_MAX;
  auto draw = [&](const Draw& d) {
    if (d.descriptor != bound_desc) {
      bound_desc = d.descriptor;
      vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline_layout_, 1, 1,
                              &material_sets_[d.descriptor], 0, nullptr);
    }
    ShowroomPush push = d.push;
    if (d.lamp_channel != drive::LampChannel::kNone && opaque != glass) {
      const auto rgb = drive::evaluate_lamp_emission(d.lamp_channel, lamp_vectors_, lamp_colors_);
      if (rgb[0] > 1e-4f || rgb[1] > 1e-4f || rgb[2] > 1e-4f) {
        push.tint[0] = rgb[0];
        push.tint[1] = rgb[1];
        push.tint[2] = rgb[2];
        push.params[1] = float(uint32_t(std::lround(push.params[1])) | kFlagLampEmissive);
      }
    }
    vkCmdPushConstants(cmd, pipeline_layout_, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0,
                       sizeof(ShowroomPush), &push);
    vkCmdDrawIndexed(cmd, d.index_count, 1, d.first_index, d.vertex_offset, 0);
  };
  if (pass_mode != 2) {
    // Cutout draws (grilles, badges, alpha-tested gauges) are excluded from the
    // vertex-only car Z-prepass so transparent holes never write solid depth;
    // draw them with depth-writing `opaque_cutout_` rather than `EQUAL`.
    const VkPipeline cutout_pipe =
        (opaque == glass) ? opaque : (opaque_cutout_ ? opaque_cutout_ : opaque);
    auto draw_needs_discard = [&](const Draw& d) -> bool {
      if (opaque == glass) return false;
      const uint32_t fl = uint32_t(std::lround(d.push.params[1]));
      return (fl & kFlagCutout) != 0u;
    };
    // Pass 1a: solid opaque car panels with discard-free Early-Z pipeline (preserves Adreno LRZ).
    // In Drive mode, route standard player car draws through the lean `opaque_drive_` pipeline
    // (dead-code eliminates MFD/kMask/gauges/mirrors/Wood/Camo/Autoshow), falling back to full
    // `opaque_` only for gauges, MFD, cockpit mirrors, or Wood/Camo paint finishes.
    const bool use_drive_lod1 =
        have_drive_lod1_ && !force_max_lod_ && world_lit_ && !hub_room_active_ && !cockpit_camera_active_ && (opaque != glass);
    auto skip_lod = [&](const Draw& d) -> bool {
      if (!have_drive_lod1_) return false;
      return use_drive_lod1 ? (d.lod_group == 1u || d.lod_group == 3u) : (d.lod_group == 2u);
    };
    const bool cull_external_cockpit = !cockpit_camera_active_ && world_lit_ && !hub_room_active_ && (opaque != glass);
    // Player car's own forward-facing headlights never illuminate its own body; only use the
    // full night car shader when another car's beam hits us OR a dynamic point light is active.
    // Separate clean-body specialization strips all 4 damage/dirt samplers even while braking or at night.
    const bool car_day_only = !player_lit_by_headlights_ && frame_.dyn_light_meta[0] < 0.5f;
    const bool is_clean_body = frame_.damage_dirt[0] <= 0.005f && frame_.damage_dirt[3] <= 0.005f;
    const VkPipeline drive_op_best =
        car_day_only
            ? ((is_clean_body && opaque_drive_clean_)
                   ? opaque_drive_clean_
                   : (opaque_drive_day_ ? opaque_drive_day_ : opaque_drive_))
            : ((is_clean_body && opaque_drive_night_clean_) ? opaque_drive_night_clean_ : opaque_drive_);
    const VkPipeline drive_pipe =
        (world_lit_ && !hub_room_active_ && opaque != glass)
            ? ((opaque == opaque_after_z_ && opaque_drive_after_z_)
                   ? opaque_drive_after_z_
                   : ((opaque == opaque_ && drive_op_best) ? drive_op_best : opaque))
            : opaque;
    const bool paint_is_wood_or_camo = int(frame_.paint_finish[0] + 0.5f) >= 6;
    auto needs_full_opaque = [&](const Draw& d) -> bool {
      if (drive_pipe == opaque) return true;
      const uint32_t kl = uint32_t(d.push.params[0] + 0.5f);
      const uint32_t fl = uint32_t(std::lround(d.push.params[1]));
      const uint32_t sm = uint32_t(std::max(d.push.params[2], 0.0f) + 0.5f);
      if ((fl & kFlagMirror) != 0u) return true;
      if (kl == 5u || sm == 15u || sm == 16u || sm == 17u) return true;
      if (kl == 1u) {
        if (paint_is_wood_or_camo) return true;
        if (d.push.params[3] > 6.5f) return true;
        if (sm >= 1u && sm <= 3u && frame_.region_finish[sm - 1u][3] > 0.5f &&
            int(frame_.region_finish[sm - 1u][0] + 0.5f) >= 6) {
          return true;
        }
      }
      return false;
    };
    VkPipeline bound_op = drive_pipe;
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, bound_op);
    int car_vrs = -1;  // -1 unknown, 0 = 1x1, 1 = 2x2, 2 = 2x1
    auto set_car_vrs = [&](int want) {
      if (want == car_vrs) return;
      car_vrs = want;
      if (want == 1) r_.apply_vrs(cmd);
      else if (want == 2) r_.apply_vrs_2x1(cmd);
      else r_.reset_vrs(cmd);
    };
    set_car_vrs(guest_ ? 1 : 0);  // keep hero player car exterior razor-sharp 1x1 + 4x MSAA
    bool any_cutout = false;
    for (const auto& d : draws_) {
      if (d.detached || skip_lod(d)) continue;
      if (d.is_blur_rim) continue;
      // CAR-09: Cross-fade spinning static spokes smoothly in Pass 2 (glass_) over wblur (0.35..0.85]
      // instead of IGN stipple dithering in Pass 1.
      if (opaque != glass && d.is_static_spoke && d.push.params[3] > 0.35f) continue;
      if (cull_external_cockpit) {
        if (d.cockpit_role >= 1) continue;
        if (uint32_t(d.push.params[0] + 0.5f) == 5u) continue;  // kGauge
      }
      if (!d.glass || opaque == glass) {
        if (draw_needs_discard(d)) {
          any_cutout = true;
          continue;
        }
        const VkPipeline want_op = needs_full_opaque(d) ? opaque : drive_pipe;
        if (want_op != bound_op) {
          vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, bound_op = want_op);
          car_vrs = -1;
        }
#ifdef __ANDROID__
        // In cockpit camera on mobile, dark matte dashboard/pillar/headliner plastics (kInterior,
        // non-mirror, non-gauge) cover ~55% of the screen; on exterior chase view, dark matte rubber
        // tyres (kTyre) and underbody/chassis (submat 18) carry no crisp specular lines: shade them
        // at 2x2 VRS while keeping paint, chrome, carbon, rims, lamps, gauges, and glass razor-sharp 1x1.
        const uint32_t d_kl = uint32_t(d.push.params[0] + 0.5f);
        const uint32_t d_fl = uint32_t(std::lround(d.push.params[1]));
        const uint32_t d_sm = uint32_t(std::max(d.push.params[2], 0.0f) + 0.5f);
        const bool matte_cockpit_interior =
            !guest_ && cockpit_camera_active_ && d_kl == 4u && ((d_fl & kFlagMirror) == 0u);
        const bool matte_ext_rubber = !guest_ && !cockpit_camera_active_ && (d_kl == 6u || d_kl == 4u || d_sm == 18u);
        const bool matte_ext_trim = !guest_ && !cockpit_camera_active_ && (d_kl == 0u);
        set_car_vrs((guest_ || matte_cockpit_interior || matte_ext_rubber) ? 1 : (matte_ext_trim ? 2 : 0));
#else
        set_car_vrs(guest_ ? 1 : 0);
#endif
        draw(d);
        ++car_draws_;
      }
    }
    // Pass 1b: alpha-tested grilles & chrome/opaque badges (with MSAA A2C).
    if (any_cutout) {
      if (cutout_pipe != bound_op) {
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, cutout_pipe);
        r_.reset_vrs(cmd);
      }
      for (const auto& d : draws_) {
        if (d.detached || skip_lod(d) || d.is_blur_rim || d.glass) continue;
        if (d.is_static_spoke && d.push.params[3] > 0.35f) continue;
        if (cull_external_cockpit) {
          if (d.cockpit_role >= 1) continue;
          if (uint32_t(d.push.params[0] + 0.5f) == 5u) continue;  // kGauge
        }
        if (!draw_needs_discard(d)) continue;
        draw(d);
        ++car_draws_;
      }
    }
    if (opaque == glass) return;
    if (pass_mode == 1) return;
  } else if (opaque == glass) {
    return;
  }
  // Glass & blended blur_rim / fading static spokes last, far to near from the eye.
  const bool use_drive_lod1_glass = have_drive_lod1_ && !force_max_lod_ && world_lit_ && !hub_room_active_ && !cockpit_camera_active_;
  std::vector<const Draw*> sorted;
  for (const auto& d : draws_) {
    if (d.detached) continue;
    if (have_drive_lod1_ &&
        (use_drive_lod1_glass ? (d.lod_group == 1u || d.lod_group == 3u) : (d.lod_group == 2u))) {
      continue;
    }
    if (d.is_blur_rim && d.push.params[3] <= 0.05f) continue;
    const bool fading_spoke = d.is_static_spoke && d.push.params[3] > 0.35f && d.push.params[3] < 0.85f;
    if (d.glass || fading_spoke) sorted.push_back(&d);
  }
  auto distance = [&](const Draw* d) {
    float s = 0;
    for (int k = 0; k < 3; ++k) {
      const float e = d->centre[size_t(k)] - frame_.eye[k];
      s += e * e;
    }
    return s;
  };
  std::stable_sort(sorted.begin(), sorted.end(),
                   [&](const Draw* a, const Draw* b) { return distance(a) > distance(b); });
  VkPipeline bound_glass = VK_NULL_HANDLE;
  for (const Draw* d : sorted) {
    if (d->is_cover && glass_mul_ && glass_add_) {
      // FH1 two-pass detail_glass_red/amber/clear lamp cover (SHOWROOM_LIGHTING.md:187):
      // Pass 1 Multiply transmittance with LightsSampler + GlassColor,
      // Pass 2 Additive Fresnel env reflection + sun specular.
      if (d->descriptor != bound_desc) {
        bound_desc = d->descriptor;
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline_layout_, 1, 1,
                                &material_sets_[d->descriptor], 0, nullptr);
      }
      ShowroomPush push = d->push;
      if (bound_glass != glass_mul_) vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, bound_glass = glass_mul_);
      push.params[2] = 7.0f;
      vkCmdPushConstants(cmd, pipeline_layout_, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0,
                         sizeof(ShowroomPush), &push);
      vkCmdDrawIndexed(cmd, d->index_count, 1, d->first_index, d->vertex_offset, 0);

      if (bound_glass != glass_add_) vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, bound_glass = glass_add_);
      push.params[2] = 8.0f;
      vkCmdPushConstants(cmd, pipeline_layout_, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0,
                         sizeof(ShowroomPush), &push);
      vkCmdDrawIndexed(cmd, d->index_count, 1, d->first_index, d->vertex_offset, 0);
      car_draws_ += 2;
    } else if (d->is_blur_rim) {
      // CAR-09: Smoothly cross-fade adjacent wheel0..3.xds blur tiers instead of stepping abruptly.
      if (bound_glass != glass) vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, bound_glass = glass);
      const float wblur = std::clamp(d->push.params[3], 0.0f, 1.0f);
      const float tf = wblur * 3.0f;
      const int t0 = std::clamp(int(std::floor(tf)), 0, 3);
      const int t1 = std::min(t0 + 1, 3);
      const float frac = std::clamp(tf - float(t0), 0.0f, 1.0f);
      auto resolve_tier_desc = [&](int t) -> uint32_t {
        for (int k = t; k >= 0; --k) {
          if (d->blur_descriptors[size_t(k)] != UINT32_MAX) return d->blur_descriptors[size_t(k)];
        }
        return d->descriptor;
      };
      const uint32_t desc0 = resolve_tier_desc(t0);
      const uint32_t desc1 = resolve_tier_desc(t1);
      auto draw_blur_tier = [&](uint32_t desc, float weight) {
        if (weight <= 0.01f) return;
        if (desc != bound_desc) {
          bound_desc = desc;
          vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline_layout_, 1, 1,
                                  &material_sets_[desc], 0, nullptr);
        }
        ShowroomPush push = d->push;
        push.tint[3] = weight;
        vkCmdPushConstants(cmd, pipeline_layout_, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0,
                           sizeof(ShowroomPush), &push);
        vkCmdDrawIndexed(cmd, d->index_count, 1, d->first_index, d->vertex_offset, 0);
        ++car_draws_;
      };
      if (desc0 != desc1 && frac > 0.02f && frac < 0.98f) {
        draw_blur_tier(desc0, 1.0f - frac);
        draw_blur_tier(desc1, frac);
      } else {
        draw_blur_tier(frac >= 0.5f ? desc1 : desc0, 1.0f);
      }
    } else {
      if (bound_glass != glass) vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, bound_glass = glass);
      draw(*d);
      ++car_draws_;
    }
  }
}


void Showroom::set_instances(std::vector<Instance> list) {
  instances_ = std::move(list);
  if (dyn_env_ready_ && dyn_env_.view && sampler_) {
    for (const auto& in : instances_) {
      if (in.car && in.car->bound_dyn_env_view_ != dyn_env_.view) {
        in.car->bind_dynamic_env(dyn_env_.view, sampler_);
      }
    }
  }
}

void Showroom::add_instances(const std::vector<Instance>& more) {
  instances_.insert(instances_.end(), more.begin(), more.end());
  if (dyn_env_ready_ && dyn_env_.view && sampler_) {
    for (const auto& in : more) {
      if (in.car && in.car->bound_dyn_env_view_ != dyn_env_.view) {
        in.car->bind_dynamic_env(dyn_env_.view, sampler_);
      }
    }
  }
}

void Showroom::record_contact_shadows(VkCommandBuffer cmd) {
  if (!world_lit_ || !contact_shadow_pipe_ || !contact_shadow_pipe_layout_ || !frame_set_) return;
  struct ContactPush {
    float model[16];
    float params[4];
    float wheels_uv[4];
  };
  static_assert(sizeof(ContactPush) == 96);
  vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, contact_shadow_pipe_);
  vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, contact_shadow_pipe_layout_, 0, 1, &frame_set_, 0,
                          nullptr);
  const float sign = r_.reverse_z() ? 1.0f : -1.0f;
  // CAR-20: Moderate Reversed-Z depth bias (120/2 instead of 640/4) keeps contact shadows
  // flush on road camber without bleeding through curbs/sidewalks onto elevated geometry.
  vkCmdSetDepthBias(cmd, sign * 120.0f, 0.0f, sign * 2.0f);
  const float night_amt = tod_active_ ? std::clamp(tod_state_.switch_on_lights, 0.0f, 1.0f) : 0.0f;
  // Keep cars grounded cleanly across bright sun, shade, overcast, and night on all 4 hardware tiers.
  const float min_dark = 0.14f + 0.10f * night_amt;
  const drive::Ground* active_ground = world_ground_ ? world_ground_ : world::AnimatedWorldSystem::last_ground();

  auto draw_one = [&](const Showroom* car_sr, const float* car_model, const std::array<float, 3>& bmin,
                      const std::array<float, 3>& bmax, float strength) {
    const float hx = std::max(0.75f, 0.5f * (bmax[0] - bmin[0])) * 1.18f;
    const float hz = std::max(1.65f, 0.5f * (bmax[2] - bmin[2])) * 1.10f;
    const float cx = 0.5f * (bmin[0] + bmax[0]);
    const float cz = 0.5f * (bmin[2] + bmax[2]);
    float cy = bmin[1] + 0.03f;
    float tilt_x = 0.0f;  // dY per unit +X (right-minus-left wheel height)
    float tilt_z = 0.0f;  // dY per unit +Z (rear-minus-front wheel height)
    if (car_sr && car_sr->have_wheel_poses_) {
      // Transform the 4 live tyre-bottom contact points through body_to_model_ (including lift &
      // body pitch) into car model space so compressed suspension / launch squat places the shadow
      // ON TOP of the road instead of std::min()-burying it beneath the asphalt!
      const float* bm = car_sr->body_to_model_;
      float wy[4]{};
      float wx[4]{};
      float wz[4]{};
      for (int w = 0; w < 4; ++w) {
        const float tr = std::max(0.22f, car_sr->car_.car.wheel_centres_body[size_t(w)][1]);
        const float bx = car_sr->wheel_poses_[w].centre[0];
        const float by = car_sr->wheel_poses_[w].centre[1] - tr;
        const float bz = car_sr->wheel_poses_[w].centre[2];
        wx[w] = bm[0] * bx + bm[4] * by + bm[8] * bz + bm[12];
        wy[w] = bm[1] * bx + bm[5] * by + bm[9] * bz + bm[13];
        wz[w] = bm[2] * bx + bm[6] * by + bm[10] * bz + bm[14];
      }
      const float avg_y = 0.25f * (wy[0] + wy[1] + wy[2] + wy[3]);
      cy = avg_y + 0.032f;
      const float dx_lr = 0.5f * ((wx[1] - wx[0]) + (wx[3] - wx[2]));
      const float dz_rf = 0.5f * ((wz[2] - wz[0]) + (wz[3] - wz[1]));
      if (std::fabs(dx_lr) > 0.3f) {
        tilt_x = std::clamp(0.5f * ((wy[1] - wy[0]) + (wy[3] - wy[2])) / dx_lr, -0.25f, 0.25f);
      }
      if (std::fabs(dz_rf) > 0.5f) {
        tilt_z = std::clamp(0.5f * ((wy[2] - wy[0]) + (wy[3] - wy[1])) / dz_rf, -0.25f, 0.25f);
      }
    }

    // Derive per-car normalized wheel contact patch coordinates & suspension clearance from live poses/rest hubs.
    float f_u = 0.58f, f_v = -0.54f, r_u = 0.58f, r_v = 0.54f;
    float clearance = 0.25f;
    if (car_sr) {
      const auto& rest_w = car_sr->car_.car.wheel_centres;
      const auto& rest_b = car_sr->car_.car.wheel_centres_body;
      float fl_x = std::fabs(rest_w[0][0]), fr_x = std::fabs(rest_w[1][0]);
      float rl_x = std::fabs(rest_w[2][0]), rr_x = std::fabs(rest_w[3][0]);
      if (fl_x + fr_x > 0.2f && rl_x + rr_x > 0.2f) {
        f_u = std::clamp(0.5f * (fl_x + fr_x) / hx, 0.35f, 0.84f);
        r_u = std::clamp(0.5f * (rl_x + rr_x) / hx, 0.35f, 0.84f);
        const float fz = 0.5f * (rest_w[0][2] + rest_w[1][2]);
        const float rz = 0.5f * (rest_w[2][2] + rest_w[3][2]);
        f_v = std::clamp((fz - cz) / hz, -0.82f, 0.82f);
        r_v = std::clamp((rz - cz) / hz, -0.82f, 0.82f);
      }
      if (car_sr->have_wheel_poses_) {
        float avg_drop = 0.0f;
        for (int w = 0; w < 4; ++w) {
          // Lower wheel hub relative to rest body frame => chassis lifted higher off the road.
          avg_drop += (rest_b[size_t(w)][1] - car_sr->wheel_poses_[w].centre[1]);
        }
        avg_drop *= 0.25f;
        clearance = std::clamp(0.25f + avg_drop * 2.4f, 0.0f, 1.0f);
      }
    }

    float local[16] = {hx, hx * tilt_x, 0, 0,  0, 1, 0, 0,  0, hz * tilt_z, hz, 0,  cx, cy, cz, 1};
    ContactPush push{};
    if (car_model) {
      multiply(car_model, local, push.model);
    } else {
      std::memcpy(push.model, local, sizeof push.model);
    }
    // CAR-20: Fade airborne contact shadow smoothly to 0 over 0.05..0.85 m height above ground
    // so jumping cars never carry a dark shadow plate floating underneath them in mid-air.
    if (active_ground) {
      const float rpx = push.model[12] - world_transform_[12];
      const float rpy = push.model[13] - world_transform_[13];
      const float rpz = push.model[14] - world_transform_[14];
      const float sx = world_transform_[0] * rpx + world_transform_[1] * rpy + world_transform_[2] * rpz;
      const float sy = world_transform_[4] * rpx + world_transform_[5] * rpy + world_transform_[6] * rpz;
      const float sz = world_transform_[8] * rpx + world_transform_[9] * rpy + world_transform_[10] * rpz;
      drive::Hit gh;
      const double start_y = double(sy) + 0.65;
      if (active_ground->raycast({world_origin_[0] + double(sx), start_y, world_origin_[1] + double(sz)},
                                 {0.0, -1.0, 0.0}, 12.0, gh)) {
        const float gy = float(start_y - gh.distance);
        const float airborne_h = (sy - 0.032f) - gy;
        if (airborne_h > 0.05f) {
          const float u = std::clamp((airborne_h - 0.05f) / 0.80f, 0.0f, 1.0f);
          const float fade = 1.0f - (u * u * (3.0f - 2.0f * u));
          strength *= fade;
          clearance = std::clamp(clearance + u * 0.75f, 0.0f, 1.0f);
        }
      }
    }
    if (strength <= 0.005f) return;
    push.params[0] = strength;
    push.params[1] = min_dark;
    push.params[2] = 0.24f;  // rounded body footprint corner radius
    push.params[3] = clearance;
    push.wheels_uv[0] = f_u;
    push.wheels_uv[1] = f_v;
    push.wheels_uv[2] = r_u;
    push.wheels_uv[3] = r_v;
    vkCmdPushConstants(cmd, contact_shadow_pipe_layout_,
                       VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(ContactPush), &push);
    vkCmdDraw(cmd, 6, 1, 0, 0);
  };

  if (draw_car_ && !cockpit_camera_active_ && have_bounds_) {
    draw_one(this, nullptr, bounds_min_, bounds_max_, 0.92f);
  }
  for (const auto& in : instances_) {
    if (!in.car || !in.car->have_bounds_) continue;
    const float fa = std::clamp(in.fade_alpha, 0.0f, 1.0f);
    if (fa <= 0.01f) continue;
    draw_one(in.car, in.model, in.car->bounds_min_, in.car->bounds_max_, 0.88f * fa);
  }
  vkCmdSetDepthBias(cmd, 0.0f, 0.0f, 0.0f);
}

void Showroom::record_z_prepass(VkCommandBuffer cmd) {
  if (world_textured_ && !world_draws_.empty()) {
    if (arena_on() && gpu_world_->table_rows() > 0) {
      WorldGpu::DrawParams dp;
      dp.frame_set = frame_set_;
      std::memcpy(dp.model, world_transform_, sizeof dp.model);
      for (int k = 0; k < 3; ++k) dp.sun[k] = world_sun_[k];
      for (int k = 0; k < 4; ++k) dp.up[k] = world_up_[k];
      dp.bias_sign = r_.reverse_z() ? 1.0f : -1.0f;
      dp.decal_bias_constant = kDecalBiasConstant;
      dp.decal_bias_slope = kDecalBiasSlope;
      dp.wind_speed = wind_speed_;
      dp.wind_amplitude = wind_amplitude_;
      gpu_world_->record_z_prepass(cmd, dp);
    } else if (world_z_prepass_) {
      world_bind_buffers(cmd, false);
      vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, world_pipeline_layout_, 0, 1, &frame_set_, 0, nullptr);
      vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, world_z_prepass_);
      float clip[16];
      for (int c = 0; c < 4; ++c)
        for (int r = 0; r < 4; ++r) {
          float s = 0;
          for (int k = 0; k < 4; ++k) s += frame_.view_projection[k * 4 + r] * world_transform_[c * 4 + k];
          clip[c * 4 + r] = s;
        }
      float planes[4][4];
      for (int c = 0; c < 4; ++c) {
        const float x = clip[c * 4 + 0], y = clip[c * 4 + 1], w = clip[c * 4 + 3];
        planes[0][c] = w + x, planes[1][c] = w - x, planes[2][c] = w + y, planes[3][c] = w - y;
      }
      auto outside = [&](const WorldGeometry::Draw& d) {
        for (const auto& p : planes) {
          const float x = p[0] >= 0 ? d.box_max[0] : d.box_min[0];
          const float y = p[1] >= 0 ? d.box_max[1] : d.box_min[1];
          const float z = p[2] >= 0 ? d.box_max[2] : d.box_min[2];
          if (p[0] * x + p[1] * y + p[2] * z + p[3] < 0) return true;
        }
        return false;
      };
      const auto eye = eye_in_scenery(world_transform_);
      for (const auto& d : world_draws_) {
        if (!d.cull || d.blend != 0 || d.decal != 0) continue;
        // Skip LOD-dithered (128=LodNear, 256=LodFar, 512=LodOne) and water (32768) draws.
        if ((d.flags_u32 & (128u | 256u | 512u | 32768u)) != 0u) continue;
        if (fading_on_ && d.fade_in) continue;
        if ((world_cull_ && outside(d)) || near_lod_beyond(d, eye)) continue;
        ShowroomPush push = d.push;
        world_draw_model(d, world_transform_, push.model);
        vkCmdPushConstants(cmd, world_pipeline_layout_, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0,
                           sizeof(ShowroomPush), &push);
        vkCmdDrawIndexed(cmd, d.index_count, 1, d.first_index, d.vertex_offset, 0);
      }
    }
  }
  if (draw_car_ && car_z_prepass_ && !draws_.empty()) {
    const VkDeviceSize zero = 0;
    vkCmdBindVertexBuffers(cmd, 0, 1, &vertex_buffer_.buffer, &zero);
    vkCmdBindIndexBuffer(cmd, index_buffer_.buffer, 0, VK_INDEX_TYPE_UINT32);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline_layout_, 0, 1, &frame_set_, 0, nullptr);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, car_z_prepass_);
    const bool use_drive_lod1_z = have_drive_lod1_ && !force_max_lod_ && world_lit_ && !hub_room_active_ && !cockpit_camera_active_;
    const bool cull_ext_cockpit_z = !cockpit_camera_active_ && world_lit_ && !hub_room_active_;
    for (const auto& d : draws_) {
      if (d.glass || d.detached || d.is_blur_rim) continue;
      if (cull_ext_cockpit_z) {
        if (d.cockpit_role >= 1) continue;
        if (uint32_t(d.push.params[0] + 0.5f) == 5u) continue;  // kGauge
      }
      const uint32_t dfl = uint32_t(std::lround(d.push.params[1]));
      if ((dfl & kFlagCutout) != 0u) continue;
      if (have_drive_lod1_ &&
          (use_drive_lod1_z ? (d.lod_group == 1u || d.lod_group == 3u) : (d.lod_group == 2u))) {
        continue;
      }
      if (d.is_static_spoke && d.push.params[3] > 0.35f) continue;
      vkCmdPushConstants(cmd, pipeline_layout_, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0,
                         sizeof(ShowroomPush), &d.push);
      vkCmdDrawIndexed(cmd, d.index_count, 1, d.first_index, d.vertex_offset, 0);
    }
  }
}

void Showroom::record_all_instances(VkCommandBuffer cmd, bool depth_equal, int pass_mode, int glass_order_mode) {
  if (instances_.empty()) return;
  if (!car_inst_buf_.ready() || !frame_set_) {
    if (pass_mode == 2) return;
    for (const auto& in : instances_)
      if (in.car) in.car->record_instance(cmd, in.model, in.has_lamps ? &in.lamps : nullptr);
    return;
  }
  thread_local std::vector<Showroom*> groups;
  groups.clear();
  for (const auto& in : instances_) {
    if (in.car && std::find(groups.begin(), groups.end(), in.car) == groups.end()) groups.push_back(in.car);
  }
  // Extract 5 camera clip planes (L/R/T/B + near) from view_projection to skip offscreen/behind-camera car groups.
  float clip_planes[5][4];
  float clip_plane_len[5];
  const float* vp = frame_.view_projection;
  const bool rev_z = r_.reverse_z();
  for (int c = 0; c < 4; ++c) {
    const float x = vp[c * 4 + 0];
    const float y = vp[c * 4 + 1];
    const float z = vp[c * 4 + 2];
    const float wv = vp[c * 4 + 3];
    clip_planes[0][c] = wv + x;
    clip_planes[1][c] = wv - x;
    clip_planes[2][c] = wv + y;
    clip_planes[3][c] = wv - y;
    clip_planes[4][c] = rev_z ? (wv - z) : z;  // near plane: z <= w (revZ) or z >= 0 (stdZ)
  }
  for (int p = 0; p < 5; ++p) {
    clip_plane_len[p] = std::sqrt(clip_planes[p][0] * clip_planes[p][0] + clip_planes[p][1] * clip_planes[p][1] +
                                  clip_planes[p][2] * clip_planes[p][2]);
  }
  auto sphere_visible = [&](const float m[16], float cx, float cy, float cz, float radius) -> bool {
    const float px = m[0] * cx + m[4] * cy + m[8] * cz + m[12];
    const float py = m[1] * cx + m[5] * cy + m[9] * cz + m[13];
    const float pz = m[2] * cx + m[6] * cy + m[10] * cz + m[14];
    for (int p = 0; p < 5; ++p) {
      if (clip_planes[p][0] * px + clip_planes[p][1] * py + clip_planes[p][2] * pz + clip_planes[p][3] +
              clip_plane_len[p] * radius <
          0.0f) {
        return false;
      }
    }
    return true;
  };
  // Precompute per-group SSBO slice offsets, visibility, and distance so CAR-19 can sort
  // transparent car glass groups back-to-front without perturbing SSBO instance offsets.
  struct GroupBatch {
    Showroom* car = nullptr;
    uint32_t offset = 0;
    uint32_t solid_count = 0;
    float min_inst_d2 = 1e18f;
    float max_inst_d2 = 0.0f;
    bool any_visible = false;
    std::vector<float> fade_alphas;
  };
  thread_local std::vector<GroupBatch> batches;
  batches.clear();
  batches.reserve(groups.size());
  uint32_t offset = 0;
  for (Showroom* g : groups) {
    // CAR-17: Compute per-group bounding sphere center & radius from the vehicle's actual
    // AABB so 13 m tour buses, RVs, and heavy trucks never pop off-screen near frustum edges.
    float gcx = 0.0f, gcy = 0.7f, gcz = 0.0f, g_rad = 3.5f;
    if (g->have_bounds_) {
      gcx = 0.5f * (g->bounds_min_[0] + g->bounds_max_[0]);
      gcy = 0.5f * (g->bounds_min_[1] + g->bounds_max_[1]);
      gcz = 0.5f * (g->bounds_min_[2] + g->bounds_max_[2]);
      const float hx = 0.5f * (g->bounds_max_[0] - g->bounds_min_[0]);
      const float hy = 0.5f * (g->bounds_max_[1] - g->bounds_min_[1]);
      const float hz = 0.5f * (g->bounds_max_[2] - g->bounds_min_[2]);
      g_rad = std::max(3.5f, std::sqrt(hx * hx + hy * hy + hz * hz) + 0.35f);
    }
    GroupBatch gb;
    gb.car = g;
    gb.offset = offset;
    for (const auto& in : instances_) {
      if (in.car != g) continue;
      if (sphere_visible(in.model, gcx, gcy, gcz, g_rad)) {
        gb.any_visible = true;
        const float px = in.model[0] * gcx + in.model[4] * gcy + in.model[8] * gcz + in.model[12];
        const float py = in.model[1] * gcx + in.model[5] * gcy + in.model[9] * gcz + in.model[13];
        const float pz = in.model[2] * gcx + in.model[6] * gcy + in.model[10] * gcz + in.model[14];
        const float dx = px - frame_.eye[0];
        const float dy = py - frame_.eye[1];
        const float dz = pz - frame_.eye[2];
        const float d2 = dx * dx + dy * dy + dz * dz;
        if (d2 < gb.min_inst_d2) gb.min_inst_d2 = d2;
        if (d2 > gb.max_inst_d2) gb.max_inst_d2 = d2;
      }
      if (in.fade_alpha >= 0.99f && offset + gb.solid_count < kMaxCarInstances) ++gb.solid_count;
    }
    for (const auto& in : instances_) {
      if (in.car == g && in.fade_alpha < 0.99f &&
          offset + gb.solid_count + uint32_t(gb.fade_alphas.size()) < kMaxCarInstances) {
        gb.fade_alphas.push_back(std::clamp(in.fade_alpha, 0.0f, 1.0f));
      }
    }
    const uint32_t total_count = gb.solid_count + uint32_t(gb.fade_alphas.size());
    offset += total_count;
    if (total_count == 0 || !gb.any_visible || g->draws_.empty() || g->material_sets_.empty()) continue;
    batches.push_back(std::move(gb));
  }
  if (batches.empty()) return;

  // CAR-19: In blended glass pass (pass_mode == 2), sort car groups back-to-front by distance
  // from eye and optionally partition around the player car's distance so overlapping car
  // windscreens composite in true painter's order.
  float player_d2 = 0.0f;
  if (pass_mode == 2) {
    const float pcx = have_bounds_ ? 0.5f * (bounds_min_[0] + bounds_max_[0]) : 0.0f;
    const float pcy = have_bounds_ ? 0.5f * (bounds_min_[1] + bounds_max_[1]) : 0.7f;
    const float pcz = have_bounds_ ? 0.5f * (bounds_min_[2] + bounds_max_[2]) : 0.0f;
    const float pdx = pcx - frame_.eye[0];
    const float pdy = pcy - frame_.eye[1];
    const float pdz = pcz - frame_.eye[2];
    player_d2 = pdx * pdx + pdy * pdy + pdz * pdz;
    std::stable_sort(batches.begin(), batches.end(),
                     [](const GroupBatch& a, const GroupBatch& b) { return a.min_inst_d2 > b.min_inst_d2; });
  }

  const uint32_t slot_base = r_.frame_slot() * kMaxCarInstances;
  // Match the GPU headlight UBO gate (vol_beam_count_ > 0 && vol_night_factor_ > 0.015) so
  // dynamic point lights (braking, reverse, exhaust backfires) never toggle projected headlights
  // on/off by flipping between *_day_ and full pipelines during dusk/dawn or high-beam override.
  const bool inst_has_hl = (vol_beam_count_ > 0u && vol_night_factor_ > 0.015f);
  const bool inst_has_dyn = (frame_.dyn_light_meta[0] >= 0.5f);
  const int inst_dyn_cnt = inst_has_dyn ? std::clamp(int(frame_.dyn_light_meta[0] + 0.5f), 0, 6) : 0;
  const VkPipeline op_pipe_full =
      (depth_equal && opaque_inst_after_z_)
          ? opaque_inst_after_z_
          : (opaque_inst_ ? opaque_inst_ : ((depth_equal && opaque_after_z_) ? opaque_after_z_ : opaque_));
  const VkPipeline op_pipe_day = (!depth_equal && opaque_inst_day_) ? opaque_inst_day_ : op_pipe_full;
  const VkPipeline op_cutout_pipe = opaque_cutout_ ? opaque_cutout_ : op_pipe_full;
  vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline_layout_, 0, 1, &frame_set_, 0, nullptr);
  const int pass_begin = (pass_mode == 2) ? 1 : 0;
  const int pass_end = (pass_mode == 1) ? 1 : 2;
  for (const GroupBatch& gb : batches) {
    if (pass_mode == 2) {
      if (glass_order_mode == 1 && gb.min_inst_d2 < player_d2) continue;
      if (glass_order_mode == 2 && gb.min_inst_d2 >= player_d2) continue;
    }
    Showroom* g = gb.car;
    const uint32_t solid_count = gb.solid_count;
    const float min_inst_d2 = gb.min_inst_d2;
    const uint32_t grp_offset = gb.offset;
    const auto& fade_alphas = gb.fade_alphas;
    // Distance-based runtime LOD detail culling for distant AI/traffic cars:
    // scale ALL guest thresholds with model_lod_scale_ and keep interior/calipers/LOD1 intact
    // well past close racing distance so nearby cars never pop.
#ifdef __ANDROID__
    const float mid_dist = 10.0f * model_lod_scale_;
    const float far_dist = (low_memory_mode_ ? 36.0f : 48.0f) * model_lod_scale_;
    const float far_lod_d = (low_memory_mode_ ? 5.0f : 6.0f) * model_lod_scale_;
    // Opponent cabins sit behind tinted glass: skipping guest interiors on mobile cuts ~120 draws
    // and ~40k triangles across 8-car race packs with zero visible exterior pop.
    const float interior_dist = 0.0f;
    const float caliper_dist = (low_memory_mode_ ? 4.0f : 6.0f) * model_lod_scale_;
#else
    const float mid_dist = (low_memory_mode_ ? 48.0f : 90.0f) * model_lod_scale_;
    const float far_dist = (low_memory_mode_ ? 120.0f : 180.0f) * model_lod_scale_;
    const float far_lod_d = (low_memory_mode_ ? 40.0f : 75.0f) * model_lod_scale_;
    const float interior_dist = (low_memory_mode_ ? 32.0f : 55.0f) * model_lod_scale_;
    const float caliper_dist = (low_memory_mode_ ? 26.0f : 45.0f) * model_lod_scale_;
#endif
    const bool use_far_lod = !force_max_lod_ && !g->far_draws_.empty() && min_inst_d2 > far_lod_d * far_lod_d;
    const bool lod_mid = !force_max_lod_ && min_inst_d2 > mid_dist * mid_dist;
    const bool lod_far = !force_max_lod_ && min_inst_d2 > far_dist * far_dist;
    bool hit_by_dyn = false;
    if (inst_dyn_cnt > 0) {
      for (const auto& in : instances_) {
        if (in.car != g) continue;
        for (int li = 0; li < inst_dyn_cnt; ++li) {
          const float dx = in.model[12] - frame_.dyn_light_pos[li][0];
          const float dy = in.model[13] + 0.7f - frame_.dyn_light_pos[li][1];
          const float dz = in.model[14] - frame_.dyn_light_pos[li][2];
          const float rl = frame_.dyn_light_pos[li][3] + 1.8f;
          if (dx * dx + dy * dy + dz * dz < rl * rl) {
            hit_by_dyn = true;
            break;
          }
        }
        if (hit_by_dyn) break;
      }
    }
    const bool inst_can_day = (!inst_has_hl || min_inst_d2 > 36.0f * 36.0f) && !hit_by_dyn;
    const VkPipeline op_pipe = inst_can_day ? op_pipe_day : op_pipe_full;
    const bool skip_guest_interior = !force_max_lod_ && g->guest_ && min_inst_d2 >= (interior_dist * interior_dist);
    const bool skip_guest_caliper = !force_max_lod_ && g->guest_ && min_inst_d2 > (caliper_dist * caliper_dist);
    const auto& inst_draws = use_far_lod ? g->far_draws_ : g->draws_;
    const VkDeviceSize zero = 0;
    vkCmdBindVertexBuffers(cmd, 0, 1, &g->vertex_buffer_.buffer, &zero);
    vkCmdBindIndexBuffer(cmd, g->index_buffer_.buffer, 0, VK_INDEX_TYPE_UINT32);
    if (solid_count > 0) {
      for (int pass = pass_begin; pass < pass_end; ++pass) {
        VkPipeline bound_p = VK_NULL_HANDLE;
        uint32_t bound_desc = UINT32_MAX;
        const int sub_end = (pass == 0 && op_cutout_pipe != op_pipe) ? 2 : 1;
        for (int sub = 0; sub < sub_end; ++sub) {
          for (const auto& d : inst_draws) {
            if (d.detached) continue;
            if (d.is_blur_rim && d.push.params[3] <= 0.05f) continue;
            if (d.is_static_spoke && d.push.params[3] >= 0.85f) continue;
            // CAR-09: Smoothly alpha-fade spinning static spokes in blended pass (pass == 1)
            // instead of IGN screen-door stipple in the opaque pass.
            const bool fading_spoke = d.is_static_spoke && d.push.params[3] > 0.35f;
            const bool in_glass_pass = d.glass || fading_spoke;
            if (in_glass_pass != (pass == 1)) continue;
            if (d.cockpit_role >= 1) continue;
            const uint32_t kl = uint32_t(d.push.params[0] + 0.5f);
            if (g->guest_ && kl == 5u) continue;  // kGauge never legible on opponent/traffic cars
            if ((lod_mid || skip_guest_interior) && kl == 4u) continue;  // kInterior
            if ((lod_mid || skip_guest_caliper) && kl == 8u) continue;   // kCaliper
            if (lod_far && d.glass && d.is_cover) continue;
#ifdef __ANDROID__
            if (lod_mid && g->guest_ && d.glass && d.is_cover) continue;
            if (lod_mid && g->guest_ && d.is_rotor) continue;
            if (lod_mid && g->guest_ && !d.glass && d.lamp_channel == drive::LampChannel::kNone && d.index_count < 192u)
              continue;
            if (min_inst_d2 > 22.0f * 22.0f && g->guest_ && !d.glass && d.lamp_channel == drive::LampChannel::kNone &&
                kl != 1u && kl != 6u && d.index_count < 360u)
              continue;
#endif
            const uint32_t base_fl = uint32_t(std::lround(d.push.params[1]));
            const bool needs_discard = (pass == 0) && ((base_fl & kFlagCutout) != 0u);
            if (pass == 0 && sub_end == 2 && (needs_discard != (sub == 1))) continue;
            ShowroomPush push = d.push;
            uint32_t flags = base_fl | kFlagInstanced;
            flags |= (uint32_t(d.lamp_channel) & 31u) << 14u;
            push.params[1] = float(flags);
            if (d.is_blur_rim && pass == 1) {
              // CAR-09: Smooth cross-fade across wheel0..3.xds blur tiers for instanced cars too.
              if (bound_p != glass_) {
                vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, bound_p = glass_);
                if (lod_mid) r_.apply_vrs(cmd);
                else r_.reset_vrs(cmd);
              }
              const float wblur = std::clamp(d.push.params[3], 0.0f, 1.0f);
              const float tf = wblur * 3.0f;
              const int t0 = std::clamp(int(std::floor(tf)), 0, 3);
              const int t1 = std::min(t0 + 1, 3);
              const float frac = std::clamp(tf - float(t0), 0.0f, 1.0f);
              auto resolve_tier = [&](int t) -> uint32_t {
                for (int k = t; k >= 0; --k) {
                  if (d.blur_descriptors[size_t(k)] != UINT32_MAX) return d.blur_descriptors[size_t(k)];
                }
                return d.descriptor;
              };
              const uint32_t desc0 = resolve_tier(t0);
              const uint32_t desc1 = resolve_tier(t1);
              auto draw_tier = [&](uint32_t desc, float weight) {
                if (weight <= 0.01f) return;
                if (desc != bound_desc) {
                  bound_desc = desc;
                  vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline_layout_, 1, 1,
                                          &g->material_sets_[desc], 0, nullptr);
                }
                push.tint[3] = weight;
                vkCmdPushConstants(cmd, pipeline_layout_, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0,
                                   sizeof(ShowroomPush), &push);
                vkCmdDrawIndexed(cmd, d.index_count, solid_count, d.first_index, d.vertex_offset,
                                 slot_base + grp_offset);
                ++car_draws_;
              };
              if (!lod_mid && desc0 != desc1 && frac > 0.02f && frac < 0.98f) {
                draw_tier(desc0, 1.0f - frac);
                draw_tier(desc1, frac);
              } else {
                draw_tier(frac >= 0.5f ? desc1 : desc0, 1.0f);
              }
              continue;
            }
            if (d.descriptor != bound_desc) {
              bound_desc = d.descriptor;
              vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline_layout_, 1, 1,
                                      &g->material_sets_[d.descriptor], 0, nullptr);
            }
#ifdef __ANDROID__
            const bool dual_cover = false;
#else
            const bool dual_cover = !lod_mid && (pass == 1 && d.is_cover && glass_mul_ && glass_add_);
#endif
            if (dual_cover) {
              if (bound_p != glass_mul_) vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, bound_p = glass_mul_);
              push.params[2] = 7.0f;
              vkCmdPushConstants(cmd, pipeline_layout_, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0,
                                 sizeof(ShowroomPush), &push);
              vkCmdDrawIndexed(cmd, d.index_count, solid_count, d.first_index, d.vertex_offset, slot_base + grp_offset);
              if (bound_p != glass_add_) vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, bound_p = glass_add_);
              push.params[2] = 8.0f;
              vkCmdPushConstants(cmd, pipeline_layout_, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0,
                                 sizeof(ShowroomPush), &push);
              vkCmdDrawIndexed(cmd, d.index_count, solid_count, d.first_index, d.vertex_offset, slot_base + grp_offset);
              car_draws_ += 2u;
            } else {
              VkPipeline want = pass ? glass_ : (needs_discard ? op_cutout_pipe : op_pipe);
              if (bound_p != want) {
                vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, bound_p = want);
#ifdef __ANDROID__
                r_.apply_vrs(cmd);
#else
                if (!pass || lod_mid) r_.apply_vrs(cmd);
                else r_.reset_vrs(cmd);
#endif
              }
              vkCmdPushConstants(cmd, pipeline_layout_, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0,
                                 sizeof(ShowroomPush), &push);
              vkCmdDrawIndexed(cmd, d.index_count, solid_count, d.first_index, d.vertex_offset, slot_base + grp_offset);
              ++car_draws_;
            }
          }
        }
      }
    }
    // Smooth alpha fade-in/out for spawning/despawning traffic cars (pass_mode == 2 blended pass).
    if (!fade_alphas.empty() && pass_mode != 1 && opaque_fade_) {
      vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, opaque_fade_);
      uint32_t bound_desc = UINT32_MAX;
      for (uint32_t fi = 0; fi < uint32_t(fade_alphas.size()); ++fi) {
        const float a = fade_alphas[fi];
        if (a <= 0.005f) continue;
        const float bc[4] = {a, a, a, a};
        vkCmdSetBlendConstants(cmd, bc);
        const uint32_t inst_slot = slot_base + grp_offset + solid_count + fi;
        for (const auto& d : inst_draws) {
          if (d.detached || d.is_blur_rim) continue;
          if (d.cockpit_role >= 1) continue;
          if (d.glass && d.is_cover) continue;
          const uint32_t kl = uint32_t(d.push.params[0] + 0.5f);
          if (g->guest_ && kl == 5u) continue;
          if ((lod_mid || skip_guest_interior) && kl == 4u) continue;
          if ((lod_mid || skip_guest_caliper) && kl == 8u) continue;
          ShowroomPush push = d.push;
          uint32_t flags = uint32_t(push.params[1]) | kFlagInstanced;
          flags |= (uint32_t(d.lamp_channel) & 31u) << 14u;
          push.params[1] = float(flags);
          if (d.descriptor != bound_desc) {
            bound_desc = d.descriptor;
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline_layout_, 1, 1,
                                    &g->material_sets_[d.descriptor], 0, nullptr);
          }
          vkCmdPushConstants(cmd, pipeline_layout_, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0,
                             sizeof(ShowroomPush), &push);
          vkCmdDrawIndexed(cmd, d.index_count, 1, d.first_index, d.vertex_offset, inst_slot);
          ++car_draws_;
        }
      }
    }
  }
}


void Showroom::record_instance(VkCommandBuffer cmd, const float m[16], const drive::LampShaderVectors* lamps) {
  if (draws_.empty() || material_sets_.empty()) return;
  const drive::LampShaderVectors& active_lamps = lamps ? *lamps : lamp_vectors_;
  VkDeviceSize zero = 0;
  vkCmdBindVertexBuffers(cmd, 0, 1, &vertex_buffer_.buffer, &zero);
  vkCmdBindIndexBuffer(cmd, index_buffer_.buffer, 0, VK_INDEX_TYPE_UINT32);
  vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline_layout_, 0, 1, &frame_set_, 0,
                          nullptr);
  for (int pass = 0; pass < 2; ++pass) {
    VkPipeline bound_p = VK_NULL_HANDLE;
    for (const auto& d : draws_) {
      if (d.detached) continue;
      if (d.is_blur_rim && d.push.params[3] <= 0.05f) continue;
      if (d.is_static_spoke && d.push.params[3] >= 0.85f) continue;
      if (d.glass != (pass == 1)) continue;
      ShowroomPush push = d.push;
      multiply(m, d.push.model, push.model);
      if (d.lamp_channel != drive::LampChannel::kNone) {
        const auto rgb = drive::evaluate_lamp_emission(d.lamp_channel, active_lamps, lamp_colors_);
        if (rgb[0] > 1e-4f || rgb[1] > 1e-4f || rgb[2] > 1e-4f) {
          push.tint[0] = rgb[0];
          push.tint[1] = rgb[1];
          push.tint[2] = rgb[2];
          push.params[1] = float(uint32_t(std::lround(push.params[1])) | kFlagLampEmissive);
        }
      }
      vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline_layout_, 1, 1,
                              &material_sets_[d.descriptor], 0, nullptr);
      if (pass == 1 && d.is_cover && glass_mul_ && glass_add_) {
        if (bound_p != glass_mul_) vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, bound_p = glass_mul_);
        push.params[2] = 7.0f;
        vkCmdPushConstants(cmd, pipeline_layout_, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0,
                           sizeof(ShowroomPush), &push);
        vkCmdDrawIndexed(cmd, d.index_count, 1, d.first_index, d.vertex_offset, 0);

        if (bound_p != glass_add_) vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, bound_p = glass_add_);
        push.params[2] = 8.0f;
        vkCmdPushConstants(cmd, pipeline_layout_, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0,
                           sizeof(ShowroomPush), &push);
        vkCmdDrawIndexed(cmd, d.index_count, 1, d.first_index, d.vertex_offset, 0);
      } else {
        VkPipeline want = pass ? glass_ : opaque_;
        if (bound_p != want) {
          vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, bound_p = want);
          if (!pass) r_.apply_vrs(cmd);
        }
        vkCmdPushConstants(cmd, pipeline_layout_, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0,
                           sizeof(ShowroomPush), &push);
        vkCmdDrawIndexed(cmd, d.index_count, 1, d.first_index, d.vertex_offset, 0);
      }
    }
  }
}

void Showroom::record_instance_offscreen(VkCommandBuffer cmd, VkPipeline car_opaque, VkDescriptorSet view_frame_set,
                                         const float m[16], const drive::LampShaderVectors* lamps,
                                         VkPipeline car_glass) {
  const auto& src_draws = !far_draws_.empty() ? far_draws_ : draws_;
  if (src_draws.empty() || material_sets_.empty() || !car_opaque || !view_frame_set) return;
  const drive::LampShaderVectors& active_lamps = lamps ? *lamps : lamp_vectors_;
  VkDeviceSize zero = 0;
  vkCmdBindVertexBuffers(cmd, 0, 1, &vertex_buffer_.buffer, &zero);
  vkCmdBindIndexBuffer(cmd, index_buffer_.buffer, 0, VK_INDEX_TYPE_UINT32);
  vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline_layout_, 0, 1, &view_frame_set, 0, nullptr);
  const int passes = (car_glass != VK_NULL_HANDLE) ? 2 : 1;
  for (int pass = 0; pass < passes; ++pass) {
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pass == 0 ? car_opaque : car_glass);
    uint32_t bound_desc = UINT32_MAX;
    for (const auto& d : src_draws) {
      if (d.detached || d.is_blur_rim) continue;
      if (d.glass != (pass == 1)) continue;
      if (d.cockpit_role >= 0) continue;
      if (pass == 1 && d.is_cover) continue;
      const uint32_t kl = uint32_t(d.push.params[0] + 0.5f);
      if (kl == 4u || kl == 5u || kl == 8u) continue;  // kInterior, kGauge, kCaliper
      ShowroomPush push = d.push;
      multiply(m, d.push.model, push.model);
      if (d.lamp_channel != drive::LampChannel::kNone) {
        const auto rgb = drive::evaluate_lamp_emission(d.lamp_channel, active_lamps, lamp_colors_);
        if (rgb[0] > 1e-4f || rgb[1] > 1e-4f || rgb[2] > 1e-4f) {
          push.tint[0] = rgb[0];
          push.tint[1] = rgb[1];
          push.tint[2] = rgb[2];
          push.params[1] = float(uint32_t(push.params[1]) | kFlagLampEmissive);
        }
      }
      if (d.descriptor != bound_desc) {
        bound_desc = d.descriptor;
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline_layout_, 1, 1,
                                &material_sets_[d.descriptor], 0, nullptr);
      }
      vkCmdPushConstants(cmd, pipeline_layout_, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0,
                         sizeof(ShowroomPush), &push);
      vkCmdDrawIndexed(cmd, d.index_count, 1, d.first_index, d.vertex_offset, 0);
    }
  }
}

void Showroom::record_player_mirror_rear(VkCommandBuffer cmd, VkPipeline car_opaque, VkDescriptorSet view_frame_set,
                                         float min_rear_z) {
  if (draws_.empty() || material_sets_.empty() || !car_opaque || !view_frame_set) return;
  VkDeviceSize zero = 0;
  vkCmdBindVertexBuffers(cmd, 0, 1, &vertex_buffer_.buffer, &zero);
  vkCmdBindIndexBuffer(cmd, index_buffer_.buffer, 0, VK_INDEX_TYPE_UINT32);
  vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, car_opaque);
  vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline_layout_, 0, 1, &view_frame_set, 0, nullptr);
  uint32_t bound_desc = UINT32_MAX;
  for (const auto& d : draws_) {
    if (d.glass || d.detached || d.is_blur_rim || d.cockpit_role >= 0) continue;
    if (have_drive_lod1_ && (d.lod_group == 1u || d.lod_group == 3u)) continue;
    const uint32_t klass = uint32_t(d.push.params[0] + 0.5f);
    if (klass == 4u || klass == 5u) continue;  // kInterior, kGauge
    const uint32_t flags = uint32_t(std::lround(d.push.params[1]));
    if ((flags & kFlagMirror) != 0u) continue;
    // Clip to rear bodywork past mirror plane so side mirrors see rear haunch/fender/wing without mirror/cabin blockage.
    if (d.part_max[2] <= min_rear_z + 0.15f || d.centre[2] <= min_rear_z - 0.55f) continue;
    const std::string pn = lower(d.part_name);
    if (pn.rfind("mirror", 0) == 0 || pn.rfind("interior", 0) == 0 || pn.rfind("cockpit", 0) == 0 ||
        pn.rfind("dash", 0) == 0 || pn.rfind("seat", 0) == 0 || pn.rfind("steering", 0) == 0 ||
        pn.rfind("hood", 0) == 0 || pn.rfind("bumperf", 0) == 0) {
      continue;
    }
    ShowroomPush push = d.push;
    if (d.lamp_channel != drive::LampChannel::kNone) {
      const auto rgb = drive::evaluate_lamp_emission(d.lamp_channel, lamp_vectors_, lamp_colors_);
      if (rgb[0] > 1e-4f || rgb[1] > 1e-4f || rgb[2] > 1e-4f) {
        push.tint[0] = rgb[0];
        push.tint[1] = rgb[1];
        push.tint[2] = rgb[2];
        push.params[1] = float(flags | kFlagLampEmissive);
      }
    }
    if (d.descriptor != bound_desc) {
      bound_desc = d.descriptor;
      vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline_layout_, 1, 1,
                              &material_sets_[d.descriptor], 0, nullptr);
    }
    vkCmdPushConstants(cmd, pipeline_layout_, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0,
                       sizeof(ShowroomPush), &push);
    vkCmdDrawIndexed(cmd, d.index_count, 1, d.first_index, d.vertex_offset, 0);
  }
}


void Showroom::set_world_transform(const float transform[16]) {
  std::memcpy(world_transform_, transform, sizeof world_transform_);
}

void Showroom::set_world_light(const float sun[3], const float up[3], float exposure) {
  for (int k = 0; k < 3; ++k) world_sun_[k] = sun[k], world_up_[k] = up[k];
  world_up_[3] = exposure;
  world_lit_ = true;
}


void Showroom::record_world(VkCommandBuffer cmd) {
  record_world_opaque(cmd);
  if (world_textured_ && sky_ready_ && !sky_hidden_) {
    record_sky_draw(cmd);
    r_.mark(cmd, "sky");
  }
  record_world_blended(cmd);
}

void Showroom::record_world_opaque(VkCommandBuffer cmd) {
  current_world_swap_ = 2.0f;
  if (world_draws_.empty() || material_sets_.empty()) return;
  world_bind_buffers(cmd, false);
  if (world_textured_) {
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, world_pipeline_layout_, 0, 1, &frame_set_, 0, nullptr);
    world_stats_ = {};
    float swap = 2.0f;
    if (fading_on_) {
      const double t =
          std::chrono::duration<double>(std::chrono::steady_clock::now() - fade_start_).count() / swap_fade_seconds_;
      if (t >= 1.0) drop_fading_world(false);
      else swap = float(std::max(t, 0.0));
    }
    current_world_swap_ = swap;
    if (arena_on() && gpu_world_->table_rows() > 0) {
      // The opaque and cut-out draws, culled on the GPU into indirect batches.
      WorldGpu::DrawParams dp;
      dp.frame_set = frame_set_;
      std::memcpy(dp.model, world_transform_, sizeof dp.model);
      for (int k = 0; k < 3; ++k) dp.sun[k] = world_sun_[k];
      for (int k = 0; k < 4; ++k) dp.up[k] = world_up_[k];
      dp.swap = swap;
      dp.bias_sign = r_.reverse_z() ? 1.0f : -1.0f;
      dp.decal_bias_constant = kDecalBiasConstant;
      dp.decal_bias_slope = kDecalBiasSlope;
      dp.depth_prepass = r_.z_prepass();
      dp.time_sec = tod_real_time_;
      dp.wind_speed = wind_speed_;
      dp.wind_amplitude = wind_amplitude_;
      gpu_world_->record_draw(cmd, dp);
      const size_t tested = gpu_world_->last_tested(), drawn = gpu_world_->last_drawn();
      const size_t trees_drawn = gpu_world_->last_trees_drawn();
      world_stats_.drawn += drawn + (trees_drawn > 0 ? 1 : 0);
      world_stats_.culled += tested > drawn ? tested - drawn : 0;
      world_stats_.indices += trees_drawn * 6;
      world_stats_.white += gpu_table_white_;
      world_stats_.layer_fallback += gpu_table_layer_fallback_;
      r_.mark(cmd, "world gpu");
    }
    record_world_textured(cmd, world_draws_, world_transform_, swap, false, 1);
    if (fading_on_) {
      const float dx = float(fading_.origin[0] - world_origin_[0]), dz = float(fading_.origin[1] - world_origin_[1]);
      float m[16];
      std::memcpy(m, world_transform_, sizeof m);
      for (int r = 0; r < 4; ++r) m[12 + r] += world_transform_[r] * dx + world_transform_[8 + r] * dz;
      world_bind_buffers(cmd, true);
      record_world_textured(cmd, fading_.draws, m, 3.0f + swap, true, 1);
    }
    return;
  }
  vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline_layout_, 0, 1, &frame_set_, 0, nullptr);
  vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline_layout_, 1, 1, &material_sets_[0], 0,
                          nullptr);
  vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, opaque_);
  r_.apply_vrs(cmd);
  for (const auto& d : world_draws_) {
    ShowroomPush push = d.push;
    std::memcpy(push.model, world_transform_, sizeof push.model);
    vkCmdPushConstants(cmd, pipeline_layout_, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0,
                       sizeof(ShowroomPush), &push);
    vkCmdDrawIndexed(cmd, d.index_count, 1, d.first_index, 0, 0);
  }
}

void Showroom::record_world_blended(VkCommandBuffer cmd) {
  if (!world_textured_ || material_sets_.empty()) return;
  const float swap = current_world_swap_;
  vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, world_pipeline_layout_, 0, 1, &frame_set_, 0, nullptr);
  if (!world_draws_.empty()) {
    world_bind_buffers(cmd, false);
    record_world_textured(cmd, world_draws_, world_transform_, swap, false, 2);
    if (fading_on_) {
      const float dx = float(fading_.origin[0] - world_origin_[0]), dz = float(fading_.origin[1] - world_origin_[1]);
      float m[16];
      std::memcpy(m, world_transform_, sizeof m);
      for (int r = 0; r < 4; ++r) m[12 + r] += world_transform_[r] * dx + world_transform_[8 + r] * dz;
      world_bind_buffers(cmd, true);
      record_world_textured(cmd, fading_.draws, m, 3.0f + swap, true, 2);
    }
  }
  if (overlay_count_ >= 3 && overlay_buf_.ready() && world_alpha_ && world_white_set_) {
    const auto it_anchor = driving_line_anchors().find(this);
    const bool is_driving_line = it_anchor != driving_line_anchors().end() && it_anchor->second.active;
    vkCmdBindVertexBuffers(cmd, 0, 1, &overlay_buf_.buf.buffer, &overlay_vb_offset_);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, world_alpha_);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, world_pipeline_layout_, 1, 1, &world_white_set_, 0,
                            nullptr);
    const float sign = r_.reverse_z() ? 1.0f : -1.0f;
    const float bias_scale = is_driving_line ? 1.5f : 1.0f;
    vkCmdSetDepthBias(cmd, sign * kDecalBiasConstant * bias_scale, 0.0f, sign * kDecalBiasSlope * bias_scale);
    ShowroomPush push{};
    std::memcpy(push.model, world_transform_, sizeof push.model);
    std::memcpy(push.uv0, world_sun_, sizeof push.uv0);
    push.uv0[3] = 2.0f;  // swap = none (world_frag.glsl reads draw.sun.w)
    std::memcpy(push.uv1, world_up_, sizeof push.uv1);
    push.tint[0] = push.tint[1] = push.tint[2] = push.tint[3] = 1.0f;
    push.params[0] = 2.0f;                           // kAlpha
    push.params[1] = 1024.0f;                        // kFlagUnlitVertexColor
    push.params[2] = 0.0f;                           // near world (must NOT be >0.5 or world_vert pushes >=550m as UberLOD)
    push.params[3] = is_driving_line ? 2.0f : 1.0f;  // 2.0 enables FH1 3D chevron driving-line shader
    vkCmdPushConstants(cmd, world_pipeline_layout_, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0,
                       sizeof(ShowroomPush), &push);
    vkCmdDraw(cmd, overlay_count_, 1, 0, 0);
    vkCmdSetDepthBias(cmd, 0.0f, 0.0f, 0.0f);
  }
}

// The camera's eye in the scenery's frame (the transform is a rotation and
// a translation).
std::array<float, 3> Showroom::eye_in_scenery(const float transform[16]) const {
  const float e[3] = {frame_.eye[0] - transform[12], frame_.eye[1] - transform[13], frame_.eye[2] - transform[14]};
  std::array<float, 3> out{};
  for (int c = 0; c < 3; ++c) out[size_t(c)] = transform[c * 4 + 0] * e[0] + transform[c * 4 + 1] * e[1] + transform[c * 4 + 2] * e[2];
  return out;
}

// A cell of prop LOD00 copies wholly past the LOD band from the eye: every
// instance in it would be hidden (world.vert), so it is not drawn at all.
bool Showroom::near_lod_beyond(const WorldGeometry::Draw& d, const std::array<float, 3>& eye) const {
  if ((uint32_t(std::lround(d.push.params[1])) & 128u) == 0 || world_fade_[1] <= 0) return false;
  float d2 = 0;
  for (int i = 0; i < 3; ++i) {
    const float v = std::max({d.box_min[i] - eye[size_t(i)], 0.0f, eye[size_t(i)] - d.box_max[i]});
    d2 += v * v;
  }
  const float reach = world_fade_[0] + world_fade_[1] + d.prop_reach + 1.0f;
  return d2 > reach * reach;
}

void Showroom::record_world_textured(VkCommandBuffer cmd, const std::vector<WorldGeometry::Draw>& draws,
                                     const float transform[16], float swap, bool outgoing, int pass_mode) {
  {
    VkPipeline bound = VK_NULL_HANDLE;
    VkDescriptorSet bound_set = VK_NULL_HANDLE;
    // The benchmark's split (Renderer::mark): the sky, then each blend group.
    static const char* const kGroup[] = {"world opaque", "world cut-outs", "world blended"};
    int group = outgoing ? 99 : -1;  // the outgoing scenery adds no marks
    // The view's side planes in the scenery's frame (clip = view_projection
    // x the scenery's transform, column-major): w + x, w - x, w + y, w - y.
    // A box wholly outside one of them is not drawn. The near and far
    // planes are left out (the far ring's depth push).
    float clip[16];
    for (int c = 0; c < 4; ++c)
      for (int r = 0; r < 4; ++r) {
        float s = 0;
        for (int k = 0; k < 4; ++k) s += frame_.view_projection[k * 4 + r] * transform[c * 4 + k];
        clip[c * 4 + r] = s;
      }
    float planes[4][4];
    for (int c = 0; c < 4; ++c) {
      const float x = clip[c * 4 + 0], y = clip[c * 4 + 1], w = clip[c * 4 + 3];
      planes[0][c] = w + x, planes[1][c] = w - x, planes[2][c] = w + y, planes[3][c] = w - y;
    }
    auto outside_bounds = [&](const auto& box_min, const auto& box_max) {
      for (const auto& p : planes) {
        // The box's corner furthest along the plane's normal.
        const float x = p[0] >= 0 ? box_max[0] : box_min[0];
        const float y = p[1] >= 0 ? box_max[1] : box_min[1];
        const float z = p[2] >= 0 ? box_max[2] : box_min[2];
        if (p[0] * x + p[1] * y + p[2] * z + p[3] < 0) return true;
      }
      return false;
    };
    auto outside = [&](const WorldGeometry::Draw& d) { return outside_bounds(d.box_min, d.box_max); };
    int bias = -1;  // the depth bias set: -1 none yet, else the decal flag
    const auto eye = eye_in_scenery(transform);
    // Distance is reused by LOD rejection, front-to-back sorting, and light-pipeline selection.
    // Keep a stamped scratch cache so repeated queries in this command recording do not redo the
    // same AABB math, without clearing or allocating an array every frame.
    if (world_cpu_distance_cache_.size() < draws.size()) world_cpu_distance_cache_.resize(draws.size());
    if (++world_cpu_distance_stamp_ == 0u) {
      for (auto& entry : world_cpu_distance_cache_) entry.stamp = 0u;
      world_cpu_distance_stamp_ = 1u;
    }
    const uint32_t distance_stamp = world_cpu_distance_stamp_;
    auto distance2_bounds = [&](uint32_t di) {
      auto& cached = world_cpu_distance_cache_[di];
      if (cached.stamp != distance_stamp) {
        const auto& d = draws[di];
        cached.min_distance2 = 0.0f;
        cached.max_distance2 = 0.0f;
        for (int k = 0; k < 3; ++k) {
          const float e = eye[size_t(k)];
          const float q_min = std::max({d.box_min[k] - e, 0.0f, e - d.box_max[k]});
          const float q_max = std::max(std::fabs(e - d.box_min[k]), std::fabs(e - d.box_max[k]));
          cached.min_distance2 += q_min * q_min;
          cached.max_distance2 += q_max * q_max;
        }
        cached.stamp = distance_stamp;
      }
      return std::pair<float, float>{cached.min_distance2, cached.max_distance2};
    };
    // Bucket visible pass_mode==1 draws so ALL discard-free solid opaque terrain/roads/buildings
    // render FIRST (keeping Adreno Hardware LRZ active and eliminating pipeline thrashing),
    // followed by dithered LOD opaque props, followed by alpha-cutout vegetation/fences.
    for (auto& b : world_buckets_) b.clear();
    world_touched_tex_.clear();
    if (world_touched_tex_.capacity() < 256) world_touched_tex_.reserve(256);
    const bool swap_dither = (swap < 1.5f || swap > 2.5f);
    const bool use_cpu_fast_list = (!outgoing && &draws == &world_draws_);
    if (use_cpu_fast_list &&
        (!world_cpu_list_valid_ || world_cpu_list_gen_ != world_generation_ ||
         world_cpu_list_count_ != draws.size())) {
      world_cpu_cull_cells_.clear();
      world_cpu_always_opaque_indices_.clear();
      world_cpu_always_blended_indices_.clear();
      world_cpu_opaque_indices_.clear();
      world_cpu_blended_indices_.clear();
      // Spatial buckets amortize four frustum-plane tests across each group of
      // nearby draws. Cell bounds are unions of member bounds, so rejecting a
      // cell cannot hide geometry that intersects the view.
      constexpr float kWorldCpuCullCellSize = 64.0f;
      thread_local std::unordered_map<uint64_t, size_t> cell_by_key;
      cell_by_key.clear();
      cell_by_key.reserve(draws.size() / 8u + 1u);
      auto cell_key = [](int32_t x, int32_t z) {
        return (uint64_t(uint32_t(x)) << 32u) | uint64_t(uint32_t(z));
      };
      for (uint32_t di = 0; di < uint32_t(draws.size()); ++di) {
        const auto& d = draws[di];
        if (d.gpu) continue;
        const bool blended = d.blend >= 2;
        auto& all = blended ? world_cpu_blended_indices_ : world_cpu_opaque_indices_;
        all.push_back(di);
        bool finite_bounds = d.cull;
        for (int axis = 0; axis < 3 && finite_bounds; ++axis) {
          finite_bounds = std::isfinite(d.box_min[axis]) && std::isfinite(d.box_max[axis]) &&
                          d.box_min[axis] <= d.box_max[axis];
        }
        if (!finite_bounds) {
          (blended ? world_cpu_always_blended_indices_ : world_cpu_always_opaque_indices_).push_back(di);
          continue;
        }
        const float cx = (d.box_min[0] + d.box_max[0]) * 0.5f;
        const float cz = (d.box_min[2] + d.box_max[2]) * 0.5f;
        const int32_t cell_x = int32_t(std::floor(cx / kWorldCpuCullCellSize));
        const int32_t cell_z = int32_t(std::floor(cz / kWorldCpuCullCellSize));
        const uint64_t key = cell_key(cell_x, cell_z);
        auto [it, inserted] = cell_by_key.emplace(key, world_cpu_cull_cells_.size());
        if (inserted) {
          WorldCpuCullCell cell{};
          for (int axis = 0; axis < 3; ++axis) {
            cell.box_min[axis] = d.box_min[axis];
            cell.box_max[axis] = d.box_max[axis];
          }
          world_cpu_cull_cells_.push_back(std::move(cell));
        } else {
          auto& cell = world_cpu_cull_cells_[it->second];
          for (int axis = 0; axis < 3; ++axis) {
            cell.box_min[axis] = std::min(cell.box_min[axis], d.box_min[axis]);
            cell.box_max[axis] = std::max(cell.box_max[axis], d.box_max[axis]);
          }
        }
        auto& cell = world_cpu_cull_cells_[it->second];
        (blended ? cell.blended : cell.opaque).push_back(di);
      }
      world_cpu_list_gen_ = world_generation_;
      world_cpu_list_count_ = draws.size();
      world_cpu_list_valid_ = true;
    }
    auto process_draw = [&](uint32_t di) {
      const auto& d = draws[di];
      if (pass_mode == 1 && d.blend >= 2) return;
      if (pass_mode == 2 && d.blend < 2) return;
      if (!outgoing && d.gpu) return;  // drawn by the culling pass
      if (outgoing && !d.cull) return;  // the sky: the incoming one's is drawn whole
      const uint32_t draw_fl = d.flags_u32;
      float dmin2 = -1.0f;
      float dmax2 = -1.0f;
      auto ensure_dist2 = [&]() {
        if (dmin2 >= 0.0f) return;
        const auto distances = distance2_bounds(di);
        dmin2 = distances.first;
        dmax2 = distances.second;
      };
      if (d.cull) {
        if ((world_cull_ && outside(d)) || near_lod_beyond(d, eye)) {
          ++world_stats_.culled;
          return;
        }
        // CPU-cull procedural static grass (kFlagGrass without kFlagAnimFlag) past world.vert's
        // 150 m cutoff so distant grass cells never waste vertex shading or TBDR binning.
        if ((draw_fl & 262144u) != 0u && (draw_fl & 131072u) == 0u) {
          ensure_dist2();
          const float grass_end =
              (frame_.world_fade[1] > 0.0f && frame_.world_fade[3] > 0.0f)
                  ? std::min(frame_.world_fade[3], 150.0f)
                  : 150.0f;
          if (dmin2 > grass_end * grass_end) {
            ++world_stats_.culled;
            return;
          }
        }
        // CPU-cull props wholly outside their fade visibility window (avoids vertex-shading ~62% of
        // gathered props beyond edge_end and distant proxy billboards inside world_fade[2]).
        if (frame_.world_fade[1] > 0.0f && (draw_fl & (32u | 256u | 512u)) != 0u) {
          ensure_dist2();
          const float margin = d.prop_reach + 1.0f;
          if ((draw_fl & 32u) != 0u) {
            // Tree billboard: distant 3D-tree proxy (32|256) is invisible inside world_fade[2].
            if ((draw_fl & 256u) != 0u) {
              const float min_r = frame_.world_fade[2] - margin;
              if (min_r > 0.0f && dmax2 < min_r * min_r) {
                ++world_stats_.culled;
                return;
              }
            }
            const float far_end = std::max(frame_.world_fade[3] * 4.5f, 1750.0f) + margin;
            if (dmin2 > far_end * far_end) {
              ++world_stats_.culled;
              return;
            }
          } else {
            // 3D LOD02 (256) or LOD-one (512) prop: invisible beyond edge_end (world_fade[3]),
            // and LOD02 is wholly invisible inside f0 (world_fade[0]).
            const float edge_end = frame_.world_fade[3] + margin;
            if (frame_.world_fade[3] > 0.0f && dmin2 > edge_end * edge_end) {
              ++world_stats_.culled;
              return;
            }
#ifdef __ANDROID__
            // On mobile, cull only truly tiny roadside clutter (< 1.0 m beyond 110 m, < 1.5 m beyond 155 m)
            // so buildings, walls, and signs never pop prematurely.
            if (dmin2 > 110.0f * 110.0f) {
              const float ex = std::max({d.box_max[0] - d.box_min[0], d.box_max[1] - d.box_min[1],
                                         d.box_max[2] - d.box_min[2]});
              if (ex < 1.0f || (dmin2 > 155.0f * 155.0f && ex < 1.5f)) {
                ++world_stats_.culled;
                return;
              }
            }
#endif
            if ((draw_fl & 256u) != 0u) {
              const float f0_in = frame_.world_fade[0] - margin;
              if (f0_in > 0.0f && dmax2 < f0_in * f0_in) {
                ++world_stats_.culled;
                return;
              }
            }
          }
        }
      }
      const bool sky = draw_fl == 2;
      if (sky && sky_ready_ && !sky_hidden_) return;
      // Resolve and cache VkDescriptorSet per draw keyed by world_sets_gen_ (evictions) and,
      // only when textures were still pending upload, world_upload_gen_. Already-resident draws
      // do zero std::map lookups and zero mutex locks while new textures stream in.
      if (d.cached_set_gen != world_sets_gen_ ||
          (d.cached_incomplete && d.cached_upload_gen != world_upload_gen_)) {
        VkDescriptorSet resolved = d.texture != kNoWorldTexture ? world_set(d.texture) : VK_NULL_HANDLE;
        uint8_t fallback = 0;
        uint8_t incomplete = (d.texture != kNoWorldTexture && !resolved) ? 1u : 0u;
        const bool has_extra = d.texture_b != kNoWorldTexture || d.splat != kNoWorldTexture ||
                               d.light_map != kNoWorldTexture || d.normal_map != kNoWorldTexture ||
                               d.ao_map != kNoWorldTexture || d.layer_c != kNoWorldTexture ||
                               d.spec_map != kNoWorldTexture;
        if ((resolved || d.texture == kNoWorldTexture) && has_extra) {
          VkDescriptorSet layered = world_layer_set(
              {d.texture, d.texture_b, d.splat, d.light_map, d.normal_map, d.ao_map, d.layer_c, d.spec_map});
          if (layered) {
            resolved = layered;
          } else {
            incomplete = 1u;
            if (d.texture_b != kNoWorldTexture) fallback = 1;
          }
        }
        d.cached_set = resolved;
        d.cached_layer_fallback = fallback;
        d.cached_incomplete = incomplete;
        d.cached_set_gen = world_sets_gen_;
        d.cached_upload_gen = world_upload_gen_;
      }
      if (pass_mode == 1) {
        bool lod_fading = false;
        if ((draw_fl & (128u | 256u | 512u)) != 0u && frame_.world_fade[1] > 0.0f) {
          ensure_dist2();
          const float f0 = frame_.world_fade[0];
          const float f1 = f0 + frame_.world_fade[1];
          const float f2 = frame_.world_fade[2];
          // Instance pivots (in_pos + in_centre*0.1) can sit up to d.prop_reach from the vertex AABB.
          const float margin = d.prop_reach + 0.5f;
          if ((draw_fl & 128u) != 0u) {
            const float t0 = f0 - margin;
            lod_fading = (t0 <= 0.0f) || (dmax2 >= t0 * t0);
          } else if ((draw_fl & 256u) != 0u) {
            const float t1 = f1 + margin;
            const float t2 = f2 - margin;
            lod_fading = (dmin2 <= t1 * t1) || (t2 <= 0.0f) || (dmax2 >= t2 * t2);
          } else {
            const float t2 = f2 - margin;
            lod_fading = (t2 <= 0.0f) || (dmax2 >= t2 * t2);
          }
        }
        const bool needs_dither =
            swap_dither || lod_fading || ((draw_fl & (32u | 1024u | 32768u)) != 0u) || sky;
        const int b = (d.blend == 1) ? 2 : (needs_dither ? 1 : 0);
        world_buckets_[b].push_back(di);
      } else {
        world_buckets_[0].push_back(di);
      }
    };
    if (use_cpu_fast_list && (pass_mode == 1 || pass_mode == 2)) {
      const bool blended = pass_mode == 2;
      auto& always = blended ? world_cpu_always_blended_indices_ : world_cpu_always_opaque_indices_;
      auto& all = blended ? world_cpu_blended_indices_ : world_cpu_opaque_indices_;
      if (!world_cull_) {
        for (uint32_t di : all) process_draw(di);
      } else {
        for (uint32_t di : always) process_draw(di);
        for (const auto& cell : world_cpu_cull_cells_) {
          const auto& indices = blended ? cell.blended : cell.opaque;
          if (indices.empty()) continue;
          if (outside_bounds(cell.box_min, cell.box_max)) {
            world_stats_.culled += indices.size();
            continue;
          }
          for (uint32_t di : indices) process_draw(di);
        }
      }
    } else {
      for (uint32_t di = 0; di < uint32_t(draws.size()); ++di) process_draw(di);
    }
    const int num_buckets = (pass_mode == 1) ? 3 : 1;
    auto aabb_dist2 = [&](uint32_t di) -> float { return distance2_bounds(di).first; };
    // Sort opaque buckets front-to-back in fast squared-distance bands (zero sqrt) so hardware
    // LRZ / early-Z rejects occluded hills, buildings, MIDDIST, and UberLOD while preserving
    // descriptor batching and grouping VRS state in bucket 2 (at most 1 VRS switch per pass).
    if (pass_mode == 1) {
      auto coarse_band_d2 = [](float d2) -> uint32_t {
        if (d2 < 64.0f) return 0u;
        if (d2 < 256.0f) return 1u;
        if (d2 < 576.0f) return 2u;
        if (d2 < 1225.0f) return 3u;
        if (d2 < 2500.0f) return 4u;
        if (d2 < 5625.0f) return 5u;
        if (d2 < 12100.0f) return 6u;
        if (d2 < 25600.0f) return 7u;
        if (d2 < 62500.0f) return 8u;
        if (d2 < 160000.0f) return 9u;
        return 10u;
      };
      for (int bi = 0; bi < num_buckets; ++bi) {
        auto& bk = world_buckets_[bi];
        if (bk.size() > 1) {
          world_bucket_sort_.clear();
          world_bucket_sort_.reserve(bk.size());
          if (bi == 0) {
            // Solid opaque: keep near terrain/roads (ring 0) ahead of MIDDIST (ring 1) and
            // UberLOD (ring 2), sorted front-to-back for Adreno LRZ early-Z.
            for (uint32_t di : bk) {
              const auto& d = draws[di];
              const uint32_t ring = uint32_t(std::max(0.0f, d.push.params[2]) + 0.5f);
              const uint32_t band = coarse_band_d2(aabb_dist2(di));
              world_bucket_sort_.push_back({(ring << 16) | band, di});
            }
          } else if (bi == 2) {
            // Group 3D cutouts ahead of tree billboards so world_coverage_ and world_billboard_
            // switch at most once per pass. On Android, cutouts disable LRZ writes anyway so
            // group strictly by VRS band (<=52 m, 52..115 m, >115 m; billboards <=220 m, >220 m)
            // to maximize descriptor-set batching and texture cache locality across ~180 draws.
            for (uint32_t di : bk) {
              const auto& d = draws[di];
              const uint32_t is_bb = ((d.flags_u32 & 32u) != 0u) ? 1u : 0u;
              const float d2 = aabb_dist2(di);
#if defined(__ANDROID__)
              const uint32_t band = is_bb ? (d2 > 220.0f * 220.0f ? 1u : 0u)
                                          : (d2 > 115.0f * 115.0f ? 2u : (d2 > 52.0f * 52.0f ? 1u : 0u));
#else
              const uint32_t band = coarse_band_d2(d2);
#endif
              world_bucket_sort_.push_back({(is_bb << 16) | band, di});
            }
          } else {
            for (uint32_t di : bk) world_bucket_sort_.push_back({coarse_band_d2(aabb_dist2(di)), di});
          }
          std::sort(world_bucket_sort_.begin(), world_bucket_sort_.end(),
                    [&](const std::pair<uint32_t, uint32_t>& a, const std::pair<uint32_t, uint32_t>& b) {
                      if (a.first != b.first) return a.first < b.first;
                      const auto& da = draws[a.second];
                      const auto& db = draws[b.second];
                      if (da.cached_set != db.cached_set) return da.cached_set < db.cached_set;
                      if (da.decal != db.decal) return da.decal < db.decal;
                      return a.second < b.second;
                    });
          for (size_t i = 0; i < world_bucket_sort_.size(); ++i) bk[i] = world_bucket_sort_[i].second;
        }
      }
    } else if (pass_mode == 2) {
      // Deterministic layering for blended world draws: broad road shoulders/ground blends first,
      // then narrower decal markings/lines, then water and additive waterfall/glow effects on top.
      auto& bk = world_buckets_[0];
      if (bk.size() > 1) {
        auto alpha_order = [](const WorldGeometry::Draw& d) -> int {
          const uint32_t fl = d.flags_u32;
          if ((fl & 32768u) != 0u) return 3;    // kFlagWater: lakes/rivers
          if (d.blend == 3) return 4;           // additive waterfall foam / glow cards
          if ((fl & 16u) != 0u) return 2;       // kFlagVertexFade: H_VBLND_DECAL road markings on top
          if ((fl & 1048576u) != 0u) return 1;  // kFlagRoad: H_ROAD_*_BLEND_* shoulder strips underneath markings
          return 0;
        };
        std::sort(bk.begin(), bk.end(), [&](uint32_t a, uint32_t b) {
          const int oa = alpha_order(draws[a]);
          const int ob = alpha_order(draws[b]);
          if (oa != ob) return oa < ob;
          if (draws[a].cached_set != draws[b].cached_set) return draws[a].cached_set < draws[b].cached_set;
          return a < b;
        });
      }
    }
    const bool touch_lru = (world_frame_ & 7ull) == 0ull;
    const bool world_has_hl = (vol_beam_count_ > 0u && vol_night_factor_ > 0.015f);
    const bool world_has_dyn = (frame_.dyn_light_meta[0] >= 0.5f);
    const bool world_in_hub = (frame_.ground_color[3] < -0.5f);
    float world_max_dyn_r2 = 0.0f;
    if (world_has_dyn) {
      const int dcnt = std::clamp(int(frame_.dyn_light_meta[0] + 0.5f), 0, 6);
      for (int i = 0; i < dcnt; ++i) {
        const float dx = frame_.dyn_light_pos[i][0] - frame_.eye[0];
        const float dy = frame_.dyn_light_pos[i][1] - frame_.eye[1];
        const float dz = frame_.dyn_light_pos[i][2] - frame_.eye[2];
        const float r_lim = std::sqrt(dx * dx + dy * dy + dz * dz) + frame_.dyn_light_pos[i][3] + 2.0f;
        world_max_dyn_r2 = std::max(world_max_dyn_r2, r_lim * r_lim);
      }
    }
    const bool world_frame_day_only = !world_has_hl && !world_has_dyn && !world_in_hub;
    int vrs_state = -1;  // -1 unknown, 0 = 1x1 reset, 1 = 2x2 applied, 2 = 2x1 applied
    for (int bi = 0; bi < num_buckets; ++bi) {
      for (uint32_t di : world_buckets_[bi]) {
        const auto& d = draws[di];
        const uint32_t draw_fl = d.flags_u32;
        ++world_stats_.drawn;
        world_stats_.indices += d.index_count;
        const bool sky = draw_fl == 2;
        if (group < 0 && !sky) {
          if (!sky_ready_) r_.mark(cmd, "sky");
          group = d.blend;
        }
        if (group >= 0 && group < 99 && d.blend != group) {
          r_.mark(cmd, kGroup[std::min(group, 2)]);
          group = d.blend;
        }
        // Additive (3) shares the blended pipeline: its fragments carry alpha 0.
        const bool needs_dither = (pass_mode == 1)
                                      ? (bi == 1)
                                      : (swap_dither || ((draw_fl & (128u | 256u | 512u | 32u | 1024u | 32768u)) != 0u) ||
                                         sky);
        // Even at dusk/midnight or while braking, draws beyond headlight reach (42 m cutouts /
        // 75 m low-beam / 125 m high-beam opaque) and outside active point-light radii can use
        // the leaner *_day_ pipeline. Keep headlight gating strictly aligned with the GPU UBO
        // (world_has_hl) so dynamic point lights (brake/reverse/exhaust backfire) never flip a
        // hidden headlight beam on and off.
        bool world_day_only = world_frame_day_only;
        if (!world_day_only && !world_in_hub) {
          const float d2_eye = aabb_dist2(di);
          const float hl_lim = (d.blend == 1)
                                   ? 42.0f
                                   : ((lamp_vectors_.dynamic_lights_2[1] > 0.5f) ? 125.0f : 75.0f);
          const float hl_lim2 = hl_lim * hl_lim;
          world_day_only = (!world_has_hl || d2_eye > hl_lim2) && (!world_has_dyn || d2_eye > world_max_dyn_r2);
        }
        const VkPipeline op_dither_pipe =
            (world_day_only && world_opaque_dither_day_) ? world_opaque_dither_day_ : world_opaque_dither_;
        const VkPipeline op_solid_pipe =
            (r_.z_prepass() && world_opaque_after_z_)
                ? world_opaque_after_z_
                : ((world_day_only && world_opaque_day_) ? world_opaque_day_ : world_opaque_);
        const VkPipeline op_pipe = (needs_dither && op_dither_pipe) ? op_dither_pipe : op_solid_pipe;
        const VkPipeline cov_pipe =
            ((draw_fl & 32u) != 0u && world_billboard_)
                ? world_billboard_
                : ((world_day_only && world_coverage_day_) ? world_coverage_day_ : world_coverage_);
        const VkPipeline alpha_pipe =
            (world_day_only && world_alpha_day_) ? world_alpha_day_ : world_alpha_;
        const VkPipeline pipeline =
            d.blend >= 2 ? (((draw_fl & 32768u) != 0u && world_water_) ? world_water_ : alpha_pipe)
                         : d.blend == 1 ? cov_pipe
                                        : op_pipe;
        if (pipeline != bound) {
          vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, bound = pipeline);
          bias = -1;
          vrs_state = -1;
        }
        // Apply 2x2 VRS on solid opaque world, water, non-decal road shoulder blends, and
        // distant dithered opaque props. Keep close/mid alpha-to-coverage cutouts & tree
        // billboards at full 1x1 shading rate; only distant cutouts (> 65 m, sub-pixel leaves)
        // step to horizontal 2x1 VRS (never 2x2 blocks).
        int want_vrs = 0;
        if (d.blend == 0 && !needs_dither) {
          want_vrs = 1;
        } else if (pipeline == world_water_ && !swap_dither) {
          want_vrs = 1;
        } else if ((pipeline == world_alpha_ || pipeline == world_alpha_day_) && !swap_dither) {
          const bool crisp_decal = (d.decal != 0) || ((draw_fl & (16u | 1024u)) != 0u);
          want_vrs = crisp_decal ? 0 : 1;
        }
#ifdef __ANDROID__
        else if (!swap_dither && d.blend == 0 && needs_dither) {
          const float dist2 = aabb_dist2(di);
          want_vrs = (dist2 > 26.0f * 26.0f) ? 1 : 2;  // dithered opaque LOD props: 2x2 > 26 m, 2x1 closer
        } else if (!swap_dither && d.blend == 1) {
          const float dist2 = aabb_dist2(di);
          if ((draw_fl & 32u) != 0u) {
            // Distant hillside tree billboards (>220 m): horizontal 2x1 VRS (sub-pixel cards).
            want_vrs = (dist2 > 220.0f * 220.0f) ? 2 : 0;
          } else {
            // Keep close/mid foliage cutouts razor-sharp (1x1 <= 52 m); step distant cutouts
            // to horizontal 2x1 (> 52 m) and far sub-pixel canopies (> 115 m) to 2x2 VRS.
            want_vrs = (dist2 > 115.0f * 115.0f) ? 1 : ((dist2 > 52.0f * 52.0f) ? 2 : 0);
          }
        }
#endif
        if (want_vrs != vrs_state) {
          vrs_state = want_vrs;
          if (want_vrs == 1) r_.apply_vrs(cmd);
          else if (want_vrs == 2) r_.apply_vrs_2x1(cmd);
          else r_.reset_vrs(cmd);
        }
        // Decals and road paint: pulled towards the eye by a few float ulps
        // and the slope (ours; the sign follows the depth direction).
        if (int(d.decal) != bias) {
          bias = d.decal;
          const float sign = r_.reverse_z() ? 1.0f : -1.0f;
          vkCmdSetDepthBias(cmd, d.decal ? sign * kDecalBiasConstant : 0.0f, 0.0f, d.decal ? sign * kDecalBiasSlope : 0.0f);
        }
        VkDescriptorSet set = d.cached_set;
        ShowroomPush push = d.push;
        if (set) {
          if (touch_lru) {
            if (d.texture != kNoWorldTexture) world_touched_tex_.push_back(d.texture);
            if (!d.cached_layer_fallback) {
              if (d.texture_b != kNoWorldTexture) world_touched_tex_.push_back(d.texture_b);
              if (d.splat != kNoWorldTexture) world_touched_tex_.push_back(d.splat);
              if (d.light_map != kNoWorldTexture) world_touched_tex_.push_back(d.light_map);
              if (d.normal_map != kNoWorldTexture) world_touched_tex_.push_back(d.normal_map);
              if (d.ao_map != kNoWorldTexture) world_touched_tex_.push_back(d.ao_map);
              if (d.layer_c != kNoWorldTexture) world_touched_tex_.push_back(d.layer_c);
              if (d.spec_map != kNoWorldTexture) world_touched_tex_.push_back(d.spec_map);
            }
          }
          if (d.cached_layer_fallback) {
            // A blend/extra layer did not upload: keep slot 0 and surface flags, drop extra-map flags.
            constexpr uint32_t kExtraTexMask = 4u | 8u | 16384u | 2048u | 4096u | 8192u | 524288u | 2097152u | 4194304u |
                                               8388608u;
            const uint32_t fl = uint32_t(std::lround(push.params[1])) & ~kExtraTexMask;
            push.params[1] = float(fl);
            ++world_stats_.layer_fallback;
          }
        }
        if (!set) {
          if (d.texture != kNoWorldTexture) {
            ++world_stats_.white;
            // Never draw an untextured billboard, foliage cutout, or alpha decal with
            // world_white_set_ (alpha=1 would render as a solid opaque rectangular card).
            if (d.blend >= 1 || (draw_fl & 32u) != 0u) continue;
          }
          set = world_white_set_;
          const uint32_t fl = uint32_t(std::lround(push.params[1]));
          if ((fl & 1u) != 0u) {
            // Texture missing or evicted: clear textured flags and replace UV tiling in push.tint
            // with a neutral road/terrain linear albedo instead of pure white (1, 1, 1).
            constexpr uint32_t kAnyTexMask = 1u | 4u | 8u | 16384u | 2048u | 4096u | 8192u | 524288u | 2097152u |
                                             4194304u | 8388608u;
            push.params[1] = float(fl & ~kAnyTexMask);
            if ((fl & 1048576u) != 0u) {
              push.tint[0] = 0.055f;
              push.tint[1] = 0.054f;
              push.tint[2] = 0.052f;
            } else {
              push.tint[0] = 0.13f;
              push.tint[1] = 0.11f;
              push.tint[2] = 0.085f;
            }
            push.tint[3] = 1.0f;
          }
        }
        if (set != bound_set)
          vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, world_pipeline_layout_, 1, 1, &(bound_set = set),
                                  0, nullptr);
        // Cut-outs without MSAA: world.frag's alpha test (flag 64).
        if (d.blend == 1 && r_.samples_ == VK_SAMPLE_COUNT_1_BIT)
          push.params[1] = float(uint32_t(std::lround(push.params[1])) | 64u);
        world_draw_model(d, transform, push.model);
        std::memcpy(push.uv0, world_sun_, sizeof push.uv0);
        push.uv0[3] = swap;  // world.frag's swap dither
        std::memcpy(push.uv1, world_up_, sizeof push.uv1);
        vkCmdPushConstants(cmd, world_pipeline_layout_, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0,
                           sizeof(ShowroomPush), &push);
        vkCmdDrawIndexed(cmd, d.index_count, 1, d.first_index, d.vertex_offset, 0);
      }
    }
    if (vrs_state != 0) r_.reset_vrs(cmd);
    if (!world_touched_tex_.empty()) {
      std::lock_guard<std::mutex> lock(world_textures_mutex_);
      for (uint32_t rec : world_touched_tex_) world_lru_.touch(rec, world_frame_);
    }
    if (group >= 0 && group < 99) r_.mark(cmd, kGroup[std::min(group, 2)]);
  }
}


}  // namespace carview
