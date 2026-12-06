#include "world/stream.h"

#include "world/road_follow.h"
#include "world/world_anim.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>

namespace world {

float placeholder_grip(Surface s) {
  switch (s) {
    case Surface::kRoad: return 1.0f;
    case Surface::kTerrain: return 0.75f;
    case Surface::kWater: return 0.5f;
    case Surface::kOther: return 0.9f;
    case Surface::kProp: return 0.9f;
  }
  return 1.0f;
}

namespace {

// Uses exact .fiz collision first, falling back to visual terrain ground only
// where the .fiz strip terminates (e.g. off-strip dirt yard east of Bugatti barn).
class FallbackGround final : public drive::Ground {
 public:
  FallbackGround(const drive::MeshGround* primary, std::unique_ptr<drive::MeshGround> fallback,
                 std::vector<uint8_t> unsafe_surfaces = {})
      : primary_(primary), fallback_(std::move(fallback)), unsafe_surfaces_(std::move(unsafe_surfaces)) {}

  const drive::Ground* primary_collision_ground() const override { return primary_; }
  bool is_unsafe_surface(int surface) const override {
    return surface >= 0 && size_t(surface) < unsafe_surfaces_.size() && unsafe_surfaces_[size_t(surface)] != 0;
  }

  bool raycast(const drive::Vec3& origin, const drive::Vec3& dir, double max_distance, drive::Hit& hit) const override {
    if (primary_ && primary_->raycast(origin, dir, max_distance, hit)) return true;
    // Only fall back for downward wheel/ground probes, never horizontal wall rays.
    if (fallback_ && dir.y < -0.5 && fallback_->raycast(origin, dir, max_distance, hit)) {
      if (hit.surface < 0) hit.surface = 1;  // Dirt
      return true;
    }
    return false;
  }
  void sphere_contacts(const drive::Vec3& inside, const drive::SphereQuery* spheres, int n,
                       drive::SphereHit* hits) const override {
    if (primary_) {
      primary_->sphere_contacts(inside, spheres, n, hits);
    } else {
      for (int i = 0; i < n; ++i) hits[i] = {};
    }
    if (!fallback_ || n <= 0) return;
    if (primary_) {
      for (int i = 0; i < n; ++i) {
        if (hits[i].depth > 0.0) return;
      }
      drive::Hit gh;
      if (primary_->raycast({inside.x, inside.y + 2.5, inside.z}, {0.0, -1.0, 0.0}, 12.0, gh)) {
        return;
      }
    }
    constexpr int kStackCap = 32;
    drive::SphereQuery stack_q[kStackCap];
    int stack_idx[kStackCap];
    drive::SphereHit stack_h[kStackCap];
    std::vector<drive::SphereQuery> heap_q;
    std::vector<int> heap_idx;
    std::vector<drive::SphereHit> heap_h;
    int missed = 0;
    for (int i = 0; i < n; ++i) {
      if (hits[i].depth <= 0.0) ++missed;
    }
    if (missed > 0) {
      drive::SphereQuery* mq = stack_q;
      int* mi = stack_idx;
      drive::SphereHit* mh = stack_h;
      if (missed > kStackCap) {
        heap_q.resize(size_t(missed));
        heap_idx.resize(size_t(missed));
        heap_h.resize(size_t(missed));
        mq = heap_q.data();
        mi = heap_idx.data();
        mh = heap_h.data();
      }
      int k = 0;
      for (int i = 0; i < n; ++i) {
        if (hits[i].depth <= 0.0) {
          mq[k] = spheres[i];
          mi[k] = i;
          ++k;
        }
      }
      fallback_->sphere_contacts(inside, mq, missed, mh);
      for (int j = 0; j < missed; ++j) {
        // Off-strip fallback only provides floor-like ground support, never horizontal invisible walls.
        if (mh[j].depth > 0.0 && mh[j].normal.y >= 0.5) {
          if (mh[j].surface < 0) mh[j].surface = 1;  // Dirt
          hits[mi[j]] = mh[j];
        }
      }
    }
  }

 private:
  const drive::MeshGround* primary_ = nullptr;
  std::unique_ptr<drive::MeshGround> fallback_;
  std::vector<uint8_t> unsafe_surfaces_;
};

bool is_unsafe_spawn_surface(const drive::Ground* ground, const drive::Hit& h) {
  if (h.tyre.is_hand_of_god) return true;
  if (h.surface == kSurfaceInvisible || h.surface == kSurfaceCameraCollision) return true;
  if (ground && ground->is_unsafe_surface(h.surface)) return true;
  return false;
}

bool drop(const Streamer& streamer, Spawn& s) {
  const drive::Ground* ground = &streamer.ground();
  const drive::Ground* primary = ground->primary_collision_ground();
  const drive::Ground& query_ground = (streamer.uses_collision() && primary) ? *primary : *ground;
  auto is_valid_surface = [&](const drive::Hit& h, double hy) -> bool {
    return h.normal.y >= 0.85 && hy > -45.5 && !is_unsafe_spawn_surface(ground, h);
  };
  double probe_y = s.position[1] + 2.0;
  double best_y = 0.0;
  bool found = false;
  for (int step = 0; step < 5; ++step) {
    drive::Hit h;
    if (!query_ground.raycast({s.position[0], probe_y, s.position[2]}, {0, -1, 0}, 30.0, h)) break;
    const double hy = probe_y - h.distance;
    if (is_valid_surface(h, hy)) {
      best_y = hy;
      found = true;
    }
    probe_y = hy - 1.5;
  }
  if (found) {
    s.position[1] = best_y + 0.02;
    return true;
  }
  // High-to-low fallback (y + 60.0 down 120.0 m) so saved coordinates from
  // ColoradoDirt (up to ~14 m below base Colorado) snap UP onto Colorado ground.
  const double floor_y = s.position[1] - 60.0;
  probe_y = s.position[1] + 60.0;
  double best_diff = 1e30;
  for (int step = 0; step < 6; ++step) {
    const double rem = probe_y - floor_y;
    if (rem <= 0.25) break;
    drive::Hit h;
    if (!query_ground.raycast({s.position[0], probe_y, s.position[2]}, {0, -1, 0}, rem, h)) break;
    const double hy = probe_y - h.distance;
    if (is_valid_surface(h, hy)) {
      const double diff = std::fabs(hy - s.position[1]);
      if (!found || diff < best_diff) {
        best_y = hy;
        best_diff = diff;
        found = true;
      }
    }
    probe_y = hy - 1.5;
  }
  if (found) {
    s.position[1] = best_y + 0.02;
    return true;
  }
  if (!streamer.uses_collision()) {
    double y = 0;
    if (ground_height(query_ground, s.position[0], s.position[2], s.position[1] + 2, y)) {
      s.position[1] = y + 0.02;
      return true;
    }
  }
  return false;
}

}  // namespace

std::unique_ptr<drive::Ground> make_fallback_ground_for_test(const drive::MeshGround* primary,
                                                             std::unique_ptr<drive::MeshGround> fallback) {
  return std::make_unique<FallbackGround>(primary, std::move(fallback));
}

bool choose_spawn(const Streamer& streamer, const double* given, const double* near, const double* prefer_heading,
                  Spawn& out, const char** how) {
  out = Spawn{};
  if (given) {
    out.position = {given[0], given[1], given[2]};
    out.heading = given[3];
    if (how) *how = "given";
    if (drop(streamer, out) || !streamer.uses_collision()) return true;
    // Given coordinate has no valid walkable .fiz ground (e.g. Rally-saved or
    // out-of-bounds coordinate): fall back to nearest road triangle, else kSpawn.
    Spawn fallback{};
    if (find_spawn(streamer.mesh(), given[0], given[2], fallback, prefer_heading) && drop(streamer, fallback)) {
      out = fallback;
      if (how) *how = "given fallback (nearest road)";
      return true;
    }
    out.position = {kSpawnX, kSpawnY, kSpawnZ};
    out.heading = spawn_heading();
    drop(streamer, out);
    if (how) *how = "given fallback (measured)";
    return true;
  } else if (near || !streamer.uses_collision()) {
    const double x = near ? near[0] : kDumpCameraX, z = near ? near[1] : kDumpCameraZ;
    if (!find_spawn(streamer.mesh(), x, z, out, prefer_heading)) return false;
    if (how) *how = "nearest road triangle (stand-in)";
  } else {
    out.position = {kSpawnX, kSpawnY, kSpawnZ};
    out.heading = spawn_heading();
    if (how) *how = "measured (COLLISION.md)";
  }
  drop(streamer, out);
  return true;
}

bool recover(const Streamer& streamer, drive::Vehicle& vehicle, Spawn* where) {
  const drive::Vec3 at = vehicle.position();
  const drive::Vec3 fwd = drive::rotate(vehicle.orientation(), {0, 0, 1});
  const double heading = std::atan2(fwd.x, fwd.z);
  Spawn s;
  if (!find_spawn(streamer.mesh(), at.x, at.z, s, &heading)) return false;
  drop(streamer, s);
  // Facing a wall within 10 m (a dead end): turn around.
  const drive::Vec3 p{s.position[0], s.position[1], s.position[2]};
  if (wall_between(streamer.ground(), p, p.x + 10 * std::sin(s.heading), p.z + 10 * std::cos(s.heading)))
    s.heading = std::remainder(s.heading + 3.14159265358979323846, 2 * 3.14159265358979323846);
  vehicle.place({s.position[0], s.position[1] + 0.03, s.position[2]}, s.heading);
  if (where) *where = s;
  return true;
}

bool resolve_fast_travel_spawn(const drive::Ground& ground, const Mesh* mesh, double& x, double& y, double& z,
                               bool has_hint_y, double hint_y) {
  // When .fiz primary collision is active, query primary_ directly so non-.fiz
  // visual fallback surfaces (out-of-bounds mountain ledges, roofs) never pass.
  const drive::Ground* primary = ground.primary_collision_ground();
  const drive::Ground& query_ground = primary ? *primary : ground;
  auto is_valid_surface = [&](const drive::Hit& h, double hy) -> bool {
    return h.normal.y >= 0.90 && hy > -45.5 && !is_unsafe_spawn_surface(&ground, h);
  };
  auto find_ground_y = [&](double px, double pz, bool& open_sky, double& out_y) -> bool {
    open_sky = false;
    drive::Hit top_hit;
    const bool got_top = query_ground.raycast({px, 2000.0, pz}, {0, -1, 0}, 4000.0, top_hit);
    const double y_top = got_top ? (2000.0 - top_hit.distance) : 0.0;

    if (has_hint_y) {
      double probe_y = hint_y + 3.0;
      double best_y = 0.0;
      bool found_hint = false;
      for (int step = 0; step < 4; ++step) {
        drive::Hit h;
        const double rem = probe_y - (hint_y - 17.0);
        if (rem <= 0.25 || !query_ground.raycast({px, probe_y, pz}, {0, -1, 0}, rem, h)) break;
        const double hy = probe_y - h.distance;
        if (is_valid_surface(h, hy)) {
          best_y = hy;
          found_hint = true;
        }
        probe_y = hy - 1.5;
      }
      if (found_hint) {
        out_y = best_y;
        open_sky = !got_top || std::fabs(y_top - out_y) <= 1.0;
        return true;
      }
    }
    if (!got_top) return false;
    double best_y = y_top;
    bool best_valid = is_valid_surface(top_hit, y_top);
    // Step beneath overhead canopy/sign/arch roofs (and skip Hand-of-God / water planes)
    // to find a real flat drivable ground surface below.
    double probe_y = y_top - 1.5;
    for (int step = 0; step < 6; ++step) {
      drive::Hit below;
      if (!query_ground.raycast({px, probe_y, pz}, {0, -1, 0}, 60.0, below)) break;
      const double by = probe_y - below.distance;
      if (is_valid_surface(below, by)) {
        best_y = by;
        best_valid = true;
      }
      probe_y = by - 1.5;
    }
    if (!best_valid) return false;
    out_y = best_y;
    open_sky = std::fabs(y_top - best_y) <= 1.0;
    return true;
  };

  auto has_clearance = [&](double px, double py, double pz) -> bool {
    // Reject low ceilings / arch bases (< 2.8 m vertical headroom).
    drive::Hit up;
    if (query_ground.raycast({px, py + 0.35, pz}, {0, 1, 0}, 2.8, up)) return false;
    // Reject enclosing walls/pillars/barriers within 3.0 m horizontally at bumper & cabin heights.
    constexpr double kPi = 3.14159265358979323846;
    for (double hy : {0.65, 1.35}) {
      for (int i = 0; i < 8; ++i) {
        const double a = i * (kPi * 0.25);
        drive::Hit side;
        if (query_ground.raycast({px, py + hy, pz}, {std::sin(a), 0, std::cos(a)}, 3.0, side) &&
            std::fabs(side.normal.y) < 0.70) {
          return false;
        }
      }
    }
    return true;
  };

  // First check the exact requested point: if unobstructed with open sky (or valid headroom under
  // a high festival banner arch), keep the authored coordinates untouched.
  double y0 = 0.0;
  bool sky0 = false;
  if (find_ground_y(x, z, sky0, y0) && has_clearance(x, y0, z)) {
    y = y0;
    return true;
  }

  // Otherwise search expanding rings for the closest unobstructed open-sky spot (preferring spots
  // near hint_y when known so we don't jump onto a raised embankment).
  constexpr double kPi = 3.14159265358979323846;
  bool found = false;
  double best_score = 1e30;
  double best_x = x, best_y = y, best_z = z;
  for (double r : {4.0, 7.0, 10.0, 13.0, 16.0, 20.0, 25.0}) {
    for (int i = 0; i < 16; ++i) {
      const double a = i * (2.0 * kPi / 16.0);
      const double px = x + r * std::sin(a);
      const double pz = z + r * std::cos(a);
      double py = 0.0;
      bool sky = false;
      if (!find_ground_y(px, pz, sky, py)) continue;
      if (has_hint_y && std::fabs(py - hint_y) > 4.5) continue;
      if (!has_clearance(px, py, pz)) continue;
      const double score = r + (sky ? 0.0 : 5.0) + (has_hint_y ? 0.5 * std::fabs(py - hint_y) : 0.0);
      if (score < best_score) {
        best_score = score;
        best_x = px;
        best_y = py;
        best_z = pz;
        found = true;
      }
    }
    if (found) break;
  }
  if (found) {
    x = best_x;
    y = best_y;
    z = best_z;
    return true;
  }

  // Fallback: nearest road triangle from mesh, verified against valid .fiz ground and clearance.
  if (mesh) {
    Spawn fsp;
    if (find_spawn(*mesh, x, z, fsp) && find_ground_y(fsp.position[0], fsp.position[2], sky0, y0) &&
        has_clearance(fsp.position[0], y0, fsp.position[2])) {
      x = fsp.position[0];
      y = y0;
      z = fsp.position[2];
      return true;
    }
  }
  return false;
}


Streamer::Streamer(World& world, GatherOptions options, double regather_distance, Collision* collision,
                   double collision_radius)
    : world_(world),
      options_(options),
      regather_(regather_distance),
      collision_(collision),
      collision_radius_(collision_radius) {}

Streamer::~Streamer() {
  if (job_.valid()) job_.wait();
  if (drop_.valid()) drop_.wait();
  if (composite_ground_) AnimatedWorldSystem::clear_last_ground(composite_ground_.get());
  if (ground_) AnimatedWorldSystem::clear_last_ground(ground_.get());
}

void Streamer::set_native_cache(fh1::NativeCache* cache) {
  if (job_.valid()) job_.wait();
  if (drop_.valid()) drop_.wait();
  native_cache_ = cache;
  native_cache_writer_ = cache ? std::make_unique<fh1::AsyncNativeCacheWriter>(*cache) : nullptr;
}

std::unique_ptr<Streamer::Gathered> Streamer::gather_now(double x, double z) const {
  const auto t0 = std::chrono::steady_clock::now();
  auto g = std::make_unique<Gathered>();
  g->x = x;
  g->z = z;
  if (!world_.gather(x, z, options_, g->mesh, &g->stats, &g->error)) return g;
  std::vector<std::array<float, 3>> positions;
  std::vector<float> grip;
  std::vector<uint8_t> surface;
  if (collision_) {
    // The ground: the collision's core triangles the car collides with.
    if (!collision_->gather(x, z, collision_radius_, g->collision, &g->error)) return g;
    const auto& cm = g->collision;
    positions.reserve(cm.positions.size());
    for (size_t t = 0; t < cm.triangles(); ++t) {
      if (!Collision::collides(cm, t)) continue;
      positions.push_back(cm.positions[t * 3]);
      positions.push_back(cm.positions[t * 3 + 1]);
      positions.push_back(cm.positions[t * 3 + 2]);
      grip.push_back(collision_->grip(cm.surface[t]));
      surface.push_back(cm.surface[t]);
      g->ground_source.push_back(uint32_t(t));
    }
  } else {
    // Without collision: the world-space triangles world::ground_object keeps.
    const auto& mesh = g->mesh;
    positions.reserve(mesh.positions.size());
    grip.reserve(mesh.triangles());
    for (size_t t = 0; t < mesh.triangles(); ++t) {
      if (!mesh.ground[t]) continue;
      positions.push_back(mesh.positions[t * 3]);
      positions.push_back(mesh.positions[t * 3 + 1]);
      positions.push_back(mesh.positions[t * 3 + 2]);
      grip.push_back(placeholder_grip(mesh.surface[t]));
    }
  }
  if (collision_) {
    // Consult local SHNC0001 NativeCache for pre-built SIMD BVH4 collision before rebuilding.
    if (native_cache_ && !positions.empty()) {
      uint64_t fp = fh1::native_cache_hash64(
          std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(positions.data()),
                                   positions.size() * sizeof(std::array<float, 3>)));
      fp = fh1::native_cache_hash64(
          std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(grip.data()),
                                   grip.size() * sizeof(float)),
          fp);
      if (!surface.empty()) {
        fp = fh1::native_cache_hash64(
            std::span<const uint8_t>(surface.data(), surface.size()), fp);
      }
      char kbuf[64];
      std::snprintf(kbuf, sizeof(kbuf), "stream_bvh4_%d_%d",
                    static_cast<int>(std::floor(x / 64.0)),
                    static_cast<int>(std::floor(z / 64.0)));
      const std::string key(kbuf);
      std::vector<uint8_t> cached;
      if (native_cache_->get(fh1::NativeCacheKind::kCollisionBvh4, key, fp, cached)) {
        g->ground = drive::MeshGround::deserialize_bvh4(cached);
      }
      if (!g->ground) {
        g->ground = std::make_unique<drive::MeshGround>(std::move(positions), std::move(grip), std::move(surface));
        auto blob = std::make_shared<std::vector<uint8_t>>(g->ground->serialize_bvh4());
        if (native_cache_writer_) {
          native_cache_writer_->enqueue(
              fh1::NativeCacheKind::kCollisionBvh4, key, fp,
              [blob]() mutable { return std::move(*blob); });
        } else {
          native_cache_->put(fh1::NativeCacheKind::kCollisionBvh4, key, fp, *blob);
        }
      }
    } else {
      g->ground = std::make_unique<drive::MeshGround>(std::move(positions), std::move(grip), std::move(surface));
    }
    std::vector<drive::SurfaceTyre> tyres;
    const size_t n_surf = std::max(collision_->surfaces().size(), collision_->surface_extras().surfaces.size());
    tyres.reserve(n_surf);
    std::vector<uint8_t> unsafe_surfaces(n_surf, 0);
    for (size_t i = 0; i < n_surf; ++i) {
      tyres.push_back(collision_->surface_tyre(int(i)));
      if (i == kSurfaceInvisible || i == kSurfaceCameraCollision) {
        unsafe_surfaces[i] = 1;
        continue;
      }
      std::string nm = collision_->surface_name(int(i));
      std::transform(nm.begin(), nm.end(), nm.begin(), [](unsigned char c) { return char(std::tolower(c)); });
      if (nm.empty() || nm == "none" || nm.find("water") != std::string::npos ||
          nm.find("river") != std::string::npos || nm.find("lake") != std::string::npos ||
          nm.find("puddle") != std::string::npos || nm.find("handofgod") != std::string::npos ||
          nm.find("invisible") != std::string::npos || nm.find("camera") != std::string::npos) {
        unsafe_surfaces[i] = 1;
      }
    }
    g->ground->set_surface_tyres(tyres);
    // Build a visual terrain fallback for off-strip .fiz edge aprons (e.g. Bugatti barn east).
    std::vector<std::array<float, 3>> fb_pos;
    std::vector<float> fb_grip;
    std::vector<uint8_t> fb_surf;
    const auto& mesh = g->mesh;
    for (size_t t = 0; t < mesh.triangles(); ++t) {
      if (!mesh.ground[t]) continue;
      fb_pos.push_back(mesh.positions[t * 3]);
      fb_pos.push_back(mesh.positions[t * 3 + 1]);
      fb_pos.push_back(mesh.positions[t * 3 + 2]);
      fb_grip.push_back(placeholder_grip(mesh.surface[t]));
      fb_surf.push_back(mesh.surface[t] == Surface::kRoad ? uint8_t(0) : uint8_t(1));
    }
    std::unique_ptr<drive::MeshGround> fallback;
    if (!fb_pos.empty()) {
      if (native_cache_) {
        uint64_t ffp = fh1::native_cache_hash64(
            std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(fb_pos.data()),
                                     fb_pos.size() * sizeof(std::array<float, 3>)));
        ffp = fh1::native_cache_hash64(
            std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(fb_grip.data()),
                                     fb_grip.size() * sizeof(float)),
            ffp);
        ffp = fh1::native_cache_hash64(
            std::span<const uint8_t>(fb_surf.data(), fb_surf.size()), ffp);
        char fkbuf[64];
        std::snprintf(fkbuf, sizeof(fkbuf), "stream_fb_bvh4_%d_%d",
                      static_cast<int>(std::floor(x / 64.0)),
                      static_cast<int>(std::floor(z / 64.0)));
        const std::string fkey(fkbuf);
        std::vector<uint8_t> fcached;
        if (native_cache_->get(fh1::NativeCacheKind::kCollisionBvh4, fkey, ffp, fcached)) {
          fallback = drive::MeshGround::deserialize_bvh4(fcached);
        }
        if (!fallback) {
          fallback = std::make_unique<drive::MeshGround>(std::move(fb_pos), std::move(fb_grip), std::move(fb_surf));
          auto fblob = std::make_shared<std::vector<uint8_t>>(fallback->serialize_bvh4());
          if (native_cache_writer_) {
            native_cache_writer_->enqueue(
                fh1::NativeCacheKind::kCollisionBvh4, fkey, ffp,
                [fblob]() mutable { return std::move(*fblob); });
          } else {
            native_cache_->put(fh1::NativeCacheKind::kCollisionBvh4, fkey, ffp, *fblob);
          }
        }
      } else {
        fallback = std::make_unique<drive::MeshGround>(std::move(fb_pos), std::move(fb_grip), std::move(fb_surf));
      }
      if (fallback) fallback->set_surface_tyres(std::move(tyres));
    }
    g->composite_ground =
        std::make_unique<FallbackGround>(g->ground.get(), std::move(fallback), std::move(unsafe_surfaces));
  } else {
    g->ground = std::make_unique<drive::MeshGround>(std::move(positions), std::move(grip), std::move(surface));
  }
  if (prepare_) g->prepared = prepare_(g->mesh, x, z);
  g->raw_triangles = g->mesh.triangles();
  g->raw_materials = g->mesh.materials.size();
  if (compact_after_prepare_ && prepare_) {
    const size_t tris = g->mesh.triangles();
    size_t road_tris = 0;
    for (size_t t = 0; t < tris; ++t) {
      if (g->mesh.surface[t] == Surface::kRoad) ++road_tris;
    }
    std::vector<std::array<float, 3>> road_pos;
    std::vector<Surface> road_surf;
    road_pos.reserve(road_tris * 3);
    road_surf.reserve(road_tris);
    for (size_t t = 0; t < tris; ++t) {
      if (g->mesh.surface[t] != Surface::kRoad) continue;
      road_pos.push_back(g->mesh.positions[t * 3]);
      road_pos.push_back(g->mesh.positions[t * 3 + 1]);
      road_pos.push_back(g->mesh.positions[t * 3 + 2]);
      road_surf.push_back(Surface::kRoad);
    }
    g->mesh.positions.swap(road_pos);
    g->mesh.surface.swap(road_surf);
    std::vector<uint32_t>().swap(g->mesh.model);
    std::vector<uint8_t>().swap(g->mesh.ground);
    std::vector<std::array<float, 3>>().swap(g->mesh.normals);
    std::vector<std::array<float, 2>>().swap(g->mesh.uv0);
    std::vector<std::array<float, 2>>().swap(g->mesh.uv1);
    std::vector<std::array<float, 2>>().swap(g->mesh.uv2);
    std::vector<std::array<uint8_t, 4>>().swap(g->mesh.colours);
    std::vector<uint32_t>().swap(g->mesh.material);
    std::vector<std::array<float, 3>>().swap(g->mesh.instance);
    std::vector<MeshMaterial>().swap(g->mesh.materials);
    std::vector<WorldGlow>().swap(g->mesh.world_glows);
  }
  g->seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
  g->ok = true;
  return g;
}

void Streamer::set_options(const GatherOptions& options) {
  if (job_.valid()) (void)job_.get();
  options_ = options;
  pending_hidden_ = options.hidden;
  pending_hidden_positions_ = options.hidden_positions;
  has_pending_hidden_positions_ = false;
  preload_active_ = false;
  force_ = true;
}

bool Streamer::preload_async(double x, double z) {
  if (!async_ || gathers_ == 0) return false;
  preload_active_ = true;
  preload_x_ = x;
  preload_z_ = z;
  if (std::hypot(x - target_x(), z - target_z()) <= regather_) return true;
  if (job_.valid()) return true;
  if (force_) options_.hidden = pending_hidden_, force_ = false;
  if (has_pending_hidden_positions_) {
    options_.hidden_positions = pending_hidden_positions_;
    has_pending_hidden_positions_ = false;
  }
  job_cx_ = x;
  job_cz_ = z;
  job_ = std::async(std::launch::async, [this, x, z] { return gather_now(x, z); });
  return true;
}

void Streamer::take(Gathered&& g) {
  // Swapped, not moved: `g` leaves with the old gather (the caller frees it).
  if (composite_ground_) AnimatedWorldSystem::clear_last_ground(composite_ground_.get());
  if (ground_) AnimatedWorldSystem::clear_last_ground(ground_.get());
  std::swap(ground_, g.ground);
  std::swap(composite_ground_, g.composite_ground);
  std::swap(mesh_, g.mesh);
  last_mesh_triangles_ = g.raw_triangles ? g.raw_triangles : mesh_.triangles();
  last_mesh_materials_ = g.raw_materials ? g.raw_materials : mesh_.materials.size();
  stats_ = std::move(g.stats);
  std::swap(collision_mesh_, g.collision);
  std::swap(ground_source_, g.ground_source);
  std::swap(prepared_, g.prepared);
  last_seconds_ = g.seconds;
  cx_ = g.x;
  cz_ = g.z;
  job_cx_ = cx_;
  job_cz_ = cz_;
  ++gathers_;
}

void Streamer::release_render_mesh() {
  if (!mesh_.has_render_data()) return;
  // Compact positions + surface down to Surface::kRoad triangles only so
  // find_spawn() / recover() keep working without holding ~180 MB of CPU
  // render vertex attributes after GPU staging.
  const size_t tris = mesh_.triangles();
  size_t road_tris = 0;
  for (size_t t = 0; t < tris; ++t) {
    if (mesh_.surface[t] == Surface::kRoad) ++road_tris;
  }
  std::vector<std::array<float, 3>> road_pos;
  std::vector<Surface> road_surf;
  road_pos.reserve(road_tris * 3);
  road_surf.reserve(road_tris);
  for (size_t t = 0; t < tris; ++t) {
    if (mesh_.surface[t] != Surface::kRoad) continue;
    road_pos.push_back(mesh_.positions[t * 3]);
    road_pos.push_back(mesh_.positions[t * 3 + 1]);
    road_pos.push_back(mesh_.positions[t * 3 + 2]);
    road_surf.push_back(Surface::kRoad);
  }
  mesh_.positions.swap(road_pos);
  mesh_.surface.swap(road_surf);
  std::vector<uint32_t>().swap(mesh_.model);
  std::vector<uint8_t>().swap(mesh_.ground);
  std::vector<std::array<float, 3>>().swap(mesh_.normals);
  std::vector<std::array<float, 2>>().swap(mesh_.uv0);
  std::vector<std::array<float, 2>>().swap(mesh_.uv1);
  std::vector<std::array<float, 2>>().swap(mesh_.uv2);
  std::vector<std::array<uint8_t, 4>>().swap(mesh_.colours);
  std::vector<uint32_t>().swap(mesh_.material);
  std::vector<std::array<float, 3>>().swap(mesh_.instance);
  std::vector<MeshMaterial>().swap(mesh_.materials);
  std::vector<WorldGlow>().swap(mesh_.world_glows);
}

bool Streamer::update(double x, double z, bool* changed, std::string* error) {
  if (changed) *changed = false;
  const double dist = (gathers_ > 0) ? std::hypot(x - cx_, z - cz_) : 0.0;
  // Never let a fast car outrun the loaded collision mesh while an async gather is in flight.
  const double hard_edge = std::max(regather_ + 80.0, collision_radius_ - 140.0);
  const bool must_wait_job = job_.valid() && gathers_ > 0 && dist >= hard_edge;
  // A finished background gather (or one we must wait for before leaving collision): swap it in.
  if (job_.valid() && (must_wait_job || job_.wait_for(std::chrono::seconds(0)) == std::future_status::ready)) {
    auto g = job_.get();
    if (!g->ok) {
      if (error) *error = g->error;
      return false;
    }
    take(std::move(*g));
    // Once the car is within regather_ of the newly swapped centre, any advisory preload hold is satisfied.
    if (preload_active_ && std::hypot(x - cx_, z - cz_) <= regather_) preload_active_ = false;
    // The old gather goes on a thread of its own, off the step.
    if (drop_.valid()) drop_.wait();
    drop_ = std::async(std::launch::async, [old = std::move(g)]() mutable { old.reset(); });
    if (changed) *changed = true;
    return true;
  }
  if (job_.valid()) return true;
  const bool forced = force_ && gathers_ > 0;
  if (force_) options_.hidden = pending_hidden_, force_ = false;
  if (has_pending_hidden_positions_) {
    options_.hidden_positions = pending_hidden_positions_;
    has_pending_hidden_positions_ = false;
  }
  if (preload_active_ && gathers_ > 0) {
    // Safety: always drop an advisory preload hold before the car can leave collision.
    if (dist >= hard_edge) {
      preload_active_ = false;
    } else if (!forced && async_ && std::hypot(preload_x_ - cx_, preload_z_ - cz_) > regather_) {
      job_cx_ = preload_x_;
      job_cz_ = preload_z_;
      const double px = preload_x_, pz = preload_z_;
      job_ = std::async(std::launch::async, [this, px, pz] { return gather_now(px, pz); });
      return true;
    } else if (!forced) {
      // Preloaded target is already resident and the car is safely inside collision.
      return true;
    }
  }
  if (!forced && gathers_ > 0 && dist <= regather_) return true;
  if (async_ && gathers_ > 0) {
    // With set_lead: lead the gather centre ahead along the travel vector so a
    // fast car stays centred inside the new collision bubble when the async
    // gather finishes. Off by default: the centre is the point asked for.
    double gx = x, gz = z;
    if (lead_ && !forced && dist > 50.0) {
      // Strictly cap lead below regather_ (<= 50%) so a car that stops after triggering
      // a regather lands well inside regather_ and never ping-pongs gathers back and forth.
      const double lead = std::min({regather_ * 0.50, 75.0, collision_radius_ * 0.20});
      gx += (x - cx_) / dist * lead;
      gz += (z - cz_) / dist * lead;
    }
    job_cx_ = gx;
    job_cz_ = gz;
    job_ = std::async(std::launch::async, [this, gx, gz] { return gather_now(gx, gz); });
    return true;
  }
  auto g = gather_now(x, z);
  if (!g->ok) {
    if (error) *error = g->error;
    return false;
  }
  take(std::move(*g));
  if (changed) *changed = true;
  return true;
}

}  // namespace world
