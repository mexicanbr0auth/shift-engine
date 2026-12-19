#include "showroom_internal.h"

#include "fh1data/worker_pool.h"
#include "world_gpu_logic.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <unordered_map>
#include <unordered_set>

namespace carview {

namespace {

int8_t snorm8(float v) { return int8_t(std::lround(std::clamp(v, -1.0f, 1.0f) * 127.0f)); }

// Returns true if the top mip of `tex` contains any transparent texels (alpha < 0.5).
// Used to reject non-cutout textures (e.g. opaque tree bark / rock textures) that
// would otherwise render as solid opaque rectangular billboard cards.
bool texture_has_cutout_alpha(const bake::Texture& tex) {
  if (tex.levels.empty()) return false;
  const auto& lvl = tex.levels[0];
  const uint8_t* p = lvl.data.data();
  const size_t n = lvl.data.size();
  switch (tex.format) {
    case bake::TextureFormat::kRgba8:
      for (size_t i = 3; i < n; i += 4)
        if (p[i] < 128u) return true;
      return false;
    case bake::TextureFormat::kBc1: {
      // 8 bytes per 4x4 block: u16 c0, u16 c1, u32 indices.
      // 1-bit alpha exists iff c0 <= c1 and at least one 2-bit index == 3.
      for (size_t i = 0; i + 8 <= n; i += 8) {
        const uint16_t c0 = uint16_t(p[i]) | (uint16_t(p[i + 1]) << 8);
        const uint16_t c1 = uint16_t(p[i + 2]) | (uint16_t(p[i + 3]) << 8);
        if (c0 > c1) continue;
        uint32_t idx = uint32_t(p[i + 4]) | (uint32_t(p[i + 5]) << 8) |
                       (uint32_t(p[i + 6]) << 16) | (uint32_t(p[i + 7]) << 24);
        for (int k = 0; k < 16; ++k, idx >>= 2)
          if ((idx & 3u) == 3u) return true;
      }
      return false;
    }
    case bake::TextureFormat::kBc2: {
      // 16 bytes per 4x4 block: first 8 bytes are 16x 4-bit alpha values.
      for (size_t i = 0; i + 16 <= n; i += 16) {
        for (size_t b = 0; b < 8; ++b) {
          if ((p[i + b] & 0x0Fu) < 8u || (p[i + b] >> 4) < 8u) return true;
        }
      }
      return false;
    }
    case bake::TextureFormat::kBc3: {
      // 16 bytes per 4x4 block: first 8 bytes are alpha (a0, a1, 48-bit 3-bit indices).
      for (size_t i = 0; i + 16 <= n; i += 16) {
        const uint8_t a0 = p[i];
        const uint8_t a1 = p[i + 1];
        if (a0 < 128u || a1 < 128u) return true;
        if (a0 <= a1) {
          // 6-interpolated mode: index 6 = 0 (transparent), index 7 = 255.
          uint64_t bits = 0;
          for (int b = 0; b < 6; ++b) bits |= uint64_t(p[i + 2 + b]) << (8 * b);
          for (int k = 0; k < 16; ++k, bits >>= 3)
            if ((bits & 7u) == 6u) return true;
        }
      }
      return false;
    }
    case bake::TextureFormat::kBc4:
    case bake::TextureFormat::kBc5:
    case bake::TextureFormat::kR8:
    case bake::TextureFormat::kRg8:
      return false;
  }
  return false;
}

// The textured world: one vertex per corner, one draw per material, the
// the sky dome first, then opaque materials, then the cut-outs, then the
// blended ones.
WorldGeometry build_textured_world(const WorldTriangles& world,
                                   std::unordered_map<uint32_t, bool>* cutout_cache = nullptr,
                                   std::mutex* cutout_cache_mutex = nullptr) {
  WorldGeometry out;
  out.textured = true;
  out.textures = world.textures;
  {
    // The sky (ours): a unit sphere of directions in the game frame, which
    // world.vert centres on the eye at the far plane and world.frag shades
    // by height.
    WorldGeometry::Draw d;
    d.first_index = 0;
    constexpr int kRings = 12, kSegments = 24;
    constexpr float kPi = 3.14159265358979f;
    auto dir = [&](int ring, int seg) {
      const float a = kPi * float(ring) / kRings - kPi / 2, b = 2 * kPi * float(seg) / kSegments;
      return std::array<float, 3>{std::cos(a) * std::cos(b), std::sin(a), std::cos(a) * std::sin(b)};
    };
    auto vertex = [&](const std::array<float, 3>& p) {
      WorldVertex v{};
      for (int i = 0; i < 3; ++i) v.position[i] = p[size_t(i)];
      out.indices.push_back(uint32_t(out.textured_vertices.size()));
      out.textured_vertices.push_back(v);
    };
    for (int r = 0; r < kRings; ++r)
      for (int s = 0; s < kSegments; ++s) {
        const auto a = dir(r, s), b = dir(r + 1, s), c = dir(r + 1, s + 1), e = dir(r, s + 1);
        vertex(a), vertex(b), vertex(c), vertex(a), vertex(c), vertex(e);
      }
    d.index_count = uint32_t(out.indices.size());
    d.texture = kNoWorldTexture;
    d.blend = 0;
    d.push.params[0] = 0;
    d.push.params[1] = 2;  // world.frag's kFlagSky
    d.flags_u32 = 2u;
    out.draws.push_back(d);
  }
  const size_t n = world.material.size();
  std::vector<std::vector<uint32_t>> by_material(world.materials.size());
  for (uint32_t t = 0; t < n; ++t)
    if (world.material[t] < by_material.size()) by_material[world.material[t]].push_back(t);
  std::vector<uint32_t> order(world.materials.size());
  for (uint32_t i = 0; i < order.size(); ++i) order[i] = i;
  std::stable_sort(order.begin(), order.end(),
                   [&](uint32_t a, uint32_t b) { return world.materials[a].blend < world.materials[b].blend; });
  out.textured_vertices.reserve(n * 3);
  out.indices.reserve(n * 3);
  // Each material's triangles split by ground cell (by the triangle's
  // first corner), so a draw has a box the view can cull: near scenery in
  // near_cell squares, the far ring in far_cell ones (ours, a balance of
  // draws against culled area: 128 / 768 m cut 4,100 draws but recorded
  // 1,400, which cost the UHD 620 more than the triangles saved;
  // SHIFT_WORLD_CELL="near far" overrides).
#ifdef __ANDROID__
  float near_cell = 384, far_cell = 2048;
#else
  float near_cell = 256, far_cell = 1536;
#endif
  if (const char* e = std::getenv("SHIFT_WORLD_CELL")) std::sscanf(e, "%f %f", &near_cell, &far_cell);
  near_cell = std::max(near_cell, 1.0f), far_cell = std::max(far_cell, 1.0f);
  // Within a draw, corners with the same attributes share one vertex, so
  // the post-transform cache can reuse it (SHIFT_WORLD_SHARE=0: one per
  // corner, for comparison). Flat generation-tagged open-addressed hash table
  // eliminates >1M heap node allocations per gather.
  struct VertexKey {
    WorldVertex v;
    bool operator==(const VertexKey& o) const { return std::memcmp(&v, &o.v, sizeof v) == 0; }
  };
  static auto hash_vertex = [](const WorldVertex& v) -> uint64_t {
    const auto* p = reinterpret_cast<const uint8_t*>(&v);
    uint64_t h = 0x9e3779b97f4a7c15ull;
    size_t i = 0;
    for (; i + 8 <= sizeof(WorldVertex); i += 8) {
      uint64_t x = 0;
      std::memcpy(&x, p + i, 8);
      x ^= x >> 30;
      x *= 0xbf58476d1ce4e5b9ull;
      x ^= x >> 27;
      x *= 0x94d049bb133111ebull;
      h ^= x + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2);
    }
    if (i < sizeof(WorldVertex)) {
      uint64_t tail = 0;
      std::memcpy(&tail, p + i, sizeof(WorldVertex) - i);
      tail ^= tail >> 30;
      tail *= 0xbf58476d1ce4e5b9ull;
      h ^= tail + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2);
    }
    return h;
  };
  struct FlatVertexMap {
    struct Entry {
      WorldVertex key{};
      uint32_t value = 0;
      uint32_t gen = 0;
    };
    std::vector<Entry> table;
    uint32_t cur_gen = 1;
    size_t count = 0;

    void reset(size_t expected_verts) {
      size_t cap = 64;
      const size_t need = std::max<size_t>(32, expected_verts * 2);
      while (cap < need) cap <<= 1;
      if (table.size() < cap) {
        table.assign(cap, Entry{});
        cur_gen = 1;
      } else {
        if (++cur_gen == 0u) {
          for (auto& e : table) e.gen = 0;
          cur_gen = 1;
        }
      }
      count = 0;
    }

    void grow() {
      std::vector<Entry> old = std::move(table);
      const uint32_t old_gen = cur_gen;
      table.assign(std::max<size_t>(64, old.size() * 2), Entry{});
      cur_gen = 1;
      const size_t mask = table.size() - 1;
      for (const auto& e : old) {
        if (e.gen != old_gen) continue;
        size_t slot = size_t(hash_vertex(e.key)) & mask;
        while (table[slot].gen == cur_gen) slot = (slot + 1) & mask;
        table[slot] = {e.key, e.value, cur_gen};
      }
    }

    std::pair<uint32_t, bool> insert_or_get(const WorldVertex& v, uint32_t next_idx) {
      if ((count + 1) * 10 >= table.size() * 7) grow();
      const size_t mask = table.size() - 1;
      size_t slot = size_t(hash_vertex(v)) & mask;
      for (;;) {
        Entry& e = table[slot];
        if (e.gen != cur_gen) {
          e.key = v;
          e.value = next_idx;
          e.gen = cur_gen;
          ++count;
          return {next_idx, true};
        }
        if (std::memcmp(&e.key, &v, sizeof(WorldVertex)) == 0) {
          return {e.value, false};
        }
        slot = (slot + 1) & mask;
      }
    }
  };
  FlatVertexMap shared;
  const char* share_env = std::getenv("SHIFT_WORLD_SHARE");
  const bool share = !(share_env && *share_env == '0');
  // Cache cutout-alpha status per texture record on the owning Showroom (or per-call
  // local cache when invoked standalone) so distant-tree billboards whose model_textures[0]
  // is an opaque bark/rock texture (0% transparent texels) are never emitted as solid cards
  // and record IDs from different worlds (e.g. Colorado vs ColoradoDirt) never collide.
  std::unordered_map<uint32_t, bool> local_cutout_cache;
  std::unordered_map<uint32_t, bool>& cache_ref = cutout_cache ? *cutout_cache : local_cutout_cache;
  {
    std::unique_lock<std::mutex> lock;
    if (cutout_cache_mutex) lock = std::unique_lock<std::mutex>(*cutout_cache_mutex);
    for (const auto& wt : world.textures) {
      if (!wt) continue;
      cache_ref[wt->record] =
          (wt->cutout_alpha >= 0) ? (wt->cutout_alpha != 0) : texture_has_cutout_alpha(wt->texture);
    }
  }
  auto billboard_has_cutout = [&](uint32_t record) -> bool {
    if (record == kNoWorldTexture) return false;
    std::unique_lock<std::mutex> lock;
    if (cutout_cache_mutex) lock = std::unique_lock<std::mutex>(*cutout_cache_mutex);
    const auto it = cache_ref.find(record);
    return it == cache_ref.end() ? true : it->second;
  };
  float max_prop_reach = Showroom::kPropReach;
  std::vector<std::pair<int64_t, uint32_t>> cells;  // (cell, triangle), sorted by cell
  for (uint32_t m : order) {
    if (by_material[m].empty()) continue;
    const auto& mat = world.materials[m];
    const bool billboard = mat.layers == 4;
    if (billboard && !billboard_has_cutout(mat.texture)) continue;
    const bool fade_class = mat.fade != 0;
    // A prop's LOD00 copies (fade class 1) in small cells, so the ones past
    // the LOD band are left out whole on the CPU (near_lod_beyond).
    // Keep LOD prop cells at 64 m (so non-transition LOD00/LOD02 cells stay on Early-Z
    // world_opaque_ instead of spilling to Late-Z dither) and tree billboards at 96 m for
    // tight frustum culling and front-to-back sorting.
#if defined(__ANDROID__) || defined(__EMSCRIPTEN__)
    constexpr float kFadePropCell = 96.0f;
    constexpr float kFadeOneCell = 192.0f;
    constexpr float kFadeCutoutCell = 96.0f;
    constexpr float kStaticCutoutCell = 160.0f;
    constexpr float kBillboardCellNear = 128.0f;
    constexpr float kBillboardCellFar = 384.0f;
    const bool is_cutout = !mat.far && !billboard && mat.blend == 1;
    const float cell = mat.far
                           ? far_cell
                           : (billboard
                                  ? kBillboardCellNear
                                  : (is_cutout ? (mat.fade != 0 ? kFadeCutoutCell : kStaticCutoutCell)
                                               : (mat.fade == 3 ? kFadeOneCell
                                                                : (mat.fade != 0 ? kFadePropCell : near_cell))));
#else
    constexpr float kFadePropCell = 64.0f;
    constexpr float kStaticCutoutCell = 128.0f;
    constexpr float kBillboardCellNear = 96.0f;
    constexpr float kBillboardCellFar = 96.0f;
    const bool static_cutout = !mat.far && !billboard && mat.blend == 1;
    const float cell = mat.far
                           ? far_cell
                           : (billboard ? kBillboardCellNear
                                        : (mat.fade != 0 ? kFadePropCell
                                                         : (static_cutout ? kStaticCutoutCell : near_cell)));
#endif
    cells.clear();
    for (uint32_t t : by_material[m]) {
      const auto& p = world.positions[size_t(t) * 3];
      // Bucket in world-absolute coordinates so regathers never shift cell boundaries and
      // invalidate static mountain/building d.key hashes across 120 m streaming steps.
      // On Android, coalesce distant (>180 m) tree billboards into 256 m cells (4x fewer
      // billboard draws while keeping 96 m near cells tightly frustum-culled).
      float tri_cell = cell;
      int64_t tier_bit = 0;
      if (billboard && kBillboardCellFar > kBillboardCellNear) {
        const float d2_orig = p[0] * p[0] + p[2] * p[2];
        if (d2_orig > 180.0f * 180.0f) {
          tri_cell = kBillboardCellFar;
          tier_bit = int64_t(1) << 42;
        }
      }
      const int64_t cx = int64_t(std::floor((double(p[0]) + world.origin_x) / double(tri_cell)));
      const int64_t cz = int64_t(std::floor((double(p[2]) + world.origin_z) / double(tri_cell)));
      cells.emplace_back(tier_bit | ((cx + (int64_t(1) << 20)) << 21) | (cz + (int64_t(1) << 20)), t);
    }
    std::stable_sort(cells.begin(), cells.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    // The flat colour of an untextured material: its triangles' surface class.
    std::array<float, 3> tint{0.3f, 0.3f, 0.3f};
    const uint8_t g = world.group[by_material[m][0]];
    if (g < world.colours.size()) tint = world.colours[g];
    for (size_t first = 0; first < cells.size();) {
    size_t last = first;
    while (last < cells.size() && cells[last].first == cells[first].first) ++last;
    WorldGeometry::Draw d;
    d.first_index = uint32_t(out.indices.size());
    d.cull = true;
    for (int i = 0; i < 3; ++i) d.box_min[i] = 1e30f, d.box_max[i] = -1e30f;
    float reach = 0;
    float draw_prop_reach = 0;
    shared.reset((last - first) * 3);
    // LED displays (anim_flag 2 countdown, 3 flipbook) are unlit and their
    // normals point into the gantry, so turning their faces toward the normals
    // (or keeping the file's order) left the FR16 panels back-facing and
    // culled; with their corners reversed they face the grid and light (Q74).
    const bool normalize_ccw =
        (mat.blend == 0 && !mat.is_water && mat.anim_flag == 0 && !mat.is_grass && !billboard);
    const bool led_panel = mat.blend == 0 && (mat.anim_flag == 2 || mat.anim_flag == 3);
    std::vector<gpuworld::PropSpan> raw_prop_spans;
    int64_t cur_prop_qk = 0;
    bool have_cur_prop = false;
    const bool track_prop_spans = (!billboard && !mat.is_water && mat.blend != 3);
    for (size_t j = first; j < last; ++j) {
      const uint32_t t = cells[j].second;
      const uint32_t tri_rel_idx = uint32_t(out.indices.size()) - d.first_index;
      const bool is_prop_tri =
          track_prop_spans && t < world.group.size() && world.group[t] == uint8_t(world::Surface::kProp) &&
          t < world.instance.size();
      if (is_prop_tri) {
        const float gx = float(double(world.instance[t][0]) + world.origin_x);
        const float gy = world.instance[t][1];
        const float gz = float(double(world.instance[t][2]) + world.origin_z);
        const int64_t qk = (int64_t(std::llround(double(gx) * 100.0)) * 73856093ll) ^
                           (int64_t(std::llround(double(gy) * 100.0)) * 19349663ll) ^
                           (int64_t(std::llround(double(gz) * 100.0)) * 83492791ll);
        if (!have_cur_prop || qk != cur_prop_qk ||
            raw_prop_spans.back().rel_index_offset + raw_prop_spans.back().index_count != tri_rel_idx) {
          gpuworld::PropSpan sp{};
          sp.gx = gx;
          sp.gy = gy;
          sp.gz = gz;
          sp.bmin[0] = sp.bmin[1] = sp.bmin[2] = 1e30f;
          sp.bmax[0] = sp.bmax[1] = sp.bmax[2] = -1e30f;
          sp.rel_index_offset = tri_rel_idx;
          sp.index_count = 0;
          raw_prop_spans.push_back(std::move(sp));
          cur_prop_qk = qk;
          have_cur_prop = true;
        }
        raw_prop_spans.back().index_count += 3;
      } else {
        have_cur_prop = false;
      }
      int corners[3] = {0, 1, 2};
      if (led_panel) {
        corners[1] = 2;
        corners[2] = 1;
      } else if (normalize_ccw) {
        const size_t c0 = size_t(t) * 3;
        const auto& p0 = world.positions[c0];
        const auto& p1 = world.positions[c0 + 1];
        const auto& p2 = world.positions[c0 + 2];
        const float e1[3] = {p1[0] - p0[0], p1[1] - p0[1], p1[2] - p0[2]};
        const float e2[3] = {p2[0] - p0[0], p2[1] - p0[1], p2[2] - p0[2]};
        const float g_x = e1[1] * e2[2] - e1[2] * e2[1];
        const float g_y = e1[2] * e2[0] - e1[0] * e2[2];
        const float g_z = e1[0] * e2[1] - e1[1] * e2[0];
        const float nx = world.normals[c0][0] + world.normals[c0 + 1][0] + world.normals[c0 + 2][0];
        const float ny = world.normals[c0][1] + world.normals[c0 + 1][1] + world.normals[c0 + 2][1];
        const float nz = world.normals[c0][2] + world.normals[c0 + 1][2] + world.normals[c0 + 2][2];
        // Preserve authored winding when vertex normals cancel out across a sharp
        // overhang, while orienting normal-less terrain/far hill faces upward so
        // backface culling never punches transparent holes out of hillsides.
        const bool have_n = (nx * nx + ny * ny + nz * nz) > 1e-4f;
        const bool flip_for_n = have_n && (g_x * nx + g_y * ny + g_z * nz) < 0.0f;
        const bool is_ground_tri = mat.far != 0 || g == uint8_t(world::Surface::kTerrain) ||
                                   g == uint8_t(world::Surface::kRoad);
        const bool flip_ground_no_n = !have_n && is_ground_tri && g_y < -1e-4f;
        if (flip_for_n || flip_ground_no_n) {
          corners[1] = 2;
          corners[2] = 1;
        }
      }
      // Precompute exact geometric face normal on CPU for zero-normal meshes (stride-16 foliage,
      // bushes, flags) so world.frag never needs per-pixel dFdx/dFdy(v_position) derivatives.
      float flat_n[3] = {0.0f, 0.0f, 0.0f};
      bool need_flat_n = false;
      if (!billboard) {
        const size_t c0 = size_t(t) * 3;
        auto nlen2 = [&](size_t idx) {
          const auto& nn = world.normals[idx];
          return nn[0] * nn[0] + nn[1] * nn[1] + nn[2] * nn[2];
        };
        if (nlen2(c0) <= 1e-4f || nlen2(c0 + 1) <= 1e-4f || nlen2(c0 + 2) <= 1e-4f) {
          const auto& p0 = world.positions[c0 + size_t(corners[0])];
          const auto& p1 = world.positions[c0 + size_t(corners[1])];
          const auto& p2 = world.positions[c0 + size_t(corners[2])];
          const float e1[3] = {p1[0] - p0[0], p1[1] - p0[1], p1[2] - p0[2]};
          const float e2[3] = {p2[0] - p0[0], p2[1] - p0[1], p2[2] - p0[2]};
          const float gx = e1[1] * e2[2] - e1[2] * e2[1];
          const float gy = e1[2] * e2[0] - e1[0] * e2[2];
          const float gz = e1[0] * e2[1] - e1[1] * e2[0];
          const float gl = std::sqrt(gx * gx + gy * gy + gz * gz);
          if (gl > 1e-6f) {
            flat_n[0] = gx / gl;
            flat_n[1] = gy / gl;
            flat_n[2] = gz / gl;
            need_flat_n = true;
          }
        }
      }
      for (int k : corners) {
        const size_t c = size_t(t) * 3 + size_t(k);
        VertexKey key{};
        WorldVertex& v = key.v;
        for (int i = 0; i < 3; ++i) v.position[i] = world.positions[c][size_t(i)];
        const auto& wn_src = world.normals[c];
        const bool corner_zero_n =
            need_flat_n && (wn_src[0] * wn_src[0] + wn_src[1] * wn_src[1] + wn_src[2] * wn_src[2]) <= 1e-4f;
        for (int i = 0; i < 3; ++i) v.normal[i] = snorm8(corner_zero_n ? flat_n[i] : wn_src[size_t(i)]);
        for (int i = 0; i < 2; ++i) v.uv0[i] = world.uv0[c][size_t(i)], v.uv1[i] = world.uv1[c][size_t(i)];
        if (c < world.uv2.size()) {
          v.uv2[0] = float_to_half(world.uv2[c][0]);
          v.uv2[1] = float_to_half(world.uv2[c][1]);
        } else {
          v.uv2[0] = float_to_half(world.uv1[c][0]);
          v.uv2[1] = float_to_half(world.uv1[c][1]);
        }
        for (int i = 0; i < 4; ++i) v.colour[i] = world.vertex_colours[c][size_t(i)];
        if (fade_class && t < world.instance.size()) {
          const float dx = world.instance[t][0] - v.position[0];
          const float dy = world.instance[t][1] - v.position[1];
          const float dz = world.instance[t][2] - v.position[2];
          v.centre[0] = int16_t(std::clamp(std::lround(dx * 10.0f), -32767L, 32767L));
          v.centre[1] = int16_t(std::clamp(std::lround(dy * 10.0f), -32767L, 32767L));
          v.centre[2] = int16_t(std::clamp(std::lround(dz * 10.0f), -32767L, 32767L));
          const float dist_to_centre = std::sqrt(dx * dx + dy * dy + dz * dz);
          if (std::isfinite(dist_to_centre)) draw_prop_reach = std::max(draw_prop_reach, dist_to_centre);
        }
        if (is_prop_tri) {
          auto& sp = raw_prop_spans.back();
          const float wx = float(double(v.position[0]) + world.origin_x);
          const float wy = v.position[1];
          const float wz = float(double(v.position[2]) + world.origin_z);
          sp.bmin[0] = std::min(sp.bmin[0], wx);
          sp.bmax[0] = std::max(sp.bmax[0], wx);
          sp.bmin[1] = std::min(sp.bmin[1], wy);
          sp.bmax[1] = std::max(sp.bmax[1], wy);
          sp.bmin[2] = std::min(sp.bmin[2], wz);
          sp.bmax[2] = std::max(sp.bmax[2], wz);
        }
        for (int i = 0; i < 3; ++i) {
          d.box_min[i] = std::min(d.box_min[i], v.position[i]);
          d.box_max[i] = std::max(d.box_max[i], v.position[i]);
        }
        // A tree sprite's corner sits up to |uv1.x| + |uv1.y| from its base.
        if (billboard) reach = std::max(reach, std::fabs(v.uv1[0]) + std::fabs(v.uv1[1]));
        if (!share) {
          out.indices.push_back(uint32_t(out.textured_vertices.size()));
          out.textured_vertices.push_back(v);
          continue;
        }
        const auto [v_idx, added] = shared.insert_or_get(v, uint32_t(out.textured_vertices.size()));
        if (added) out.textured_vertices.push_back(v);
        out.indices.push_back(v_idx);
      }
      ++out.triangles;
    }
    if (!raw_prop_spans.empty()) {
      // Keep smashable-sized prop spans (<= 3000 tris, <= 14 m XZ, <= 24 m tall poles).
      // Works identically regardless of shader fade flags (Max LOD, tall >=14 m poles, decals).
      constexpr uint32_t kMaxSmashableSpanIndices = 3000u * 3u;
      constexpr float kMaxSmashableSpanExtentXZ = 14.0f;
      constexpr float kMaxSmashableSpanExtentY = 24.0f;
      d.prop_spans.reserve(raw_prop_spans.size());
      for (auto& sp : raw_prop_spans) {
        const float ex = sp.bmax[0] - sp.bmin[0];
        const float ey = sp.bmax[1] - sp.bmin[1];
        const float ez = sp.bmax[2] - sp.bmin[2];
        if (sp.index_count == 0 || sp.index_count > kMaxSmashableSpanIndices ||
            std::max(ex, ez) > kMaxSmashableSpanExtentXZ || ey > kMaxSmashableSpanExtentY) {
          continue;
        }
        d.prop_spans.push_back(std::move(sp));
      }
    }
    for (int i = 0; i < 3; ++i) d.box_min[i] -= reach, d.box_max[i] += reach;
    first = last;
    d.index_count = uint32_t(out.indices.size()) - d.first_index;
    d.texture = mat.texture;
    d.blend = mat.blend;
    d.decal = mat.decal;
    for (int k = 0; k < 3; ++k) d.push.tint[k] = tint[size_t(k)];
    d.push.tint[3] = 1;
    d.push.params[0] = float(mat.blend);
    // world.frag's flags: 1 textured, 4 vertex-blended layers, 8 splat
    // layers, 16 decal alpha from the vertex colour's R, 32 tree sprite; a textured draw's
    // tint holds the layers' tilings.
    uint32_t flags = mat.texture != kNoWorldTexture ? 1 : 0;
    if (flags && mat.layer_b != kNoWorldTexture) {
      if (mat.layers == 1) {
        flags |= 4;
        d.texture_b = mat.layer_b;
      } else if (mat.layers == 2 && mat.splat != kNoWorldTexture) {
        flags |= 8;
        d.texture_b = mat.layer_b;
        d.splat = mat.splat;
      }
    } else if (flags && mat.blend == 3 && mat.layers == 1) {
      // ADD_* waterfall ribbons without a slot-1 opacity map still set kFlagVertexBlend so
      // world_frag.glsl scrolls waterfall foam UVs without affecting static DIFF_GLOW_* cards.
      flags |= 4;
    }
    if (flags && mat.layers == 3) {
      flags |= 16;
      if (mat.splat != kNoWorldTexture) {
        d.splat = mat.splat;
        flags |= 2097152u;  // world.frag kFlagDecalNoise (H_VBLND_DECAL Noise_Sampler / Mask)
      }
    }
    if (flags && mat.layers == 4) flags |= 32;  // tree sprite: turned to the camera in world.vert
    if (mat.is_emissive_map == 2) {
      // Dual _EMIS + _LM building prop: Light_Map (slot 7) in light_map, EmissiveMapSampler (slot 3) in layer_c.
      if (mat.light_map != kNoWorldTexture) {
        d.light_map = mat.light_map;
        flags |= 2048u;  // kFlagLightMap
      }
      if (mat.layer_c != kNoWorldTexture) {
        d.layer_c = mat.layer_c;
        flags |= 8388608u;  // kFlagEmissiveMap
      }
    } else if (mat.light_map != kNoWorldTexture) {
      d.light_map = mat.light_map;
      flags |= mat.is_emissive_map ? 8388608u : 2048u;  // kFlagEmissiveMap (slot 3) vs kFlagLightMap (slot 7)
    }
    if (mat.normal_map != kNoWorldTexture) {
      d.normal_map = mat.normal_map;
      flags |= 4096u;  // world.frag kFlagNormalMap
    }
    if (mat.ao_map != kNoWorldTexture) {
      d.ao_map = mat.ao_map;
      flags |= 8192u;  // world.frag kFlagAoMap
    }
    if (flags && mat.layer_c != kNoWorldTexture && mat.is_emissive_map != 2) {
      d.layer_c = mat.layer_c;
      flags |= 16384u;  // world.frag kFlagLayerC
    }
    if (mat.is_water) {
      flags |= 32768u;  // world.frag kFlagWater
      if (mat.layer_b != kNoWorldTexture) {
        d.texture_b = mat.layer_b;
        flags |= 4194304u;  // world.frag kFlagWaterNormalB (LAKE_* slot 2 normal/foam map)
      }
    }
    if (mat.anim_flag == 1) {
      flags |= 131072u;  // world.vert kFlagAnimFlag (waving cloth flag)
    } else if ((mat.anim_flag == 2 || mat.anim_flag == 3) && (flags & 1u) != 0u) {
      // Animated unlit emissive LED display (2 = 8-row race countdown gantry, 3 = 8x2 flipbook).
      // Combining kFlagTextured (1u) with kFlagUnlitVertexColor (1024u) keeps flags well below 2^23
      // and works cleanly on both GPU-driven and CPU-driven world draw paths.
      flags |= 1024u;
      if (mat.layer_b != kNoWorldTexture) {
        d.texture_b = mat.layer_b;
        flags |= 4u;  // carry optional LED dot-matrix mask in layer_b
      }
    } else if (mat.anim_flag == 4) {
      // Animated 3D tree foliage/trunk wind sway (TREE_* / DIFF_TREEBEND* without NOANIM).
      // Uses the unique (kFlagAnimFlag | kFlagGrass) combination so rigid H_DIFF*/BUNTING_* props
      // and double-sided banners never receive tree wind sway or normal-axis leaf flutter.
      flags |= (131072u | 262144u);
    }
    if (mat.is_grass && mat.anim_flag == 0) {
      flags |= 262144u;  // world.vert kFlagGrass
    }
    const bool road_modulate = (mat.is_road & 4u) != 0u;
    if (mat.spec_map != kNoWorldTexture && !road_modulate) {
      d.spec_map = mat.spec_map;
      flags |= 524288u;  // world.frag kFlagSpecMap
    }
    if (mat.is_road) {
      flags |= 1048576u;  // world.frag kFlagRoad
      if ((mat.is_road & 2u) != 0u && mat.splat != kNoWorldTexture) {
        d.splat = mat.splat;
        flags |= 2097152u;  // world.frag kFlagRoadNoise (shares bit 21 with kFlagDecalNoise)
      }
      if (road_modulate && mat.spec_map != kNoWorldTexture) {
        d.spec_map = mat.spec_map;
        flags |= 4194304u;  // world.frag kFlagRoadModulate (shares bit 22 with kFlagWaterNormalB)
      }
    }
    if (flags & 1u) std::memcpy(d.push.tint, mat.tiling.data(), sizeof d.push.tint);
    // The distance cross-fade (world.frag): 128 a prop's LOD00, 256 its
    // LOD02, 512 a prop of one level.
    if (mat.fade >= 1 && mat.fade <= 3) flags |= 64u << mat.fade;
    d.push.params[1] = float(flags);
    d.flags_u32 = flags;
    // Encode integer far-ring level (0, 1, 2) plus c3.w emissive_force in [0, 0.45] so
    // world_cull.comp (params.z < 0.5) and world_vert.glsl (> 0.5 / > 1.5) stay exact.
    d.push.params[2] = float(mat.far) + std::clamp(mat.emissive_force, 0.0f, 1.0f) * 0.45f;
    // params[3] carries packed half2x16: tiling_c for H_BLND3/H_ROAD_DIFF3 (kFlagLayerC),
    // decal_noise_c4 for H_VBLND_DECAL (kFlagVertexFade | kFlagDecalNoise),
    // RoadSpecular/RoadGlossiness for H_ROAD (without kFlagLayerC),
    // or TrackLightMapParams for _LM materials (without kFlagLayerC/kFlagRoad/kFlagVertexFade);
    // the hub rooms' H_INT_* (c0.z, c2.x) on their _LM and EMISSIVE draws (only
    // H_INT's: other emissive draws keep 1.0, as params.w > 1.5 is the driving line).
    if (flags & 16384u) {
      d.push.params[3] = pack_half2x16_float(mat.tiling_c[0], mat.tiling_c[1]);
    } else if (((flags & 16u) && (flags & 2097152u)) || (flags & 1048576u) || (flags & 2048u) ||
               ((flags & 8388608u) && mat.interior) ||
               (mat.decal_noise_c4[1] < -0.001f && !mat.is_road && !mat.is_water && mat.layers != 3 && mat.layers != 4)) {
      d.push.params[3] = pack_half2x16_float(mat.decal_noise_c4[0], mat.decal_noise_c4[1]);
    } else {
      d.push.params[3] = 1.0f;
    }
    // Skip bogus paper-thin giant vertical opaque planes (e.g. FH1's 500m-tall X=0
    // _0x00002c81 light/horizon wall) that would otherwise slice across the sky.
    const float box_dx = d.box_max[0] - d.box_min[0];
    const float box_dy = d.box_max[1] - d.box_min[1];
    const float box_dz = d.box_max[2] - d.box_min[2];
    if (mat.blend == 0 && !mat.far && mat.layers == 0 && box_dy >= 200.0f &&
        (box_dx < 0.5f || box_dz < 0.5f)) {
      out.triangles -= (d.index_count / 3);
      out.indices.resize(d.first_index);
      continue;
    }
    d.prop_reach = draw_prop_reach;
    if (mat.fade == 1 || mat.fade == 2) max_prop_reach = std::max(max_prop_reach, draw_prop_reach);
    out.draws.push_back(d);
    }
  }
  out.near_prop_reach = max_prop_reach;
  return out;
}

}  // namespace

WorldGeometry build_world(const WorldTriangles& world) {
  if (!world.material.empty()) return build_textured_world(world);
  WorldGeometry out;
  const size_t n = world.group.size();
  if (n == 0) return out;
  // One vertex per corner with the face normal as the tangent frame's
  // first axis (the shader's normal is rotate(frame, +x)); grouped by colour.
  std::vector<std::vector<uint32_t>> by_group(world.colours.size());
  for (uint32_t t = 0; t < n; ++t)
    if (world.group[t] < by_group.size()) by_group[world.group[t]].push_back(t);
  auto& vertices = out.vertices;
  auto& indices = out.indices;
  vertices.reserve(n * 3);
  indices.reserve(n * 3);
  const bool has_smooth_normals = (world.normals.size() == world.positions.size());
  for (size_t g = 0; g < by_group.size(); ++g) {
    if (by_group[g].empty()) continue;
    WorldGeometry::Draw d;
    d.first_index = uint32_t(indices.size());
    for (uint32_t t : by_group[g]) {
      const auto& a = world.positions[size_t(t) * 3];
      const auto& b = world.positions[size_t(t) * 3 + 1];
      const auto& c = world.positions[size_t(t) * 3 + 2];
      const float e1[3] = {b[0] - a[0], b[1] - a[1], b[2] - a[2]};
      const float e2[3] = {c[0] - a[0], c[1] - a[1], c[2] - a[2]};
      float face_n[3] = {e1[1] * e2[2] - e1[2] * e2[1], e1[2] * e2[0] - e1[0] * e2[2], e1[0] * e2[1] - e1[1] * e2[0]};
      const float flen = std::sqrt(face_n[0] * face_n[0] + face_n[1] * face_n[1] + face_n[2] * face_n[2]);
      if (!(flen > 0)) continue;
      for (float& k : face_n) k /= flen;
      if (face_n[1] < 0)
        for (float& k : face_n) k = -k;  // up-facing; the shader faces it to the eye anyway
      const std::array<float, 3>* pts[3] = {&a, &b, &c};
      for (int vi = 0; vi < 3; ++vi) {
        float nv[3] = {face_n[0], face_n[1], face_n[2]};
        if (has_smooth_normals) {
          const auto& sn = world.normals[size_t(t) * 3 + size_t(vi)];
          const float sl = std::sqrt(sn[0] * sn[0] + sn[1] * sn[1] + sn[2] * sn[2]);
          if (sl > 1e-5f) nv[0] = sn[0] / sl, nv[1] = sn[1] / sl, nv[2] = sn[2] / sl;
        }
        // The rotation taking +x to the normal: (x cross n, 1 + x dot n), normalised.
        float q[4] = {0, -nv[2], nv[1], 1 + nv[0]};
        if (q[3] < 1e-4f) {
          q[0] = 0;
          q[1] = 1;
          q[2] = 0;
          q[3] = 0;
        }
        const float ql = std::sqrt(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);
        bake::Vertex v{};
        for (int k = 0; k < 4; ++k) v.frame[size_t(k)] = int16_t(std::lround(q[k] / ql * 32767));
        v.lighting = {100, 0, 0, 0};  // open to the sky
        v.position = *pts[vi];
        indices.push_back(uint32_t(vertices.size()));
        vertices.push_back(v);
      }
      ++out.triangles;
    }
    d.index_count = uint32_t(indices.size()) - d.first_index;
    if (d.index_count == 0) continue;
    d.push.uv0[1] = d.push.uv0[3] = d.push.uv1[1] = d.push.uv1[3] = 1;
    for (int k = 0; k < 3; ++k) d.push.tint[k] = world.colours[g][size_t(k)];
    d.push.tint[3] = 1;
    d.push.params[0] = 11;  // the shader's kWorld
    d.push.params[1] = 16;  // kFlagNoSlot0
    d.flags_u32 = 16u;
    out.draws.push_back(d);
  }
  return out;
}

WorldGeometry Showroom::build_world(const WorldTriangles& world) {
  if (!world.material.empty()) return build_textured_world(world, &cutout_cache_, &cutout_cache_mutex_);
  return carview::build_world(world);
}

void Showroom::clear_world_cutout_cache() {
  std::lock_guard<std::mutex> lock(cutout_cache_mutex_);
  cutout_cache_.clear();
}

bool Showroom::set_world(const WorldTriangles& world, std::string& error) {
  return set_world(build_world(world), error);
}

bool Showroom::set_world(WorldGeometry geometry, std::string& error) {
  if (arena_on() && geometry.textured && !geometry.indices.empty()) {
    r_.wait_idle();
    ++world_frame_;
    drop_pending_world();
    drop_fading_world(true);
    StagedWorld st;
    if (!stage_world(std::move(geometry), st, error, 0, 0)) return false;
    const bool ok = begin_world(std::move(st), error) && poll_world(true, nullptr);
    drop_fading_world(true);
    return ok;
  }
  r_.wait_idle();
  ++world_frame_;
  drop_pending_world();
  drop_fading_world(true);
  r_.destroy_buffer(world_vertices_);
  r_.destroy_buffer(world_indices_);
  world_draws_.clear();
  world_triangles_ = 0;
  world_near_prop_reach_ = kPropReach;
  if (geometry.indices.empty()) {
    clear_world_cutout_cache();
    evict_world_textures();
    release_retired();
    return true;
  }
  if (!upload_world_textures(geometry.textures, error)) return false;
  world_textured_ = geometry.textured;
  const void* vertex_data =
      geometry.textured ? static_cast<const void*>(geometry.textured_vertices.data()) : geometry.vertices.data();
  const VkDeviceSize vertex_bytes = geometry.textured ? geometry.textured_vertices.size() * sizeof(WorldVertex)
                                                      : geometry.vertices.size() * sizeof(bake::Vertex);
  const VkBufferUsageFlags rt_geom_flags =
      r_.rt_supported()
          ? (VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT |
             VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR |
             VK_BUFFER_USAGE_STORAGE_BUFFER_BIT)
          : 0;
  if (!r_.upload_buffer(vertex_data, vertex_bytes, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | rt_geom_flags,
                        world_vertices_) ||
      !r_.upload_buffer(geometry.indices.data(), geometry.indices.size() * sizeof(uint32_t),
                        VK_BUFFER_USAGE_INDEX_BUFFER_BIT | rt_geom_flags, world_indices_)) {
    error = "world buffers";
    return false;
  }
  world_draws_ = std::move(geometry.draws);
  world_triangles_ = geometry.triangles;
  world_near_prop_reach_ = std::max(kPropReach, geometry.near_prop_reach);
  if (geometry.textured && !world_draws_.empty()) {
    StagedWorld tmp_st;
    const auto* idxs = geometry.indices.data();
    for (auto& d : world_draws_) {
      d.key = cpu_draw_key_seq_.fetch_add(1, std::memory_order_relaxed);
      if (d.prop_spans.empty() || d.index_count < 3) {
        d.prop_spans.clear();
        continue;
      }
      for (auto& sp : d.prop_spans) {
        sp.saved_indices.assign(idxs + size_t(d.first_index) + sp.rel_index_offset,
                                idxs + size_t(d.first_index) + sp.rel_index_offset + sp.index_count);
      }
      tmp_st.prop_spans.emplace_back(d.key, std::move(d.prop_spans));
    }
    install_world_prop_spans(tmp_st);
  }
  evict_world_textures();
  release_retired();
  return true;
}

bool Showroom::stage_world(WorldGeometry geometry, StagedWorld& out, std::string& error, double origin_x,
                           double origin_z) {
  out = StagedWorld{};
  out.draws = std::move(geometry.draws);
  out.triangles = geometry.triangles;
  out.textured = geometry.textured;
  out.textures = std::move(geometry.textures);
  out.origin_x = origin_x;
  out.origin_z = origin_z;
  out.near_prop_reach = std::max(kPropReach, geometry.near_prop_reach);
  if (geometry.textured) {
    {
      std::lock_guard<std::mutex> clock(cutout_cache_mutex_);
      for (const auto& wt : out.textures) {
        if (!wt) continue;
        cutout_cache_[wt->record] =
            (wt->cutout_alpha >= 0) ? (wt->cutout_alpha != 0) : texture_has_cutout_alpha(wt->texture);
      }
      if (!cutout_cache_.empty()) {
        for (auto& d : out.draws) {
          if ((d.flags_u32 & 32u) == 0u || d.texture == kNoWorldTexture) continue;
          const auto it = cutout_cache_.find(d.texture);
          if (it != cutout_cache_.end() && !it->second) d.index_count = 0;
        }
      }
    }
  }
  if (geometry.indices.empty()) return true;
  if (arena_on() && geometry.textured) {
    // Extract hardware-instanced tree sprite quads before index relocalization.
    for (const auto& d : out.draws) {
      const uint32_t fl = uint32_t(std::lround(d.push.params[1]));
      if ((fl & 32u) == 0u || d.index_count < 6 || (d.index_count % 6) != 0) continue;
      for (uint32_t k = 0; k + 5 < d.index_count; k += 6) {
        const WorldVertex& v0 = geometry.textured_vertices[geometry.indices[size_t(d.first_index) + k + 0]];
        const WorldVertex& v1 = geometry.textured_vertices[geometry.indices[size_t(d.first_index) + k + 1]];
        const WorldVertex& v2 = geometry.textured_vertices[geometry.indices[size_t(d.first_index) + k + 2]];
        const WorldVertex& v3 = geometry.textured_vertices[geometry.indices[size_t(d.first_index) + k + 5]];
        if (v0.position[0] != v1.position[0] || v0.position[2] != v1.position[2]) continue;
        StagedWorld::TreeRaw tr{};
        for (int i = 0; i < 3; ++i) {
          tr.base[i] = v0.position[i];
          tr.up[i] = float(v0.normal[i]) / 127.0f;
        }
        tr.half_width = std::max(std::fabs(v0.uv1[0]), std::fabs(v1.uv1[0]));
        tr.height = std::max(v2.uv1[1], v3.uv1[1]);
        tr.uv[0] = v0.uv0[0];
        tr.uv[1] = v2.uv0[1];
        tr.uv[2] = v2.uv0[0];
        tr.uv[3] = v0.uv0[1];
        tr.rgba8 = uint32_t(v0.colour[0]) | (uint32_t(v0.colour[1]) << 8) |
                   (uint32_t(v0.colour[2]) << 16) | (uint32_t(v0.colour[3]) << 24);
        tr.texture = d.texture;
        out.trees.push_back(tr);
      }
    }
    // The resident arenas: each draw's indices made relative to its own vertices, and its content key (positions
    // made absolute, so a later gather, relative to another origin, finds the same draw).
    // Parallelize across background workers since each draw owns a disjoint index slice.
    out.arena = true;
    fh1::parallel_for(out.draws.size(), [&](size_t di) {
      auto& d = out.draws[di];
      if (d.index_count == 0) return;
      uint32_t lo = ~0u, hi = 0;
      for (uint32_t k = 0; k < d.index_count; ++k) {
        const uint32_t v = geometry.indices[size_t(d.first_index) + k];
        lo = std::min(lo, v), hi = std::max(hi, v);
      }
      d.vertex_begin = lo;
      d.vertex_count = hi - lo + 1;
      for (uint32_t k = 0; k < d.index_count; ++k) geometry.indices[size_t(d.first_index) + k] -= lo;
      uint64_t h = 0x9e3779b97f4a7c15ull;
      for (uint32_t t : {d.texture, d.texture_b, d.splat, d.light_map, d.normal_map, d.ao_map, d.layer_c, d.spec_map})
        h = gpuworld::hash_mix(h, t);
      h = gpuworld::hash_mix(h, uint64_t(d.blend) | uint64_t(d.decal) << 8 | uint64_t(d.cull) << 16);
      for (float f : d.push.params) {
        uint32_t bits;
        std::memcpy(&bits, &f, sizeof bits);
        h = gpuworld::hash_mix(h, bits);
      }
      for (float f : d.push.tint) {
        uint32_t bits;
        std::memcpy(&bits, &f, sizeof bits);
        h = gpuworld::hash_mix(h, bits);
      }
      h = gpuworld::hash_mix(h, uint64_t(d.index_count) << 32 | d.vertex_count);
      h = gpuworld::hash_bytes(h, &geometry.indices[d.first_index], size_t(d.index_count) * sizeof(uint32_t));
      for (uint32_t v = lo; v <= hi; ++v) {
        const WorldVertex& wv = geometry.textured_vertices[v];
        h = gpuworld::hash_mix(h, uint64_t(gpuworld::quantize_mm(double(wv.position[0]) + origin_x)));
        h = gpuworld::hash_mix(h, uint64_t(gpuworld::quantize_mm(double(wv.position[1]))));
        h = gpuworld::hash_mix(h, uint64_t(gpuworld::quantize_mm(double(wv.position[2]) + origin_z)));
        h = gpuworld::hash_bytes(h, reinterpret_cast<const unsigned char*>(&wv) + sizeof wv.position,
                                 sizeof wv - sizeof wv.position);
      }
      d.key = h;
    });
    // Populate saved_indices on the per-prop-instance spans extracted during build_textured_world()
    // using the relocalized arena indices.
    {
      const auto* idxs = geometry.indices.data();
      std::unordered_set<uint64_t> seen_prop_keys;
      for (auto& d : out.draws) {
        if (d.prop_spans.empty() || d.index_count < 3) {
          d.prop_spans.clear();
          continue;
        }
        if (!seen_prop_keys.insert(d.key).second) {
          d.prop_spans.clear();
          continue;
        }
        for (auto& sp : d.prop_spans) {
          sp.saved_indices.assign(idxs + size_t(d.first_index) + sp.rel_index_offset,
                                  idxs + size_t(d.first_index) + sp.rel_index_offset + sp.index_count);
        }
        out.prop_spans.emplace_back(d.key, std::move(d.prop_spans));
      }
    }
  } else if (geometry.textured) {
    // Non-arena CPU direct world path (macOS MoltenVK / Android): assign unique draw keys and
    // export per-prop-instance spans so GPU index masking on world_indices_ / fading_.indices
    // works identically to WorldGpu with zero duplicate static copies after shattering.
    const auto* idxs = geometry.indices.data();
    for (auto& d : out.draws) {
      d.key = cpu_draw_key_seq_.fetch_add(1, std::memory_order_relaxed);
      if (d.prop_spans.empty() || d.index_count < 3) {
        d.prop_spans.clear();
        continue;
      }
      for (auto& sp : d.prop_spans) {
        sp.saved_indices.assign(idxs + size_t(d.first_index) + sp.rel_index_offset,
                                idxs + size_t(d.first_index) + sp.rel_index_offset + sp.index_count);
      }
      out.prop_spans.emplace_back(d.key, std::move(d.prop_spans));
    }
  }
  Renderer& r = r_;
  auto stage = [&](const void* data, VkDeviceSize size, std::shared_ptr<Renderer::Buffer>& buffer) {
    buffer = std::shared_ptr<Renderer::Buffer>(new Renderer::Buffer{}, [&r](Renderer::Buffer* b) {
      r.destroy_buffer(*b);
      delete b;
    });
    if (!r.create_buffer(size, VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                         VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, *buffer))
      return false;
    void* mapped = nullptr;
    if (vmaMapMemory(r.allocator_, buffer->allocation, &mapped) != VK_SUCCESS) return false;
    std::memcpy(mapped, data, size_t(size));
    vmaUnmapMemory(r.allocator_, buffer->allocation);
    world_staging_bytes_.fetch_add(uint64_t(size), std::memory_order_relaxed);
    return true;
  };
  const bool staged_vertices =
      geometry.textured
          ? stage(geometry.textured_vertices.data(), geometry.textured_vertices.size() * sizeof(WorldVertex),
                  out.vertices)
          : stage(geometry.vertices.data(), geometry.vertices.size() * sizeof(bake::Vertex), out.vertices);
  if (!staged_vertices ||
      !stage(geometry.indices.data(), geometry.indices.size() * sizeof(uint32_t), out.indices)) {
    error = "world staging buffers";
    return false;
  }
  // On non-arena paths (macOS MoltenVK / Android), pre-allocate or reuse pooled DEVICE_LOCAL
  // destination vertex & index buffers on the background gather thread (VMA is thread-safe) so
  // begin_world() never blocks the main thread AND repeated 120 m swaps never thrash VMA's
  // 256 MB Metal MTLHeap blocks.
#ifndef __EMSCRIPTEN__
  if (!out.arena && out.vertices && out.indices) {
    const VkBufferUsageFlags world_rt_flags =
        r.rt_supported()
            ? (VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT |
               VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR |
               VK_BUFFER_USAGE_STORAGE_BUFFER_BIT)
            : 0u;
    auto make_dev = [&](VkDeviceSize size, bool is_index, VkBufferUsageFlags usage,
                        std::shared_ptr<Renderer::Buffer>& dst) {
      Renderer::Buffer pooled{};
      if (acquire_pooled_world_buffer(size, is_index, pooled)) {
        dst = std::shared_ptr<Renderer::Buffer>(new Renderer::Buffer(pooled), [this, is_index](Renderer::Buffer* b) {
          if (b->buffer) recycle_world_buffer(*b, is_index);
          delete b;
        });
        return true;
      }
      // Allocate with 25% headroom (rounded to 256 KiB) so subsequent gathers reuse the buffer cleanly.
      const VkDeviceSize alloc_sz = ((size + size / 4 + 262143u) / 262144u) * 262144u;
      dst = std::shared_ptr<Renderer::Buffer>(new Renderer::Buffer{}, [this, is_index](Renderer::Buffer* b) {
        if (b->buffer) recycle_world_buffer(*b, is_index);
        delete b;
      });
      if (!r.create_buffer(alloc_sz, usage, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, *dst)) {
        dst.reset();
        return false;
      }
      return true;
    };
    (void)make_dev(out.vertices->size, false,
                   VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT | world_rt_flags,
                   out.device_vertices);
    (void)make_dev(out.indices->size, true,
                   VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT | world_rt_flags,
                   out.device_indices);
  }
#endif
  // The new textures' levels, packed (each from a 16-byte boundary), honouring TextureCap.
  VkDeviceSize texel_bytes = 0;
  out.texel_ranges.assign(out.textures.size(), {0, 0});
  out.texel_skips.assign(out.textures.size(), 0);
  for (size_t i = 0; i < out.textures.size(); ++i) {
    auto& t = out.textures[i];
    if (!t || t->texture.levels.empty()) continue;
    VkDeviceSize bytes = 0;
    uint32_t levels = texture_chain(t->texture, bytes);
    if (!levels) continue;  // uploaded apart, which reports it
    uint32_t skip = modern::texture_levels_to_skip(t->texture.levels[0].width, t->texture.levels[0].height,
                                                         levels, texture_cap());
    bake::Texture converted;
    if (!prepare_texture_upload(t->texture, t->srgb, levels, skip, converted, error)) return false;
    if (!converted.levels.empty()) {
      auto data = std::make_shared<WorldTextureData>();
      data->record = t->record;
      data->cutout_alpha = t->cutout_alpha;
      data->srgb = converted.srgb;
      data->texture = std::move(converted);
      t = std::move(data);
      levels = uint32_t(t->texture.levels.size());
      skip = 0;
    }
    VkDeviceSize kept_bytes = 0;
    for (uint32_t l = skip; l < levels; ++l) kept_bytes += t->texture.levels[l].data.size();
    out.texel_ranges[i] = {texel_bytes, levels};
    out.texel_skips[i] = skip;
    texel_bytes += (kept_bytes + 15) / 16 * 16;
  }
  if (texel_bytes) {
    // Pack texture levels directly into the mapped Vulkan staging buffer (eliminates
    // allocating a duplicate host vector and copying all texel data twice).
    out.texels = std::shared_ptr<Renderer::Buffer>(new Renderer::Buffer{}, [&r](Renderer::Buffer* b) {
      r.destroy_buffer(*b);
      delete b;
    });
    void* mapped = nullptr;
    const bool ok_buf =
        r.create_buffer(texel_bytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, *out.texels) &&
        vmaMapMemory(r.allocator_, out.texels->allocation, &mapped) == VK_SUCCESS;
    if (ok_buf && mapped) {
      auto* dst = static_cast<uint8_t*>(mapped);
      for (size_t i = 0; i < out.textures.size(); ++i) {
        if (!out.texel_ranges[i].second) continue;
        size_t at = size_t(out.texel_ranges[i].first);
        for (uint32_t l = out.texel_skips[i]; l < out.texel_ranges[i].second; ++l) {
          const auto& data = out.textures[i]->texture.levels[l].data;
          if (!data.empty()) std::memcpy(dst + at, data.data(), data.size());
          at += data.size();
        }
      }
      vmaUnmapMemory(r.allocator_, out.texels->allocation);
      world_staging_bytes_.fetch_add(uint64_t(texel_bytes), std::memory_order_relaxed);
    } else {
      out.texels.reset();  // every texture uploads apart instead
      out.texel_ranges.assign(out.textures.size(), {0, 0});
      out.texel_skips.assign(out.textures.size(), 0);
    }
  }
  // Their images and views too (thread-safe device calls; on the render
  // thread they cost a fraction of a millisecond each, tens per gather).
#ifndef __EMSCRIPTEN__
  if (out.texels && out.vertices && out.indices) {
    out.images = std::shared_ptr<std::vector<Renderer::Image>>(
        new std::vector<Renderer::Image>(out.textures.size()), [&r](std::vector<Renderer::Image>* v) {
          for (auto& i : *v) r.destroy_image(i);
          delete v;
        });
    for (size_t i = 0; i < out.textures.size(); ++i) {
      const auto& t = out.textures[i];
      if (!t || !out.texel_ranges[i].second) continue;
      {
        std::lock_guard<std::mutex> lock(world_textures_mutex_);
        if (world_textures_.count(t->record)) continue;
      }
      std::string why;
      if (!create_texture_image(t->texture, t->srgb, out.texel_ranges[i].second, (*out.images)[i], why,
                                out.texel_skips[i]))
        r.destroy_image((*out.images)[i]);  // begin_world tries again and reports it
    }
  }
#endif
  return true;
}


bool Showroom::acquire_pooled_world_buffer(VkDeviceSize min_size, bool is_index, Renderer::Buffer& out) {
  std::lock_guard<std::mutex> lock(world_buf_pool_mutex_);
  auto& pool = is_index ? free_world_ib_pool_ : free_world_vb_pool_;
  size_t best = pool.size();
  for (size_t i = 0; i < pool.size(); ++i) {
    if (pool[i].buffer && pool[i].size >= min_size && pool[i].size <= min_size * 2u + 4u * 1024u * 1024u) {
      if (best == pool.size() || pool[i].size < pool[best].size) best = i;
    }
  }
  if (best == pool.size()) return false;
  out = pool[best];
  pool.erase(pool.begin() + ptrdiff_t(best));
  return true;
}

void Showroom::recycle_world_buffer(Renderer::Buffer buf, bool is_index) {
  if (!buf.buffer) return;
  Renderer::Buffer drop{};
  {
    std::lock_guard<std::mutex> lock(world_buf_pool_mutex_);
    auto& pool = is_index ? free_world_ib_pool_ : free_world_vb_pool_;
    if (pool.size() < 2u) {
      pool.push_back(buf);
      return;
    }
    // Keep the larger reusable buffers and drop the smallest excess buffer.
    size_t sm = 0;
    for (size_t i = 1; i < pool.size(); ++i) {
      if (pool[i].size < pool[sm].size) sm = i;
    }
    if (buf.size > pool[sm].size) {
      drop = pool[sm];
      pool[sm] = buf;
    } else {
      drop = buf;
    }
  }
  if (drop.buffer) r_.destroy_buffer(drop);
}

void Showroom::drain_world_buffer_pool() {
  std::vector<Renderer::Buffer> to_destroy;
  {
    std::lock_guard<std::mutex> lock(world_buf_pool_mutex_);
    to_destroy.insert(to_destroy.end(), free_world_vb_pool_.begin(), free_world_vb_pool_.end());
    to_destroy.insert(to_destroy.end(), free_world_ib_pool_.begin(), free_world_ib_pool_.end());
    free_world_vb_pool_.clear();
    free_world_ib_pool_.clear();
  }
  for (auto& b : to_destroy) r_.destroy_buffer(b);
}

void Showroom::drop_pending_world() {
  if (!pending_world_) return;
  auto& p = *pending_world_;
  const bool had_fence = p.fence != VK_NULL_HANDLE;
  if (p.fence) {
    if (vkGetFenceStatus(r_.device_, p.fence) != VK_SUCCESS) {
      vkWaitForFences(r_.device_, 1, &p.fence, VK_TRUE, UINT64_MAX);
    }
    vkDestroyFence(r_.device_, p.fence, nullptr);
    p.fence = VK_NULL_HANDLE;
  }
  if (had_fence)  // submitted and completed: the copies ran
    for (const auto& d : p.staged.draws)
      if (d.resident && arena_on()) arena_mark_draw_valid(d.key);
  world_release_draws(p.staged.draws);
  if (p.cmd) vkFreeCommandBuffers(r_.device_, r_.pool_, 1, &p.cmd);
  // Its copy is done (the fence): the staging buffers, the worker's
  // images not taken and buffers never swapped in go on the reaper.
  auto staged = std::make_shared<StagedWorld>(std::move(p.staged));
  reap([this, staged, v = p.vertices, i = p.indices]() mutable {
    recycle_world_buffer(v, false);
    recycle_world_buffer(i, true);
    staged.reset();
  });
  pending_world_.reset();
}

void Showroom::reap(std::function<void()> f) {
#ifdef __EMSCRIPTEN__
  // WebGPU resource releases must execute on the GPUDevice-owning render pthread.
  if (f) f();
  return;
#else
  if (!reaper_.joinable()) {
    reaper_ = std::thread([this] {
      std::unique_lock<std::mutex> lock(reap_mutex_);
      for (;;) {
        reap_cv_.wait(lock, [this] { return reap_stop_ || !reap_queue_.empty(); });
        if (reap_queue_.empty()) return;  // stopping, and drained
        auto job = std::move(reap_queue_.front());
        reap_queue_.pop_front();
        lock.unlock();
        job();
        lock.lock();
      }
    });
  }
  {
    std::lock_guard<std::mutex> lock(reap_mutex_);
    reap_queue_.push_back(std::move(f));
  }
  reap_cv_.notify_one();
#endif
}

void Showroom::retire(std::function<void()> f) {
  std::lock_guard<std::mutex> lock(retired_mutex_);
  retired_.push_back({r_.frames_submitted(), std::move(f)});
}

void Showroom::retire_pool_sets(std::vector<VkDescriptorSet> sets) {
  if (sets.empty()) return;
  std::lock_guard<std::mutex> lock(world_pool_mutex_);
  retired_pool_sets_.push_back({r_.frames_submitted(), std::move(sets)});
}

void Showroom::release_retired() {
  const uint64_t done = r_.frames_done();
  std::vector<std::function<void()>> due_callbacks;
  {
    std::lock_guard<std::mutex> rlock(retired_mutex_);
    for (size_t k = 0; k < retired_.size();) {
      if (retired_[k].first <= done) {
        due_callbacks.push_back(std::move(retired_[k].second));
        retired_.erase(retired_.begin() + ptrdiff_t(k));
      } else {
        ++k;
      }
    }
  }
  for (auto& cb : due_callbacks) reap(std::move(cb));

  std::vector<VkDescriptorSet> due_pool_sets;
  {
    std::lock_guard<std::mutex> plock(world_pool_mutex_);
    for (size_t k = 0; k < retired_sets_.size();) {
      if (retired_sets_[k].first <= done) {
        free_world_sets_.insert(free_world_sets_.end(), retired_sets_[k].second.begin(), retired_sets_[k].second.end());
        retired_sets_.erase(retired_sets_.begin() + ptrdiff_t(k));
      } else {
        ++k;
      }
    }
    for (size_t k = 0; k < retired_pool_sets_.size();) {
      if (retired_pool_sets_[k].first <= done) {
        due_pool_sets.insert(due_pool_sets.end(), retired_pool_sets_[k].second.begin(),
                             retired_pool_sets_[k].second.end());
        retired_pool_sets_.erase(retired_pool_sets_.begin() + ptrdiff_t(k));
      } else {
        ++k;
      }
    }
  }
  if (pool_ && !due_pool_sets.empty()) {
    vkFreeDescriptorSets(r_.device_, pool_, uint32_t(due_pool_sets.size()), due_pool_sets.data());
  }
  if (gpu_world_) gpu_world_->reclaim_retired_slots();
}

void Showroom::stop_reaper() {
  // The GPU is idle (the caller waited): what is retired can go now.
  std::vector<std::pair<uint64_t, std::function<void()>>> remaining;
  {
    std::lock_guard<std::mutex> rlock(retired_mutex_);
    remaining.swap(retired_);
  }
  for (auto& [tag, f] : remaining) f();
  {
    std::lock_guard<std::mutex> plock(world_pool_mutex_);
    retired_sets_.clear();
    retired_pool_sets_.clear();
    free_world_sets_.clear();
  }
  if (reaper_.joinable()) {
    {
      std::lock_guard<std::mutex> lock(reap_mutex_);
      reap_stop_ = true;
    }
    reap_cv_.notify_one();
    reaper_.join();
  }
  drain_world_buffer_pool();
}

bool Showroom::submit_pending_world_upload(PendingWorld& p, bool allow_blocking_reset, std::string& error) {
  if (!p.staged.vertices || !p.staged.indices) {
    p.deferred_arena_place = false;
    return true;
  }
  const bool fenced = p.staged.vertices && p.staged.indices && p.staged.texels;
  const VkDeviceSize vb = p.staged.vertices->size, ib = p.staged.indices->size;
  VkCommandBufferAllocateInfo alloc{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
  alloc.commandPool = r_.pool_;
  alloc.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
  alloc.commandBufferCount = 1;
  VkFenceCreateInfo fence{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
  const bool arena = p.staged.arena && arena_on();
  std::vector<WorldGpu::Copy> arena_vertex_copies, arena_index_copies;
  bool deferred_busy = false;
  if (arena && !place_world_arena(p.staged, arena_vertex_copies, arena_index_copies, error, &deferred_busy,
                                  allow_blocking_reset)) {
    return false;
  }
  if (deferred_busy) {
    p.deferred_arena_place = true;
    return true;
  }
  p.deferred_arena_place = false;
  if (arena) {
    // build_textured_world() computes d.box_min/max in p.staged's own origin frame
    // (game_pos - st.origin). place_world_arena() then adds d.shift (rd->origin - st.origin)
    // to d.box_min/max; undo that extra shift so d.box_min/max stay in p.staged's scenery frame.
    for (auto& d : p.staged.draws) {
      if (!d.resident) continue;
      for (int k = 0; k < 3; k += 2) {
        d.box_min[k] -= d.shift[k / 2];
        d.box_max[k] -= d.shift[k / 2];
      }
    }
  }
  const VkBufferUsageFlags world_rt_flags =
      r_.rt_supported()
          ? (VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT |
             VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR |
             VK_BUFFER_USAGE_STORAGE_BUFFER_BIT)
          : 0u;
  if (!arena) {
    if (p.staged.device_vertices && p.staged.device_vertices->buffer && p.staged.device_vertices->size >= vb) {
      p.vertices = *p.staged.device_vertices;
      *p.staged.device_vertices = {};
    } else if (!r_.create_buffer(vb, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT | world_rt_flags,
                                 VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, p.vertices)) {
      error = "world buffers";
      return false;
    }
    if (p.staged.device_indices && p.staged.device_indices->buffer && p.staged.device_indices->size >= ib) {
      p.indices = *p.staged.device_indices;
      *p.staged.device_indices = {};
    } else if (!r_.create_buffer(ib, VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT | world_rt_flags,
                                 VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, p.indices)) {
      error = "world buffers";
      return false;
    }
  }
  if (vkAllocateCommandBuffers(r_.device_, &alloc, &p.cmd) != VK_SUCCESS ||
      vkCreateFence(r_.device_, &fence, nullptr, &p.fence) != VK_SUCCESS) {
    error = "world buffers";
    return false;
  }
  VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
  begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
  vkBeginCommandBuffer(p.cmd, &begin);
  if (arena) {
    // Only the draws the arenas do not hold yet.
    gpu_world_->record_copies(p.cmd, p.staged.vertices->buffer, arena_vertex_copies, p.staged.indices->buffer,
                              arena_index_copies);
  } else {
    const VkBufferCopy v{0, 0, vb}, i{0, 0, ib};
    vkCmdCopyBuffer(p.cmd, p.staged.vertices->buffer, p.vertices.buffer, 1, &v);
    vkCmdCopyBuffer(p.cmd, p.staged.indices->buffer, p.indices.buffer, 1, &i);
  }
  if (fenced) {
    const auto& st = p.staged;
    for (size_t k = 0; k < st.textures.size() && k < st.texel_ranges.size(); ++k) {
      const auto& t = st.textures[k];
      if (!t || !st.texel_ranges[k].second) continue;
      {
        std::lock_guard<std::mutex> lock(world_textures_mutex_);
        if (world_textures_.count(t->record)) continue;
      }
      std::string why;
      Renderer::Image* made = st.images && k < st.images->size() ? &(*st.images)[k] : nullptr;
      const uint32_t skip = k < st.texel_skips.size() ? st.texel_skips[k] : 0u;
      if (!begin_world_texture(*t, st.texels->buffer, st.texel_ranges[k].first, st.texel_ranges[k].second, skip,
                               p.cmd, made, why))
        add_note("world texture " + t->texture.name + ": " + why);  // drawn flat
    }
  }
  vkEndCommandBuffer(p.cmd);
  VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
  submit.commandBufferCount = 1;
  submit.pCommandBuffers = &p.cmd;
  VkResult submitted;
  {
    std::lock_guard<std::mutex> qlock(r_.queue_mutex_);
    submitted = vkQueueSubmit(r_.queue_, 1, &submit, p.fence);
  }
  if (submitted != VK_SUCCESS) {
    vkDestroyFence(r_.device_, p.fence, nullptr);
    p.fence = VK_NULL_HANDLE;
    error = "world upload submit";
    return false;
  }
  return true;
}

bool Showroom::begin_world(StagedWorld staged, std::string& error) {
  // One copy in flight at a time: a newer world replaces a pending one.
  drop_pending_world();
  // Textures staged by the worker are copied in the scenery's fenced
  // upload below; the rest (and every texture of a world with no buffers)
  // are uploaded here, one wait each.
  const bool fenced = staged.vertices && staged.indices && staged.texels;
  std::vector<std::shared_ptr<const WorldTextureData>> apart;
  for (size_t i = 0; i < staged.textures.size(); ++i)
    if (!fenced || i >= staged.texel_ranges.size() || !staged.texel_ranges[i].second)
      apart.push_back(staged.textures[i]);
  if (!upload_world_textures(apart, error)) return false;
  auto p = std::make_unique<PendingWorld>();
  p->staged = std::move(staged);
  const bool had_world_before = !world_draws_.empty();
  if (p->staged.vertices && p->staged.indices) {
    if (!submit_pending_world_upload(*p, !had_world_before, error)) {
      pending_world_ = std::move(p);
      drop_pending_world();
      return false;
    }
  }
  const bool need_immediate_swap =
      !p->deferred_arena_place && had_world_before && p->staged.arena && arena_on() && world_draws_.empty() &&
      p->staged.vertices && p->staged.indices && !p->staged.draws.empty();
  pending_world_ = std::move(p);
  evict_world_textures();
  // Only if an undersized arena emergency-reset cleared world_draws_, complete the short DMA fence
  // so the next rendered frame never flashes an empty sky. Under O(1) LRU driving this never fires.
  if (need_immediate_swap) (void)poll_world(true, nullptr);
  return true;
}

bool Showroom::poll_world(bool wait, bool* swapped) {
  if (swapped) *swapped = false;
  release_retired();
  if (!pending_world_) return true;
  auto& p = *pending_world_;
  if (p.deferred_arena_place) {
    std::string sub_err;
    if (!submit_pending_world_upload(p, wait, sub_err)) {
      add_note("world deferred upload: " + sub_err);
      drop_pending_world();
      return false;
    }
    if (p.deferred_arena_place) return true;  // in-flight frame still pinning old draws: retry next frame
  }
  if (p.fence) {
    const VkResult status = vkGetFenceStatus(r_.device_, p.fence);
    if (status != VK_SUCCESS) {
      if (!wait) return true;  // non-blocking poll: defer swap to next frame without stalling
      if (vkWaitForFences(r_.device_, 1, &p.fence, VK_TRUE, UINT64_MAX) != VK_SUCCESS) return false;
    }
  }
  // The scenery in use may still be read by the frame in flight: it goes
  // once that frame is done, off this thread (no device wait here). With a
  // swap fade it is kept and drawn dithered under the new one first (ours:
  // a regather's changes cross-fade rather than pop).
  drop_fading_world(false);
  if (p.staged.arena && arena_on()) {
    // Resident draws: the new scenery's references were taken in begin_world. What the old scenery drew that the
    // new one does not is kept, dithered out; the rest of its references go (the arenas keep the content cached).
    const uint64_t tag = r_.frames_submitted();
    std::unordered_set<uint64_t> new_keys;
    new_keys.reserve(p.staged.draws.size() * 2 + 16);
    for (const auto& d : p.staged.draws)
      if (d.resident) {
        new_keys.insert(d.key);
        arena_mark_draw_valid(d.key);  // the copy is done (the fence above)
      }
    install_world_prop_spans(p.staged);
    std::unordered_set<uint64_t> old_keys;
    old_keys.reserve(world_draws_.size() * 2 + 16);
    for (const auto& d : world_draws_)
      if (d.resident) old_keys.insert(d.key);
    const bool fade = swap_fade_seconds_ > 0 && world_textured_ && !world_draws_.empty();
    fading_ = FadingWorld{};
    fading_.arena = true;
    fading_.origin[0] = world_origin_[0];
    fading_.origin[1] = world_origin_[1];
    fading_.near_prop_reach = world_near_prop_reach_;
    if (fade) fading_.draws.reserve(world_draws_.size() / 4 + 16);
    for (auto& d : world_draws_) {
      if (!d.resident) continue;
      if (fade && d.cull && !new_keys.count(d.key)) {
        d.fade_in = false;
        fading_.draws.push_back(d);  // keeps its reference until the fade ends
      } else {
        arena_release_draw(d.key, tag);
      }
    }
    world_draws_ = std::move(p.staged.draws);
    bool any_fade_in = false;
    for (auto& d : world_draws_) {
      d.fade_in = fade && d.resident && d.cull && !old_keys.count(d.key);
      any_fade_in = any_fade_in || d.fade_in;
    }
    if (!fading_.draws.empty() || any_fade_in) {
      fading_on_ = true;
      fade_start_ = std::chrono::steady_clock::now();
    }
    world_triangles_ = p.staged.triangles;
    world_textured_ = p.staged.textured;
    world_near_prop_reach_ = std::max(kPropReach, p.staged.near_prop_reach);
    {
      std::lock_guard<std::mutex> lock(world_textures_mutex_);
      for (const auto& d : world_draws_) {
        if (d.texture != kNoWorldTexture) world_lru_.touch(d.texture, world_frame_);
        if (d.texture_b != kNoWorldTexture) world_lru_.touch(d.texture_b, world_frame_);
        if (d.splat != kNoWorldTexture) world_lru_.touch(d.splat, world_frame_);
        if (d.light_map != kNoWorldTexture) world_lru_.touch(d.light_map, world_frame_);
        if (d.normal_map != kNoWorldTexture) world_lru_.touch(d.normal_map, world_frame_);
        if (d.ao_map != kNoWorldTexture) world_lru_.touch(d.ao_map, world_frame_);
        if (d.layer_c != kNoWorldTexture) world_lru_.touch(d.layer_c, world_frame_);
        if (d.spec_map != kNoWorldTexture) world_lru_.touch(d.spec_map, world_frame_);
      }
      for (const auto& t : p.staged.trees) {
        if (t.texture != kNoWorldTexture) world_lru_.touch(t.texture, world_frame_);
      }
    }
    const bool origin_changed = (world_origin_[0] != p.staged.origin_x || world_origin_[1] != p.staged.origin_z);
    world_origin_[0] = p.staged.origin_x;
    world_origin_[1] = p.staged.origin_z;
    world_trees_ = std::move(p.staged.trees);
    if (origin_changed) {
      gpu_world_->invalidate_hiz();
      have_prev_vp_ = false;
    }
    gpu_table_dirty_ = false;
    std::string table_error;
    if (!build_gpu_table(table_error)) add_note("world draw table: " + table_error);
    drop_pending_world();
    evict_world_textures();
    release_retired();
    if (swapped) *swapped = true;
    return true;
  }
  if (swap_fade_seconds_ > 0 && world_textured_ && p.staged.textured && world_vertices_.buffer && p.vertices.buffer) {
    fading_.vertices = world_vertices_;
    fading_.indices = world_indices_;
    fading_.draws = std::move(world_draws_);
    fading_.origin[0] = world_origin_[0];
    fading_.origin[1] = world_origin_[1];
    fading_.near_prop_reach = world_near_prop_reach_;
    fading_on_ = true;
    fade_start_ = std::chrono::steady_clock::now();
  } else {
    retire([this, v = world_vertices_, i = world_indices_]() mutable {
      recycle_world_buffer(v, false);
      recycle_world_buffer(i, true);
    });
  }
  world_vertices_ = p.vertices;
  world_indices_ = p.indices;
  p.vertices = {};
  p.indices = {};
  if (world_vertices_.buffer) {
    world_draws_ = std::move(p.staged.draws);
    world_triangles_ = p.staged.triangles;
    world_textured_ = p.staged.textured;
    world_near_prop_reach_ = std::max(kPropReach, p.staged.near_prop_reach);
    std::lock_guard<std::mutex> lock(world_textures_mutex_);
    for (const auto& d : world_draws_) {
      if (d.texture != kNoWorldTexture) world_lru_.touch(d.texture, world_frame_);
      if (d.texture_b != kNoWorldTexture) world_lru_.touch(d.texture_b, world_frame_);
      if (d.splat != kNoWorldTexture) world_lru_.touch(d.splat, world_frame_);
      if (d.light_map != kNoWorldTexture) world_lru_.touch(d.light_map, world_frame_);
      if (d.normal_map != kNoWorldTexture) world_lru_.touch(d.normal_map, world_frame_);
      if (d.ao_map != kNoWorldTexture) world_lru_.touch(d.ao_map, world_frame_);
      if (d.layer_c != kNoWorldTexture) world_lru_.touch(d.layer_c, world_frame_);
      if (d.spec_map != kNoWorldTexture) world_lru_.touch(d.spec_map, world_frame_);
    }
  } else {
    world_draws_.clear();
    world_triangles_ = 0;
    world_near_prop_reach_ = kPropReach;
  }
  world_origin_[0] = p.staged.origin_x;
  world_origin_[1] = p.staged.origin_z;
  ++world_generation_;
  install_world_prop_spans(p.staged);
  drop_pending_world();
  evict_world_textures();
  release_retired();
  if (swapped) *swapped = true;
  return true;
}

bool Showroom::set_world(StagedWorld staged, std::string& error) {
  return begin_world(std::move(staged), error) && poll_world(true, nullptr);
}

void Showroom::drop_fading_world(bool now) {
  if (!fading_on_) return;
  fading_on_ = false;
  if (fading_.arena) {
    world_release_draws(fading_.draws);
    fading_.draws.clear();
    fading_.arena = false;
    if (!now) evict_world_textures();
    return;
  }
  fading_.draws.clear();
  if (now) {
    r_.destroy_buffer(fading_.vertices);
    r_.destroy_buffer(fading_.indices);
  } else {
    retire([this, v = fading_.vertices, i = fading_.indices]() mutable {
      recycle_world_buffer(v, false);
      recycle_world_buffer(i, true);
    });
    evict_world_textures();
  }
  fading_.vertices = {};
  fading_.indices = {};
}


}  // namespace carview
