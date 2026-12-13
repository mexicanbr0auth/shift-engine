#include "drive_session.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <map>
#include <string>
#include <thread>
#include <unordered_set>
#include <vector>

#include "traffic/scripted.h"
#include "world/road_follow.h"

namespace carview {

const traffic::ScriptedCars* ftc_scripted_cars(const DriveSession& s);
void set_driver_wristband_color(uint32_t rgba);
void spawn_detached_car_part(const void* owner_key, int part_kind, const float car_model_to_world[16],
                             const std::array<float, 3>& part_center_model,
                             const std::array<float, 3>& part_half_extents,
                             const std::array<float, 3>& car_vel, const std::array<float, 3>& car_fwd,
                             const std::array<float, 3>& car_right, const std::array<float, 3>& car_up);
void step_detached_car_parts(const void* owner_key, float dt, const drive::Ground* ground,
                             const float car_model_to_world_now[16], Showroom& showroom);
void clear_detached_car_parts(const void* owner_key);
void sync_rewind_guard(const DriveSession* owner, const DriveWorldHost* host, const std::string& car,
                       double sim_time);

namespace {

// Base offset that keeps the continuous world animation clock past the start
// gantry countdown window in free roam and races alike.
constexpr double kGantryIdle = 11.0;

template <typename AnimT>
bool anim_has_textured_grass(const AnimT& anim) {
  (void)anim;
  if constexpr (requires { anim.has_textured_grass(); }) {
    return anim.has_textured_grass();
  }
  return false;
}

template <typename InstT>
void apply_instance_paint_extras(InstT& inst, const cars::bake::Colour& col) {
  (void)inst;
  (void)col;
  if constexpr (requires { inst.paint_metallic; }) {
    inst.paint_metallic = col.metallic;
  }
  if constexpr (requires { inst.paint_finish; }) {
    inst.paint_finish = col.metallic ? 1 : 0;
  }
  if constexpr (requires { inst.has_stripe; inst.stripe_rgb; }) {
    auto to_lin = [](float v) { return v <= 0.04045f ? v / 12.92f : std::pow((v + 0.055f) / 1.055f, 2.4f); };
    inst.has_stripe = col.has_stripe;
    if (col.has_stripe) {
      inst.stripe_rgb[0] = to_lin(float((col.stripe_rgb >> 16) & 0xFFu) / 255.0f);
      inst.stripe_rgb[1] = to_lin(float((col.stripe_rgb >> 8) & 0xFFu) / 255.0f);
      inst.stripe_rgb[2] = to_lin(float(col.stripe_rgb & 0xFFu) / 255.0f);
    }
  }
}

uint32_t resolve_wristband_rgba(const DriveApp& app) {
  // Canonical Horizon Festival wristband tiers: Yellow, Green, Blue, Pink, Orange, Purple, Gold.
  static constexpr uint32_t kTierRgba[7] = {
      0xFFD628FFu,  // 0 Yellow
      0x4BDC6EFFu,  // 1 Green
      0x0A9BFAFFu,  // 2 Blue
      0xE81C6EFFu,  // 3 Pink
      0xFF9224FFu,  // 4 Orange
      0xC678FFFFu,  // 5 Purple
      0xF6CE4EFFu,  // 6 Gold
  };
  const int tier = std::clamp(app.collected_wristband, 0, 6);
  if (app.have_career_catalog && size_t(tier) < app.career_catalog.wristbands.size()) {
    const uint32_t argb = app.career_catalog.wristbands[size_t(tier)].argb;
    if ((argb & 0x00FFFFFFu) != 0u) {
      const uint32_t r = (argb >> 16) & 0xFFu;
      const uint32_t g = (argb >> 8) & 0xFFu;
      const uint32_t b = argb & 0xFFu;
      return (r << 24) | (g << 16) | (b << 8) | 0xFFu;
    }
  }
  return kTierRgba[size_t(tier)];
}

// Per-car overhead roof probe (35 m upward BVH raycast) so AI/traffic/replay
// vehicles toggle tunnel headlamps based on their own roof occlusion rather
// than mirroring the player's audio tunnel flag across Colorado.
bool is_under_tunnel_roof(const drive::Ground* ground, const drive::Vec3& pos) {
  if (!ground) return false;
  if (!std::isfinite(pos.x) || !std::isfinite(pos.y) || !std::isfinite(pos.z)) return false;
  drive::Hit hit{};
  if (!ground->raycast({pos.x, pos.y + 1.6, pos.z}, {0.0, 1.0, 0.0}, 35.0, hit)) return false;
  return hit.distance >= 0.5 && std::fabs(hit.normal.y) > 0.40;
}

// AI-43: Geometric player tunnel fallback (overhead roof hit within 12 m + horizontal
// enclosing side wall check) so tunnels lacking acoustic trigger overlap still dim
// sky ambient and activate headlamps cleanly.
bool is_player_under_tunnel_roof(const drive::Ground* ground, const drive::Vec3& pos, const drive::Vec3& right) {
  if (!ground) return false;
  if (!std::isfinite(pos.x) || !std::isfinite(pos.y) || !std::isfinite(pos.z)) return false;
  drive::Hit hit{};
  if (!ground->raycast({pos.x, pos.y + 1.6, pos.z}, {0.0, 1.0, 0.0}, 12.0, hit)) return false;
  if (hit.distance < 0.4 || std::fabs(hit.normal.y) < 0.45) return false;
  const drive::Vec3 wall_origin{pos.x, pos.y + 1.2, pos.z};
  drive::Hit wh{};
  const bool wall_r = ground->raycast(wall_origin, right, 16.0, wh) && std::fabs(wh.normal.y) < 0.55;
  const drive::Vec3 left{-right.x, -right.y, -right.z};
  const bool wall_l = ground->raycast(wall_origin, left, 16.0, wh) && std::fabs(wh.normal.y) < 0.55;
  return wall_l || wall_r;
}

// AI-54 & PHY-35: Per-session rewind companion state for finish-cannon celebration
// snapshots and exact per-prop smash timestamps (for exact-time scrub un-smashing).
struct WorldRewindExtraSession {
  std::unordered_map<uint64_t, DriveSession::RaceCelebrationState> celebrations;
  std::unordered_map<uint32_t, double> prop_smash_time;
  std::vector<uint32_t> last_scrub_broken;
  bool has_last_scrub = false;
};

std::unordered_map<const DriveSession*, WorldRewindExtraSession>& world_rewind_extra_map() {
  static std::unordered_map<const DriveSession*, WorldRewindExtraSession> map;
  return map;
}

}  // namespace

void record_smash_rewind_times(const DriveSession* owner, const world::SmashableWorld::RewindSnapshot& snap,
                               double sim_time) {
  if (!owner) return;
  auto& extra = world_rewind_extra_map()[owner];
  for (uint32_t idx : snap.broken_indices) {
    extra.prop_smash_time.try_emplace(idx, sim_time);
  }
}

void DriveSession::poll_async_guest_loads() {
  for (auto it = festival_guest_loads.begin(); it != festival_guest_loads.end();) {
    if (!it->second.valid()) {
      it = festival_guest_loads.erase(it);
      continue;
    }
    if (it->second.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
      ++it;
      continue;
    }
    std::unique_ptr<Showroom> gs = it->second.get();
#ifdef __EMSCRIPTEN__
    if (gs) {
      std::string ge;
      if (!gs->upload(ge)) gs.reset();
    }
#endif
    festival_guests[it->first] = std::move(gs);
    it = festival_guest_loads.erase(it);
  }
}

void DriveSession::request_guest_load_async(const std::string& key, const std::string& media,
                                            const ShowroomOptions& opt, size_t max_cache) {
  if (key.empty() || media.empty()) return;
  if (festival_guests.count(key) || festival_guest_loads.count(key)) return;
#ifdef __ANDROID__
  // Cap guest car models on unified-RAM mobile devices so roaming AI and
  // Autoshow browsing never grow unbounded into lowmemorykiller OOM.
  // Never erase existing entries here: callers may hold raw Showroom* pointers
  // in an in-progress Instance list for the current frame.
  max_cache = std::min<size_t>(max_cache, 6u);
#endif
  if (festival_guests.size() + festival_guest_loads.size() >= max_cache) return;
  if (festival_guest_loads.size() >= 2) return;  // cap concurrent background uploads to prevent CPU contention
  Renderer* r = &host.renderer;
  const std::filesystem::path bake = app.bake_dir;
  const std::filesystem::path root = app.game_root_of();
  const VkImageView env_view = host.showroom.dynamic_env_view();
  const VkSampler env_sampler = host.showroom.dynamic_env_sampler();
  ShowroomOptions local_opt = opt;
  if (local_opt.game_root.empty()) local_opt.game_root = root;
  festival_guest_loads.emplace(
      key, std::async(std::launch::async, [r, bake, root, media, local_opt, env_view, env_sampler]() {
        auto gs = std::make_unique<Showroom>(*r);
        gs->set_guest();
        if (env_view && env_sampler) gs->set_shared_dynamic_env(env_view, env_sampler);
        std::string ge;
        if (!gs->load(bake, media, local_opt, ge)) return std::unique_ptr<Showroom>{};
        gs->load_car_lamps(root, media);
#ifndef __EMSCRIPTEN__
        if (!gs->upload(ge)) return std::unique_ptr<Showroom>{};
#endif
        return gs;
      }));
}

void DriveSession::open_replay_viewer(bool browser_if_empty) {
        if (replay_rec.frame_count() >= 2) {
          if (app.race) {
            const auto rh = app.race->hud_info();
            replay_rec.update_summary(rh.place, rh.cars, rh.best_lap, app.tod_clock.tod_sec);
          }
          replay_viewer.open(replay_rec.snapshot(), true);
        } else if (browser_if_empty) {
          replay_viewer.open_browser(replays_dir);
        } else {
          notice = "NO REPLAY RECORDED YET";
          notice_until = vehicle.time() + 2.5;
        }
}

std::vector<PromoCarCandidate> DriveSession::gather_promo_candidates() {
        std::vector<carview::PromoCarCandidate> cands;
        auto resolve_car_id = [&](int64_t raw_id, const std::string& media) -> int {
          if (raw_id > 0) return int(raw_id);
          if (!media.empty()) {
            if (app.have_career_catalog) {
              if (const auto* spec = app.career_catalog.find_car_by_media(media)) return int(spec->car_id);
            }
            const std::string want = lower_ascii(media);
            for (const auto& [cid, bm] : app.baked_ids) {
              if (lower_ascii(bm) == want) return int(cid);
            }
          }
          return 0;
        };
        auto resolve_display_name = [&](int64_t cid, const std::string& media, const std::string& fallback) -> std::string {
          if (!media.empty()) return carview::car_name(media);
          if (cid > 0) {
            if (auto it = app.baked_ids.find(cid); it != app.baked_ids.end()) return carview::car_name(it->second);
            if (app.have_career_catalog) {
              if (const auto* spec = app.career_catalog.find_car(cid)) return carview::car_name(spec->media_name);
            }
          }
          return fallback;
        };

        const drive::Vec3 pat = vehicle.position();
        const int player_cid = resolve_car_id(info.car_id, app.car);
        if (player_cid > 0) {
          cands.push_back({player_cid, carview::car_name(app.car), {pat.x, pat.y, pat.z}, 2.2, true});
        }
        if (app.race) {
          std::vector<carview::RaceView::OpponentTag> otags;
          app.race->opponent_tags(otags);
          for (const auto& ot : otags) {
            const int cid = resolve_car_id(ot.car_id, ot.car_media);
            if (cid <= 0) continue;
            const std::string cname =
                !ot.car_name.empty() ? ot.car_name : resolve_display_name(cid, ot.car_media, ot.name);
            cands.push_back({cid, cname, {ot.x, ot.y, ot.z}, 2.2, false});
          }
        }
        if (traffic && traffic->cars()) {
          for (const auto& tc : *traffic->cars()) {
            if (tc.model <= 0) continue;
            const std::string tname = resolve_display_name(tc.model, {}, "TRAFFIC CAR");
            cands.push_back({int(tc.model), tname, {tc.position.x, tc.position.y, tc.position.z}, 2.2, false});
          }
        }
        if (festival_mgr) {
          for (const auto& fc : festival_mgr->cars()) {
            const int cid = resolve_car_id(fc.spec.car_id, fc.spec.car_media);
            if (cid <= 0) continue;
            const std::string fname = resolve_display_name(cid, fc.spec.car_media, fc.spec.driver_name);
            cands.push_back({cid, fname, {fc.position.x, fc.position.y, fc.position.z}, 2.2, false});
          }
        }
        return cands;
}

void DriveSession::place_world() {
        if (!host.streamer) return;
        // Invalidate dynamic reflection cubemap on world switch, hub exit/entry, fast travel
        // / teleport, or large TOD jump (> 1800 s) so reflections never stay stale.
        {
          static const DriveWorldHost* s_env_host = nullptr;
          static std::filesystem::path s_env_world_dir;
          static bool s_env_in_hub = false;
          static drive::Vec3 s_env_pos{};
          static double s_env_tod_sec = -1.0;
          const drive::Vec3 cur_pos = vehicle.position();
          const bool in_hub = (host.room_world != HubRoom::kNone) || host.showroom.hub_room_active();
          const double cur_tod = app.tod_clock.tod_sec;
          if (s_env_host != &host) {
            s_env_host = &host;
            s_env_world_dir = app.world_dir;
            s_env_in_hub = in_hub;
            s_env_pos = cur_pos;
            s_env_tod_sec = cur_tod;
            host.showroom.invalidate_dyn_env();
          } else {
            const bool world_switched = (s_env_world_dir != app.world_dir);
            const bool hub_toggled = (s_env_in_hub != in_hub);
            const double dx = cur_pos.x - s_env_pos.x;
            const double dy = cur_pos.y - s_env_pos.y;
            const double dz = cur_pos.z - s_env_pos.z;
            const bool teleported = (dx * dx + dy * dy + dz * dz) > (50.0 * 50.0);
            double dtod = (s_env_tod_sec >= 0.0) ? std::fabs(cur_tod - s_env_tod_sec) : 0.0;
            if (dtod > 43200.0) dtod = 86400.0 - dtod;
            const bool tod_jumped = dtod > 1800.0;
            if (world_switched || hub_toggled || teleported || tod_jumped) {
              host.showroom.invalidate_dyn_env();
            }
            s_env_world_dir = app.world_dir;
            s_env_in_hub = in_hub;
            s_env_pos = cur_pos;
            s_env_tod_sec = cur_tod;
          }
        }
        float m[16];
        scenery_transform(info, vehicle, host.showroom.world_origin_x(), host.showroom.world_origin_z(), m);
        host.showroom.set_world_transform(m);
        if (host.room_world != HubRoom::kNone) {
          host.showroom.set_instances({});
          return;
        }
        // AI-42: Freeze simulation-driven visual dt (wheels, debris, blinkers, anim clock)
        // whenever simulation is paused (Pause/Map/Photo/Hub/Rewind/Replay-paused),
        // EXCEPT during active in-engine cutscenes so crowds, flags, windmills, and
        // released cutscene cars stay alive on screen.
        const bool in_engine_cutscene =
            (app.campaign.cutscenes().active() || race_cuts.active()) &&
            !menu.open && !map_open && !photo_mode.active() && !app.fmv_player.active() && !loading_screen.active();
        const bool sim_paused_now =
            (was_sim_paused && !in_engine_cutscene) || menu.open || map_open || photo_mode.active() ||
            rewind_buf.is_rewinding() || rewind_buf.is_paused_at_keyframe() ||
            (replay_viewer.active() && replay_viewer.paused()) ||
            host.showroom.hub_room_active();
        const double sim_visual_dt = sim_paused_now ? 0.0 : std::max(0.0, tod_frame_dt);
        const float sim_visual_dt_f = float(std::clamp(sim_visual_dt, 0.0, 0.25));
        const bool barn_hide_ai = app.campaign.barn_discovery_active() || app.campaign.cutscene_hides_all_cars();
        poll_async_guest_loads();
        if (traffic && !barn_hide_ai) traffic->place(info, vehicle);
        else host.showroom.set_instances({});
        // A remote peer is a visual free-roam instance. It shares the loaded
        // showroom model for this first prototype, so no extra model upload or
        // per-frame allocation is needed. The protocol intentionally does not
        // claim synchronized physics or collision authority.
        if (netplay_session && !app.race && !replay_viewer.active() && !barn_hide_ai) {
          using NetClock = std::chrono::steady_clock;
          const uint64_t now_us = uint64_t(std::chrono::duration_cast<std::chrono::microseconds>(
              NetClock::now().time_since_epoch()).count());
          if (netplay_have_remote && netplay_states.fresh(now_us)) {
            float pm[16], gm[16];
            drive::model_to_world(info, vehicle, pm);
            const drive::Quat q{0.0, std::sin(double(netplay_remote.heading) * 0.5), 0.0,
                                std::cos(double(netplay_remote.heading) * 0.5)};
            drive::model_to_world(info, q, {double(netplay_remote.x), double(netplay_remote.y), double(netplay_remote.z)}, gm);
            double p[16], g[16];
            for (int i = 0; i < 16; ++i) p[i] = pm[i], g[i] = gm[i];
            const double a=p[0], b=p[4], c=p[8], d=p[1], e=p[5], f=p[9], h=p[2], j=p[6], k=p[10];
            const double det=a*(e*k-f*j)-b*(d*k-f*h)+c*(d*j-e*h);
            const double r=std::fabs(det)>1e-12 ? 1.0/det : 0.0;
            const double inv[9]={(e*k-f*j)*r,(c*j-b*k)*r,(b*f-c*e)*r,
                                 (f*h-d*k)*r,(a*k-c*h)*r,(c*d-a*f)*r,
                                 (d*j-e*h)*r,(b*h-a*j)*r,(a*e-b*d)*r};
            double world_to_player[16]{};
            for (int row=0; row<3; ++row) for (int col=0; col<3; ++col) world_to_player[col*4+row]=inv[row*3+col];
            for (int row=0; row<3; ++row)
              world_to_player[12+row]=-(inv[row*3]*p[12]+inv[row*3+1]*p[13]+inv[row*3+2]*p[14]);
            world_to_player[15]=1.0;
            Showroom::Instance peer{};
            peer.car=&host.showroom;
            for (int col=0; col<4; ++col) for (int row=0; row<4; ++row) {
              double v=0.0;
              for (int z=0; z<4; ++z) v+=world_to_player[z*4+row]*g[col*4+z];
              peer.model[col*4+row]=float(v);
            }
            host.showroom.add_instances({peer});
          }
        }
        if (replay_viewer.active() && replay_viewer.current_cars().size() > 1) {
          // Multi-car Replay: player (slot 0) stays on host.showroom; place every recorded
          // opponent/traffic car (slot > 0) onto its own guest Showroom in player-local space.
          host.showroom.set_instances({});
          float pm[16];
          drive::model_to_world(info, vehicle, pm);
          double pmd[16];
          for (int i = 0; i < 16; ++i) pmd[i] = pm[i];
          const double a = pmd[0], b = pmd[4], c = pmd[8], d = pmd[1], e = pmd[5], f = pmd[9], g = pmd[2], h = pmd[6], k = pmd[10];
          const double det = a * (e * k - f * h) - b * (d * k - f * g) + c * (d * h - e * g);
          const double id = det != 0.0 ? 1.0 / det : 0.0;
          const double inv[9] = {(e * k - f * h) * id, (c * h - b * k) * id, (b * f - c * e) * id,
                                 (f * g - d * k) * id, (a * k - c * g) * id, (c * d - a * f) * id,
                                 (d * h - e * g) * id, (b * g - a * h) * id, (a * e - b * d) * id};
          double world_to_player[16]{};
          for (int r = 0; r < 3; ++r)
            for (int col = 0; col < 3; ++col) world_to_player[col * 4 + r] = inv[r * 3 + col];
          for (int r = 0; r < 3; ++r)
            world_to_player[12 + r] = -(inv[r * 3 + 0] * pmd[12] + inv[r * 3 + 1] * pmd[13] + inv[r * 3 + 2] * pmd[14]);
          world_to_player[15] = 1.0;

          std::vector<Showroom::Instance> rmore;
          const uint32_t focus_slot = replay_viewer.focus_slot();
          const bool hide_focus_bumper = replay_viewer.camera_mode() == ReplayCameraMode::kBumper;
          const bool tod_night_lamps = drive::CarLampState::tod_requests_headlamps(app.tod_clock.tod_sec);
          const auto& all_rcars = replay_viewer.current_cars();
          // Process the focused car first so it gets priority for the 1-per-frame guest upload budget.
          std::vector<size_t> order;
          order.reserve(all_rcars.size());
          for (size_t idx = 0; idx < all_rcars.size(); ++idx) {
            if (all_rcars[idx].slot == focus_slot) order.push_back(idx);
          }
          for (size_t idx = 0; idx < all_rcars.size(); ++idx) {
            if (all_rcars[idx].slot != focus_slot) order.push_back(idx);
          }
          int uploads_this_frame = 0;
          constexpr float kTwoPi = 6.28318530717958647692f;
          std::unordered_set<Showroom*> claimed_guests;
          for (size_t idx : order) {
            const auto& rc = all_rcars[idx];
            // Slot 0 is always rendered by host.showroom (player car).
            if (rc.slot == 0u) continue;
            if (hide_focus_bumper && rc.slot == focus_slot) continue;
            const auto* cinfo = replay_viewer.recording().find_car_info(rc.slot);
            std::string media;
            if (cinfo && !cinfo->car_media.empty()) {
              media = cinfo->car_media;
            } else if (cinfo && cinfo->car_id > 0) {
              if (auto bit = app.baked_ids.find(cinfo->car_id); bit != app.baked_ids.end()) {
                media = bit->second;
              } else if (app.have_career_catalog) {
                if (const auto* sp = app.career_catalog.find_car(cinfo->car_id)) media = sp->media_name;
              }
            }
            if (media.empty()) {
              // Last-resort fallback: prefer a baked non-player model if available, else player model.
              for (const auto& bc : app.baked_cars) {
                if (lower_ascii(bc) != lower_ascii(app.car)) {
                  media = bc;
                  break;
                }
              }
              if (media.empty()) media = app.car;
            }
            const int64_t paint_seq = cinfo ? int64_t(cinfo->paint_index) : -1;
            // Claim a distinct guest Showroom per replay car so identical-model cars never
            // overwrite each other's wheel steer, spin, omega blur, or suspension Y.
            Showroom* guest_sr = app.race ? app.race->find_loaded_model(media, paint_seq, &claimed_guests) : nullptr;
            if (!guest_sr) {
              const std::string base_key = paint_seq >= 0 ? (media + "#" + std::to_string(paint_seq)) : media;
              const std::string slot_key = base_key + "@slot" + std::to_string(rc.slot);
              auto it = festival_guests.find(slot_key);
              if (it == festival_guests.end()) {
                auto it_base = festival_guests.find(base_key);
                if (it_base != festival_guests.end() && it_base->second &&
                    !claimed_guests.count(it_base->second.get())) {
                  it = it_base;
                } else if (paint_seq >= 0) {
                  auto it_plain = festival_guests.find(media);
                  if (it_plain != festival_guests.end() && it_plain->second &&
                      !claimed_guests.count(it_plain->second.get())) {
                    it = it_plain;
                  }
                }
              }
              if (it == festival_guests.end() && festival_guests.size() < 36 && uploads_this_frame < 1) {
                ++uploads_this_frame;
                ShowroomOptions opt{};
                opt.game_root = app.game_root_of();
                if (paint_seq > 0) opt.match_sequence = paint_seq;
                request_guest_load_async(slot_key, media, opt, 36);
              }
              if (it != festival_guests.end() && it->second) guest_sr = it->second.get();
              // Temporary fallback while an extra slot clone awaits the 1-per-frame upload budget,
              // or if a recorded model is absent from the local bake directory.
              if (!guest_sr) {
                if (app.race) guest_sr = app.race->find_loaded_model(media, paint_seq);
                if (!guest_sr) {
                  if (auto it_b = festival_guests.find(base_key); it_b != festival_guests.end() && it_b->second) {
                    guest_sr = it_b->second.get();
                  } else if (auto it_m = festival_guests.find(media); it_m != festival_guests.end() && it_m->second) {
                    guest_sr = it_m->second.get();
                  } else {
                    for (const auto& [k, ptr] : festival_guests) {
                      if (ptr) {
                        guest_sr = ptr.get();
                        break;
                      }
                    }
                  }
                }
              }
            }
            if (!guest_sr) continue;
            // Forward recorded wheel steer, spin, angular speed, and suspension Y to the guest car.
            if (claimed_guests.insert(guest_sr).second) {
              const auto& rest = guest_sr->car().wheel_centres_body;
              bool have_rec_wheels = false;
              for (int wi = 0; wi < 4; ++wi) {
                if (std::fabs(rc.wheel_omega[wi]) > 1e-4f || std::fabs(rc.wheel_spin[wi]) > 1e-4f ||
                    std::fabs(rc.wheel_steer[wi]) > 1e-4f || std::fabs(rc.wheel_y[wi]) > 1e-4f) {
                  have_rec_wheels = true;
                  break;
                }
              }
              const float radius = std::clamp(rest[0][1], 0.26f, 0.75f);
              const float fallback_omega = rc.speed_mps / radius;
              float fallback_spin = std::fmod(float(replay_viewer.time()) * fallback_omega, kTwoPi);
              if (fallback_spin < 0.0f) fallback_spin += kTwoPi;
              WheelPose wposes[4]{};
              for (int wi = 0; wi < 4; ++wi) {
                wposes[wi].centre[0] = rest[size_t(wi)][0];
                wposes[wi].centre[1] = (std::fabs(rc.wheel_y[wi]) > 1e-4f) ? rc.wheel_y[wi] : rest[size_t(wi)][1];
                wposes[wi].centre[2] = rest[size_t(wi)][2];
                wposes[wi].steer = rc.wheel_steer[wi];
                wposes[wi].spin = have_rec_wheels ? rc.wheel_spin[wi] : fallback_spin;
                wposes[wi].omega = have_rec_wheels ? rc.wheel_omega[wi] : fallback_omega;
              }
              guest_sr->set_wheel_poses(wposes);
            }
            const drive::Quat q{double(rc.quat[1]), double(rc.quat[2]), double(rc.quat[3]), double(rc.quat[0])};
            float gm[16];
            drive::model_to_world(guest_sr->car(), q, {0, 0, 0}, gm);
            double gmd[16];
            for (int i = 0; i < 16; ++i) gmd[i] = gm[i];
            gmd[12] += double(rc.pos[0]);
            gmd[13] += double(rc.pos[1]);
            gmd[14] += double(rc.pos[2]);
            Showroom::Instance inst;
            inst.car = guest_sr;
            for (int col = 0; col < 4; ++col)
              for (int row = 0; row < 4; ++row) {
                double sum = 0.0;
                for (int kk = 0; kk < 4; ++kk) sum += world_to_player[kk * 4 + row] * gmd[col * 4 + kk];
                inst.model[col * 4 + row] = float(sum);
              }
            drive::CarLampState ls = (rc.lamp_bits != 0u) ? drive::unpack_replay_lamps(rc.lamp_bits) : drive::CarLampState{};
            if (rc.lamp_bits == 0u) {
              const bool rc_in_tunnel =
                  !tod_night_lamps &&
                  is_under_tunnel_roof(host.ground, {double(rc.pos[0]), double(rc.pos[1]), double(rc.pos[2])});
              ls.headlamps_on = tod_night_lamps || rc_in_tunnel;
              ls.brake_on = rc.brake_u8 > 20;
              ls.reverse_on = rc.gear < 0;
            }
            inst.lamps = ls.vectors();
            inst.has_lamps = true;
            if (cinfo && cinfo->has_body_color) {
              const uint32_t rgb = cinfo->body_color;
              auto to_lin = [](float v) { return v <= 0.04045f ? v / 12.92f : std::pow((v + 0.055f) / 1.055f, 2.4f); };
              inst.paint_rgb[0] = to_lin(float((rgb >> 16) & 0xFFu) / 255.0f);
              inst.paint_rgb[1] = to_lin(float((rgb >> 8) & 0xFFu) / 255.0f);
              inst.paint_rgb[2] = to_lin(float(rgb & 0xFFu) / 255.0f);
              inst.has_paint = true;
            }
            rmore.push_back(inst);
          }
          host.showroom.set_instances(std::move(rmore));
        } else if (app.race) {
          if (app.race->is_stage()) {
            static const carview::RaceView* s_sync_stage_tod_race = nullptr;
            if (s_sync_stage_tod_race != app.race.get()) {
              s_sync_stage_tod_race = app.race.get();
              double start_s = -1.0, end_s = -1.0;
              if (app.rally_session.active()) {
                if (const auto* stg = app.rally_session.current_stage()) {
                  start_s = stg->time_of_day_start_s;
                  end_s = stg->time_of_day_end_s;
                }
                if (start_s < 0.0 && app.rally_session.is_heats()) {
                  start_s = app.rally_catalog.heats.time_of_day_start_s;
                  end_s = app.rally_catalog.heats.time_of_day_end_s;
                }
              }
              if (start_s < 0.0 && app.rally_catalog.loaded) {
                const int rid = app.race->event().route_id;
                if (rid > 0 && rid == app.rally_catalog.heats.route_id) {
                  start_s = app.rally_catalog.heats.time_of_day_start_s;
                  end_s = app.rally_catalog.heats.time_of_day_end_s;
                } else if (rid > 0) {
                  for (const auto& ch : app.rally_catalog.championships) {
                    for (const auto& stg : ch.stages) {
                      if (stg.route_id == rid && stg.time_of_day_start_s >= 0.0) {
                        start_s = stg.time_of_day_start_s;
                        end_s = stg.time_of_day_end_s;
                        break;
                      }
                    }
                    if (start_s >= 0.0) break;
                  }
                }
              }
              if (start_s >= 0.0) {
                app.race->set_stage_tod(start_s, end_s);
                if (slice12.trainer.effective_fixed_hour() < 0.0) {
                  app.tod_clock.set_hour(start_s / 3600.0);
                }
              }
            }
          }
          app.race->set_tod_sec(float(app.tod_clock.tod_sec));
          std::vector<Showroom::Instance> more;
          app.race->instances(info, vehicle, more);
          host.showroom.add_instances(more);
        } else if (festival_mgr && !festival_mgr->cars().empty() && !barn_hide_ai) {
          // Render roaming Festival AI racers & active H2H opponent as guest Showrooms.
          // Compute world_to_player in double precision so kilometre-scale Colorado coordinates never jitter.
          float pm[16];
          drive::model_to_world(info, vehicle, pm);
          double pmd[16];
          for (int i = 0; i < 16; ++i) pmd[i] = pm[i];
          const double a = pmd[0], b = pmd[4], c = pmd[8], d = pmd[1], e = pmd[5], f = pmd[9], g = pmd[2], h = pmd[6], k = pmd[10];
          const double det = a * (e * k - f * h) - b * (d * k - f * g) + c * (d * h - e * g);
          const double id = det != 0.0 ? 1.0 / det : 0.0;
          const double inv[9] = {(e * k - f * h) * id, (c * h - b * k) * id, (b * f - c * e) * id,
                                 (f * g - d * k) * id, (a * k - c * g) * id, (c * d - a * f) * id,
                                 (d * h - e * g) * id, (b * g - a * h) * id, (a * e - b * d) * id};
          double world_to_player[16]{};
          for (int r = 0; r < 3; ++r)
            for (int col = 0; col < 3; ++col) world_to_player[col * 4 + r] = inv[r * 3 + col];
          for (int r = 0; r < 3; ++r)
            world_to_player[12 + r] = -(inv[r * 3 + 0] * pmd[12] + inv[r * 3 + 1] * pmd[13] + inv[r * 3 + 2] * pmd[14]);
          world_to_player[15] = 1.0;

          std::vector<Showroom::Instance> fmore;
          const bool fest_tod_lamps = drive::CarLampState::tod_requests_headlamps(app.tod_clock.tod_sec);
          const float fdt = app.headless ? float(1.0 / 60.0) : sim_visual_dt_f;
          static const freeroam::FestivalManager* s_fest_lamp_owner = nullptr;
          static std::map<uint32_t, drive::CarLampState> s_fest_lamps;
          static std::map<uint32_t, float> s_fest_wheel_spin;
          static std::unordered_map<uint32_t, std::tuple<double, double, double, bool>> s_fest_tunnel;
          if (s_fest_lamp_owner != festival_mgr.get()) {
            s_fest_lamp_owner = festival_mgr.get();
            s_fest_lamps.clear();
            s_fest_wheel_spin.clear();
            s_fest_tunnel.clear();
          }
          {
            std::unordered_set<uint32_t> alive_fids;
            for (const auto& fc : festival_mgr->cars()) alive_fids.insert(fc.id);
            for (auto it = s_fest_lamps.begin(); it != s_fest_lamps.end();) {
              it = alive_fids.count(it->first) ? std::next(it) : s_fest_lamps.erase(it);
            }
            for (auto it = s_fest_wheel_spin.begin(); it != s_fest_wheel_spin.end();) {
              it = alive_fids.count(it->first) ? std::next(it) : s_fest_wheel_spin.erase(it);
            }
            for (auto it = s_fest_tunnel.begin(); it != s_fest_tunnel.end();) {
              it = alive_fids.count(it->first) ? std::next(it) : s_fest_tunnel.erase(it);
            }
          }
          const drive::Vec3 ppos_f = vehicle.position();
          // Process nearest roaming Festival AI cars first so they get priority for dedicated guest slots.
          std::vector<size_t> fest_order;
          fest_order.reserve(festival_mgr->cars().size());
          for (size_t fi = 0; fi < festival_mgr->cars().size(); ++fi) fest_order.push_back(fi);
          std::sort(fest_order.begin(), fest_order.end(), [&](size_t ia, size_t ib) {
            const auto& a = festival_mgr->cars()[ia];
            const auto& b = festival_mgr->cars()[ib];
            const double da = (a.position.x - ppos_f.x) * (a.position.x - ppos_f.x) +
                              (a.position.z - ppos_f.z) * (a.position.z - ppos_f.z);
            const double db = (b.position.x - ppos_f.x) * (b.position.x - ppos_f.x) +
                              (b.position.z - ppos_f.z) * (b.position.z - ppos_f.z);
            return da < db;
          });
          Showroom* fest_fallback = nullptr;
          for (const auto& [kname, gptr] : festival_guests) {
            if (gptr) {
              fest_fallback = gptr.get();
              break;
            }
          }
          constexpr float kTwoPi = 6.28318530717958647692f;
          std::map<std::string, size_t> fest_media_occ;
          std::unordered_set<Showroom*> claimed_fest_guests;
          for (size_t fi : fest_order) {
            const auto& fc = festival_mgr->cars()[fi];
            if (!std::isfinite(fc.position.x) || !std::isfinite(fc.position.y) || !std::isfinite(fc.position.z)) continue;
            // Give each simultaneous Festival AI car of the same car_media its own guest Showroom
            // slot so identical models never overwrite each other's wheel steer & spin poses.
            const size_t occ = fest_media_occ[fc.spec.car_media]++;
            const std::string gkey =
                (occ == 0u) ? fc.spec.car_media : (fc.spec.car_media + "@dup" + std::to_string(occ));
            auto it = festival_guests.find(gkey);
            if (it == festival_guests.end() && festival_guests.size() < 24) {
              ShowroomOptions opt{};
              opt.game_root = app.game_root_of();
#ifdef __ANDROID__
              opt.prefer_lod1 = true;
#endif
              request_guest_load_async(gkey, fc.spec.car_media, opt, 24);
            }
            Showroom* guest_sr = (it != festival_guests.end() && it->second) ? it->second.get() : nullptr;
            if (!guest_sr && occ > 0u) {
              if (auto it0 = festival_guests.find(fc.spec.car_media); it0 != festival_guests.end() && it0->second) {
                guest_sr = it0->second.get();
              }
            }
            // Wait for the Festival AI car's own async model to load instead of morphing a fallback
            // chassis mid-road (only use fallback if already close < 120 m).
            const double d2_pre = (fc.position.x - ppos_f.x) * (fc.position.x - ppos_f.x) +
                                  (fc.position.z - ppos_f.z) * (fc.position.z - ppos_f.z);
            if (!guest_sr && d2_pre < 120.0 * 120.0) guest_sr = fest_fallback;
            if (!guest_sr) continue;
            const drive::Quat yq{0, std::sin(fc.heading * 0.5), 0, std::cos(fc.heading * 0.5)};
            const drive::Quat pq{std::sin(-fc.pitch * 0.5), 0, 0, std::cos(-fc.pitch * 0.5)};
            const drive::Quat q{
                yq.w * pq.x + yq.x * pq.w + yq.y * pq.z - yq.z * pq.y,
                yq.w * pq.y - yq.x * pq.z + yq.y * pq.w + yq.z * pq.x,
                yq.w * pq.z + yq.x * pq.y - yq.y * pq.x + yq.z * pq.w,
                yq.w * pq.w - yq.x * pq.x - yq.y * pq.y - yq.z * pq.z,
            };
            float gm[16];
            drive::model_to_world(guest_sr->car(), q, {0, 0, 0}, gm);
            double gmd[16];
            for (int i = 0; i < 16; ++i) gmd[i] = gm[i];
            gmd[12] += fc.position.x;
            gmd[13] += fc.position.y;
            gmd[14] += fc.position.z;
            Showroom::Instance inst;
            inst.car = guest_sr;
            for (int col = 0; col < 4; ++col)
              for (int row = 0; row < 4; ++row) {
                double sum = 0.0;
                for (int kk = 0; kk < 4; ++kk) sum += world_to_player[kk * 4 + row] * gmd[col * 4 + kk];
                inst.model[col * 4 + row] = float(sum);
              }
            const double d2 = (fc.position.x - ppos_f.x) * (fc.position.x - ppos_f.x) +
                              (fc.position.z - ppos_f.z) * (fc.position.z - ppos_f.z);
            // Smoothly fade Festival AI out across 340..420 m before kDespawnDist so cars don't pop.
            const double dist_m = std::sqrt(d2);
            inst.fade_alpha = float(std::clamp((420.0 - dist_m) / 80.0, 0.0, 1.0));
            // Persistent per-car CarLampState: 15-tick AI brake anti-flicker, staggered
            // dusk/dawn headlamps, per-car overhead tunnel roof probe, turn indicators, and reverse lights.
            const bool is_new_lamp = !s_fest_lamps.count(fc.id);
            drive::CarLampState& lstate = s_fest_lamps[fc.id];
            if (is_new_lamp) lstate.rng_state = 0x9E3779B9u ^ (fc.id * 2654435761u);
            bool car_in_tunnel = false;
            if (!fest_tod_lamps && d2 < 220.0 * 220.0) {
              auto tit = s_fest_tunnel.find(fc.id);
              const bool need_probe =
                  (tit == s_fest_tunnel.end()) ||
                  (std::fabs(fc.position.y - std::get<1>(tit->second)) > 2.5) ||
                  ((fc.position.x - std::get<0>(tit->second)) * (fc.position.x - std::get<0>(tit->second)) +
                       (fc.position.z - std::get<2>(tit->second)) * (fc.position.z - std::get<2>(tit->second)) >
                   16.0);
              if (need_probe) {
                car_in_tunnel = is_under_tunnel_roof(host.ground, {fc.position.x, fc.position.y, fc.position.z});
                s_fest_tunnel[fc.id] = {fc.position.x, fc.position.y, fc.position.z, car_in_tunnel};
              } else {
                car_in_tunnel = std::get<3>(tit->second);
              }
            }
            drive::LampInputs lin{};
            lin.brake_cmd = (fc.braking || fc.speed < 0.25) ? 1.0f : 0.0f;
            lin.brake_pedal = lin.brake_cmd;
            lin.gear = fc.reversing ? 0 : 1;
            lin.tod_sec = app.tod_clock.tod_sec;
            lin.dt = fdt;
            lin.indicator_mode = fc.turn_left ? 1 : (fc.turn_right ? 2 : 0);
            lin.light_override = car_in_tunnel ? 1 : 0;
            lin.is_ai = true;
            lin.snap_headlamps = is_new_lamp || app.headless;
            lstate.update(lin);
            inst.lamps = lstate.vectors();
            inst.has_lamps = true;
            size_t fest_col_idx = 0;
            bool has_fest_col = false;
            if (const auto& cols = guest_sr->car().colours; !cols.empty()) {
              fest_col_idx = size_t(fc.id) % cols.size();
              has_fest_col = true;
              const auto& col = cols[fest_col_idx];
              const uint32_t rgb = col.rgb;
              auto to_lin = [](float v) { return v <= 0.04045f ? v / 12.92f : std::pow((v + 0.055f) / 1.055f, 2.4f); };
              inst.paint_rgb[0] = to_lin(float((rgb >> 16) & 0xFF) / 255.0f);
              inst.paint_rgb[1] = to_lin(float((rgb >> 8) & 0xFF) / 255.0f);
              inst.paint_rgb[2] = to_lin(float(rgb & 0xFF) / 255.0f);
              inst.has_paint = true;
              apply_instance_paint_extras(inst, col);
            }
            fmore.push_back(inst);

            // Integrate per-car wheel spin and pose this car's dedicated guest Showroom.
            const auto& rest = guest_sr->car().wheel_centres_body;
            const float radius = std::clamp(rest[0][1], 0.26f, 0.75f);
            const float omega = float(fc.speed) / radius;
            float& spin = s_fest_wheel_spin[fc.id];
            spin = std::fmod(spin + omega * fdt, kTwoPi);
            if (spin < 0.0f) spin += kTwoPi;
            if (claimed_fest_guests.insert(guest_sr).second) {
              if (has_fest_col && guest_sr->colour_index() != fest_col_idx) {
                guest_sr->preview_colour(fest_col_idx);
              }
              WheelPose wposes[4]{};
              for (int wi = 0; wi < 4; ++wi) {
                wposes[wi].centre[0] = rest[size_t(wi)][0];
                wposes[wi].centre[1] = rest[size_t(wi)][1];
                wposes[wi].centre[2] = rest[size_t(wi)][2];
                wposes[wi].steer = (wi < 2) ? float(fc.steer_angle) : 0.0f;
                wposes[wi].spin = spin;
                wposes[wi].omega = omega;
              }
              guest_sr->set_wheel_poses(wposes);
            }
          }
          if (!fmore.empty()) host.showroom.add_instances(fmore);
        }
        if (!replay_viewer.active() && !app.race && !app.campaign.cutscene_hides_all_cars()) {
          if (const traffic::ScriptedCars* sc = ftc_scripted_cars(*this); sc && !sc->empty()) {
            // Render scripted career/cutscene cars (Darius Flynt 599XX, Diner lot cars,
            // Race to Festival rivals) using the guest Showroom pipeline.
            float pm[16];
            drive::model_to_world(info, vehicle, pm);
            double pmd[16];
            for (int i = 0; i < 16; ++i) pmd[i] = pm[i];
            const double a = pmd[0], b = pmd[4], c = pmd[8], d = pmd[1], e = pmd[5], f = pmd[9], g = pmd[2],
                         h = pmd[6], k = pmd[10];
            const double det = a * (e * k - f * h) - b * (d * k - f * g) + c * (d * h - e * g);
            const double id = det != 0.0 ? 1.0 / det : 0.0;
            const double inv[9] = {(e * k - f * h) * id, (c * h - b * k) * id, (b * f - c * e) * id,
                                   (f * g - d * k) * id, (a * k - c * g) * id, (c * d - a * f) * id,
                                   (d * h - e * g) * id, (b * g - a * h) * id, (a * e - b * d) * id};
            double world_to_player[16]{};
            for (int r = 0; r < 3; ++r)
              for (int col = 0; col < 3; ++col) world_to_player[col * 4 + r] = inv[r * 3 + col];
            for (int r = 0; r < 3; ++r)
              world_to_player[12 + r] =
                  -(inv[r * 3 + 0] * pmd[12] + inv[r * 3 + 1] * pmd[13] + inv[r * 3 + 2] * pmd[14]);
            world_to_player[15] = 1.0;

            static const DriveSession* s_sc_owner = nullptr;
            static std::map<uint32_t, drive::CarLampState> s_sc_lamps;
            static std::map<uint32_t, float> s_sc_wheel_spin;
            if (s_sc_owner != this) {
              s_sc_owner = this;
              s_sc_lamps.clear();
              s_sc_wheel_spin.clear();
            }
            const float sdt = app.headless ? float(1.0 / 60.0) : sim_visual_dt_f;
            constexpr float kTwoPi = 6.28318530717958647692f;
            std::vector<Showroom::Instance> smore;
            std::map<std::string, size_t> sc_media_occ;
            std::unordered_set<Showroom*> claimed_sc_guests;
            for (const auto& car : sc->cars()) {
              if (car.car_media.empty() || !std::isfinite(car.position.x) || !std::isfinite(car.position.y) ||
                  !std::isfinite(car.position.z))
                continue;
              const size_t occ = sc_media_occ[car.car_media]++;
              const std::string gkey =
                  (occ == 0u) ? ("sc:" + car.car_media) : ("sc:" + car.car_media + "@dup" + std::to_string(occ));
              auto it = festival_guests.find(gkey);
              if (it == festival_guests.end() && festival_guests.size() < 32) {
                ShowroomOptions opt{};
                opt.game_root = app.game_root_of();
#ifdef __ANDROID__
                opt.prefer_lod1 = true;
#endif
                if (app.headless || app.campaign.cutscenes().active()) {
                  // Synchronous load in headless mode and during active in-engine cutscenes so
                  // scripted hero cars (Flynt's 599XX, Diner lot cars) are visible from frame 0.
                  auto gs = std::make_unique<Showroom>(host.renderer);
                  gs->set_guest();
                  if (host.showroom.dynamic_env_view() && host.showroom.dynamic_env_sampler())
                    gs->set_shared_dynamic_env(host.showroom.dynamic_env_view(), host.showroom.dynamic_env_sampler());
                  std::string ge;
                  if (gs->load(app.bake_dir, car.car_media, opt, ge) && gs->upload(ge)) {
                    gs->load_car_lamps(app.game_root_of(), car.car_media);
                    it = festival_guests.emplace(gkey, std::move(gs)).first;
                  } else {
                    it = festival_guests.emplace(gkey, nullptr).first;
                  }
                } else {
                  request_guest_load_async(gkey, car.car_media, opt, 32);
                }
              }
              Showroom* guest_sr = (it != festival_guests.end() && it->second) ? it->second.get() : nullptr;
              if (!guest_sr && occ > 0u) {
                if (auto it0 = festival_guests.find("sc:" + car.car_media);
                    it0 != festival_guests.end() && it0->second) {
                  guest_sr = it0->second.get();
                }
              }
              if (!guest_sr) continue;
              auto qmul = [](const drive::Quat& a, const drive::Quat& b) {
                return drive::Quat{
                    a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y,
                    a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
                    a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w,
                    a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z,
                };
              };
              const drive::Quat yq{0, std::sin(car.heading * 0.5), 0, std::cos(car.heading * 0.5)};
              const drive::Quat pq{std::sin(-car.pitch * 0.5), 0, 0, std::cos(-car.pitch * 0.5)};
              const drive::Quat rq{0, 0, std::sin(car.roll * 0.5), std::cos(car.roll * 0.5)};
              const drive::Quat q = qmul(qmul(yq, pq), rq);
              float gm[16];
              drive::model_to_world(guest_sr->car(), q, {0, 0, 0}, gm);
              double gmd[16];
              for (int i = 0; i < 16; ++i) gmd[i] = gm[i];
              gmd[12] += car.position.x;
              gmd[13] += car.position.y;
              gmd[14] += car.position.z;
              Showroom::Instance inst;
              inst.car = guest_sr;
              for (int col = 0; col < 4; ++col)
                for (int row = 0; row < 4; ++row) {
                  double sum = 0.0;
                  for (int kk = 0; kk < 4; ++kk) sum += world_to_player[kk * 4 + row] * gmd[col * 4 + kk];
                  inst.model[col * 4 + row] = float(sum);
                }
              const bool is_new_lamp = !s_sc_lamps.count(car.id);
              drive::CarLampState& lstate = s_sc_lamps[car.id];
              if (is_new_lamp) lstate.rng_state = 0x517CC1B7u ^ (car.id * 2654435761u);
              drive::LampInputs lin{};
              lin.brake_cmd = (car.released && car.braking) ? 1.0f : 0.0f;
              lin.brake_pedal = lin.brake_cmd;
              lin.gear = 1;
              lin.tod_sec = app.tod_clock.tod_sec;
              lin.dt = sdt;
              lin.is_ai = true;
              lin.snap_headlamps = is_new_lamp || app.headless;
              lstate.update(lin);
              inst.lamps = lstate.vectors();
              inst.has_lamps = true;
              if (car.paint_rgb >= 0) {
                const uint32_t rgb = uint32_t(car.paint_rgb);
                auto to_lin = [](float v) { return v <= 0.04045f ? v / 12.92f : std::pow((v + 0.055f) / 1.055f, 2.4f); };
                inst.paint_rgb[0] = to_lin(float((rgb >> 16) & 0xFF) / 255.0f);
                inst.paint_rgb[1] = to_lin(float((rgb >> 8) & 0xFF) / 255.0f);
                inst.paint_rgb[2] = to_lin(float(rgb & 0xFF) / 255.0f);
                inst.has_paint = true;
              }
              smore.push_back(inst);

              const auto& rest = guest_sr->car().wheel_centres_body;
              const float radius = std::clamp(rest[0][1], 0.26f, 0.75f);
              const float omega = float(car.speed) / radius;
              float& spin = s_sc_wheel_spin[car.id];
              spin = std::fmod(spin + omega * sdt, kTwoPi);
              if (spin < 0.0f) spin += kTwoPi;
              if (claimed_sc_guests.insert(guest_sr).second) {
                // Only show a seated driver inside moving scripted cars; parked Diner
                // cars sit empty until released.
                guest_sr->set_driver_visible(car.released);
                WheelPose wposes[4]{};
                for (int wi = 0; wi < 4; ++wi) {
                  wposes[wi].centre[0] = rest[size_t(wi)][0];
                  wposes[wi].centre[1] = rest[size_t(wi)][1];
                  wposes[wi].centre[2] = rest[size_t(wi)][2];
                  wposes[wi].steer = (wi < 2) ? float(car.steer_angle) : 0.0f;
                  wposes[wi].spin = spin;
                  wposes[wi].omega = omega;
                }
                guest_sr->set_wheel_poses(wposes);
              }
            }
            if (!smore.empty()) host.showroom.add_instances(smore);
          }
        }
        // AI-43: Combine acoustic tunnel trigger with geometric roof+wall raycast fallback.
        const drive::Vec3 pl_tunnel_pos = vehicle.position();
        const drive::Vec3 pl_tunnel_right = drive::rotate(vehicle.orientation(), {1.0, 0.0, 0.0});
        const bool player_in_tunnel =
            app.audio_host.in_tunnel() ||
            is_player_under_tunnel_roof(host.ground, pl_tunnel_pos, pl_tunnel_right);
        static const DriveWorldHost* s_tunnel_host = nullptr;
        static float s_tunnel_blend = 0.0f;
        if (s_tunnel_host != &host || app.headless) {
          s_tunnel_host = &host;
          s_tunnel_blend = player_in_tunnel ? 1.0f : 0.0f;
        } else if (sim_visual_dt > 0.0) {
          const float t_alpha = std::clamp(1.0f - std::exp(-float(sim_visual_dt) / 0.35f), 0.0f, 1.0f);
          s_tunnel_blend += ((player_in_tunnel ? 1.0f : 0.0f) - s_tunnel_blend) * t_alpha;
        }
        const float tunnel_t = std::clamp(s_tunnel_blend, 0.0f, 1.0f);
        const float active_near =
            (host.cam_proj.near_z > 0.01f && std::isfinite(host.cam_proj.near_z)) ? host.cam_proj.near_z : 0.25f;
        {
          drive::LampInputs lin{};
          const float bg = brake_glow(vehicle);
          lin.brake_cmd = bg;
          lin.brake_pedal = bg;
          const int raw_gear = vehicle.gear();
          lin.gear = (raw_gear == -1) ? 0 : std::max(1, raw_gear);
          lin.tod_sec = app.tod_clock.tod_sec;
          lin.dt = app.headless ? float(1.0 / 60.0) : sim_visual_dt_f;
          // Player turn-signal / hazard indicator controls (',' left, '.' right, '/' hazard)
          // with steering-unwind self-cancel and automatic hazard flashers on rollover.
          static const DriveSession* s_ind_session = nullptr;
          static int s_ind_mode = 0;  // 0 off, 1 left, 2 right, 3 hazard
          static bool s_prev_comma = false, s_prev_period = false, s_prev_slash = false;
          static bool s_ind_turned = false;
          if (s_ind_session != this) {
            s_ind_session = this;
            s_ind_mode = 0;
            s_prev_comma = s_prev_period = s_prev_slash = false;
            s_ind_turned = false;
          }
          const bool ui_blocking = menu.open || map_open || picking || paint_open || garage_open ||
                                   outpost_hub_open || club_open || car_club_open || livery_editor.is_open() ||
                                   shop.is_open() || autoshow.is_open() || photo_mode.active() ||
                                   replay_viewer.active() || settings_live_overlay || app.show_title;
          if (!app.headless && !ui_blocking) {
            const SDL_Keymod mods = SDL_GetModState();
            const bool no_ctrl = (mods & (SDL_KMOD_CTRL | SDL_KMOD_GUI)) == 0;
            if (const bool* kb = SDL_GetKeyboardState(nullptr); kb && no_ctrl) {
              const bool c_now = kb[SDL_SCANCODE_COMMA];
              const bool p_now = kb[SDL_SCANCODE_PERIOD];
              const bool s_now = kb[SDL_SCANCODE_SLASH];
              if (c_now && !s_prev_comma) {
                s_ind_mode = (s_ind_mode == 1) ? 0 : 1;
                s_ind_turned = false;
              }
              if (p_now && !s_prev_period) {
                s_ind_mode = (s_ind_mode == 2) ? 0 : 2;
                s_ind_turned = false;
              }
              if (s_now && !s_prev_slash) {
                s_ind_mode = (s_ind_mode == 3) ? 0 : 3;
                s_ind_turned = false;
              }
              s_prev_comma = c_now;
              s_prev_period = p_now;
              s_prev_slash = s_now;
            }
          } else {
            s_prev_comma = s_prev_period = s_prev_slash = false;
          }
          const float road_steer = float(vehicle.wheels()[0].steer);
          const float spd = float(std::max(0.0, vehicle.speed()));
          // Self-cancel left/right turn indicator after completing a turn while moving.
          if ((s_ind_mode == 1 || s_ind_mode == 2) && spd > 2.5f) {
            const float signed_turn = (s_ind_mode == 1) ? road_steer : -road_steer;
            if (signed_turn > 0.16f) s_ind_turned = true;
            if (s_ind_turned && std::fabs(road_steer) < 0.05f) {
              s_ind_mode = 0;
              s_ind_turned = false;
            }
          }
          lin.indicator_mode = vehicle.is_rolled_over() ? 3 : s_ind_mode;
          // Entering a tunnel automatically triggers daytime headlamps on the player car when in auto lamp mode.
          lin.light_override = (light_override == 0 && (player_in_tunnel || tunnel_t > 0.25f)) ? 1 : light_override;
          lin.popup_open = app.headless ? 1.0f : host.showroom.popup_open();
          lin.snap_headlamps = app.headless;
          {
            static const DriveSession* s_pod_session = nullptr;
            static const DriveWorldHost* s_pod_host = nullptr;
            static std::string s_pod_car;
            static int64_t s_pod_info_id = -1;
            static int64_t s_pod_garage_id = -1;
            static uint64_t s_pod_slots_hash = 0;
            static bool s_pod_cached = false;

            int64_t cur_gid = -1;
            uint64_t cur_hash = 14695981039346656037ull;
            if (app.have_garage) {
              if (const garage::Car* sc = app.career_garage.selected_car()) {
                cur_gid = sc->id;
                for (const auto& [k, v] : sc->slots) {
                  for (unsigned char c : k) {
                    cur_hash ^= uint64_t(c);
                    cur_hash *= 1099511628211ull;
                  }
                  cur_hash ^= uint64_t(v);
                  cur_hash *= 1099511628211ull;
                }
              }
            }
            if (s_pod_session != this || s_pod_host != &host || s_pod_car != app.car ||
                s_pod_info_id != info.car_id || s_pod_garage_id != cur_gid || s_pod_slots_hash != cur_hash) {
              s_pod_session = this;
              s_pod_host = &host;
              s_pod_car = app.car;
              s_pod_info_id = info.car_id;
              s_pod_garage_id = cur_gid;
              s_pod_slots_hash = cur_hash;
              s_pod_cached = host.build_car_options().visual.has_rally_light_pods;
            }
            lin.rally_light_pods = s_pod_cached || (info.car_id >= 1626 && info.car_id <= 1635);
          }
          if (host.showroom.hub_room_active()) {
            // Inside Autoshow / Dak's Workshop / Paint Shop / Garage hub rooms, keep
            // all player lamp emitters off so showroom lighting is never blown out.
            player_lamps = drive::CarLampState{};
            player_lamps.drl_on = false;
            drive::LampShaderVectors zero_lamps{};
            zero_lamps.dynamic_lights_2[2] = 0.0f;
            host.showroom.set_lamp_vectors(zero_lamps);
          } else {
            player_lamps.update(lin);
            host.showroom.set_lamp_state(player_lamps);
          }

          cockpit_anim.calibration = host.showroom.gauge_calibration();
          cockpit_anim.update_steering(road_steer, spd, lin.dt, cockpit_steer_kick_rad);
          const float redline = float(std::max(vehicle.params().redline_rpm, 6000.0));
          const float boost_gauge = drive::CockpitAnimState::gauge_boost_psi(vehicle.boost_psi(), cockpit_has_fi);
          constexpr double kRpmToRadS = 6.28318530717958647692 / 60.0;
          const double cur_rpm = std::max(0.0, vehicle.rpm());
          const float power_w =
              float(std::max(0.0, vehicle.engine_torque(cur_rpm, vehicle.engine_throttle()) * cur_rpm * kRpmToRadS));
          float max_power_w = 0.0f;
          {
            static const drive::Vehicle* s_pw_veh = nullptr;
            static double s_pw_idle = -1.0, s_pw_red = -1.0;
            static float s_pw_cached = 0.0f;
            const double r_min = std::max(500.0, vehicle.params().idle_rpm);
            const double r_max = std::max(r_min + 500.0, double(redline));
            if (&vehicle != s_pw_veh || r_min != s_pw_idle || r_max != s_pw_red) {
              s_pw_veh = &vehicle;
              s_pw_idle = r_min;
              s_pw_red = r_max;
              s_pw_cached = 0.0f;
              constexpr int kSteps = 24;
              for (int s = 0; s <= kSteps; ++s) {
                const double r = r_min + (r_max - r_min) * (double(s) / double(kSteps));
                const double p = vehicle.engine_torque(r, 1.0) * r * kRpmToRadS;
                if (p > double(s_pw_cached)) s_pw_cached = float(p);
              }
            }
            max_power_w = s_pw_cached;
          }
          cockpit_anim.update_gauges(spd, cockpit_dial_max_speed, float(cur_rpm), redline, boost_gauge,
                                     cockpit_dial_max_boost, car_damage.fuel_fraction,
                                     power_w, max_power_w, 0.0f);
          Showroom::CockpitTelemetry ctel{};
          ctel.gear = vehicle.gear();
          ctel.speed_mps = spd;
          ctel.dial_max_speed_mps = cockpit_dial_max_speed;
          ctel.metric_units = app.metric_units;
          ctel.abs_active = vehicle.abs_active();
          ctel.tcs_active = vehicle.tcs_active() || vehicle.stm_active();
          ctel.handbrake_active = vehicle.shaped_input().handbrake;
          ctel.high_beam = player_lamps.fullbeam_on;
          ctel.turn_left = player_lamps.ind_left > 0.5f;
          ctel.turn_right = player_lamps.ind_right > 0.5f;
          ctel.shifting = vehicle.shifting();
          ctel.dt = lin.dt;
          set_driver_wristband_color(resolve_wristband_rgba(app));
          host.showroom.set_driver_visible(!autoshow.is_open() && !shop.is_open() && !paint_open && !garage_open &&
                                           !app.campaign.cutscene_hides_driver() &&
                                           !(race_cuts.active() && race_cutscene_hide_driver));
          host.showroom.set_cockpit_telemetry(ctel);
          host.showroom.set_cockpit_anim(cockpit_anim, tod_cockpit_cam);
        }
        // Monotonic continuous animation clock (clouds, water flow, flags, crowds, windmills):
        // advances strictly with frame_dt and never snaps backwards or jumps on race entry/exit
        // or TOD changes, while tod_sec continues to drive sun/sky/lighting evaluation.
        static const DriveWorldHost* s_anim_clock_host = nullptr;
        static double s_anim_clock = kGantryIdle;
        if (s_anim_clock_host != &host) {
          s_anim_clock_host = &host;
          s_anim_clock = kGantryIdle;
        }
        if (!app.headless && sim_visual_dt > 0.0) {
          s_anim_clock += std::clamp(sim_visual_dt, 0.0, 0.25);
        } else if (app.headless) {
          const double v_t = std::max(0.0, vehicle.time()) + kGantryIdle;
          if (v_t > s_anim_clock) s_anim_clock = v_t;
        }
        const float anim_time_f = float(s_anim_clock);
        const float up_game[3] = {0, 1, 0};
        float sun[3], up[3];
        rotate_direction(m, up_game, up);
        if (app.tod_system.loaded_tod) {
          // The curves at the clock's time, unsmoothed (SPEC-SKY-AND-TOD §2.4).
          world::TodState tod = app.tod_system.evaluate(app.tod_clock);
          rotate_direction(m, tod.sun_dir.data(), sun);
          host.showroom.set_world_light(sun, up, 1.0f);
          host.showroom.set_shadow_direction(sun);
          const drive::Vec3 vpos = vehicle.position();
          const auto& cfg = app.tod_system.post_config;
          {
            const float wx_raw = std::isfinite(cfg.wind_dir[0]) ? cfg.wind_dir[0] : 1.0f;
            const float wz_raw = std::isfinite(cfg.wind_dir[2]) ? cfg.wind_dir[2] : 0.0f;
            const float wlen = std::sqrt(wx_raw * wx_raw + wz_raw * wz_raw);
            const float wx = (wlen > 1e-4f) ? (wx_raw / wlen) : 1.0f;
            const float wz = (wlen > 1e-4f) ? (wz_raw / wlen) : 0.0f;
            host.showroom.set_wind_direction(wx, wz);
          }
          const int zone_idx = app.tod_system.zones.find_zone(float(vpos.x), float(vpos.z));
          // AI-42: Hold PostZoneBlender on dt <= 0 (Pause/Photo/Hub/Rewind) instead of snapping;
          // only snap on initial entry or headless capture.
          const bool reset_post_zones = !zone_blender.initialized || app.headless;
          if (reset_post_zones) {
            zone_blender.update(app.tod_system.zones, cfg, float(vpos.x), float(vpos.z), 0.0f, true);
          } else if (sim_visual_dt > 0.0) {
            zone_blender.update(app.tod_system.zones, cfg, float(vpos.x), float(vpos.z), float(sim_visual_dt), false);
          }
          // Apply blended PostZone FogTemplate multipliers (Fog_Templates.xml) before uploading ToD UBO.
          {
            const auto& ft = zone_blender.fog;
            for (int k = 0; k < 3; ++k) {
              tod.fog_color[k] *= ft.color[k];
              tod.fog_sun_scatter_color[k] *= ft.sun_scatter_color[k];
            }
            tod.fog_density *= ft.density;
            tod.fog_start *= ft.start_distance;
            tod.fog_sun_scatter_power *= ft.sun_scatter_power;
            if (ft.has_sun_scatter_start) {
              tod.fog_sun_scatter_start = std::max(0.0f, ft.sun_scatter_start_distance);
            }
            if (ft.has_sun_scatter_rampup) {
              tod.fog_sun_scatter_rampup = std::max(1.0f, ft.sun_scatter_rampup_distance);
            }
            tod.fog_height_fade_amount *= ft.height_fade_amount;
            tod.fog_height_fade_start *= ft.height_fade_start;
            tod.fog_height_fade_end *= ft.height_fade_end;
          }
          // Localized tunnel occlusion: preserve global outdoor Colorado ToD (sun_color, hl_top,
          // hl_bottom, ambient_color, ibl_ambient_scale, shadow_intensity, switch_on_lights, and
          // car_sun_color) intact so sunlit terrain outside tunnel portals stays bright and the
          // shadow map occludes direct sunlight under the tunnel roof. Apply only subtle car
          // sky-hemisphere ambient darkening (unused by world shaders) while the player is inside.
          if (tunnel_t > 0.001f) {
            const float car_sky_keep = 1.0f - 0.35f * tunnel_t;
            const float car_gnd_keep = 1.0f - 0.20f * tunnel_t;
            for (int k = 0; k < 3; ++k) {
              tod.car_hl_top[k] *= car_sky_keep;
              tod.car_hl_bottom[k] *= car_gnd_keep;
            }
          }
          // Clamp SunObjectSize to TrackSettings.xml SunSize [min, max] (SKY_AND_TOD.md §3.4).
          if (cfg.sun_size_max >= cfg.sun_size_min && cfg.sun_size_max > 0.0f) {
            tod.sun_object_size = std::clamp(tod.sun_object_size, cfg.sun_size_min, cfg.sun_size_max);
          }
          host.showroom.set_tunnel_blend(tunnel_t);
          host.showroom.set_tod(tod, app.tod_clock.moon_phase(), anim_time_f, float(vpos.y));
          if (app.post_on) {
            PostSettings ps = host.renderer.post_settings();
            // Linearly interpolate all 7 Hable filmic parameters (A..F and white W) between
            // TrackSettings.xml day and night presets using DayNightPostProcess (SKY_AND_TOD §5.5).
            const float dn = std::clamp(tod.day_night_post, 0.0f, 1.0f);
            for (int k = 0; k < 6; ++k) ps.hable[k] = cfg.hable_day[k] + dn * (cfg.hable_night[k] - cfg.hable_day[k]);
            const float wd = std::max(cfg.white_day, 0.1f);
            const float wn = std::max(cfg.white_night, 0.1f);
            ps.white = wd + dn * (wn - wd);
            const auto& bt = zone_blender.bloom;
            const auto& cs = zone_blender.color;
            const auto& vt = zone_blender.vig_top;
            const auto& vb = zone_blender.vig_bottom;
            // Forward blended per-zone ColorSettings_Templates.xml (desat_*, contrast, brightness, exposure_bias).
            ps.desaturate = std::clamp(cs.desat_amount * tod.desat_amount_mult, 0.0f, 1.5f);
            for (int k = 0; k < 3; ++k) {
              ps.luminance[k] = cs.desat_luminosity[k] * tod.desat_luminosity_mult[k];
              ps.balance[k] = cs.desat_post_mod[k] * tod.desat_post_mod_mult[k];
            }
            static const struct ShiftBalanceOverride {
              bool active = false;
              float rgb[3] = {1.0f, 1.0f, 1.0f};
              ShiftBalanceOverride() {
                if (const char* b = std::getenv("SHIFT_BALANCE")) {
                  active = (std::sscanf(b, "%f,%f,%f", &rgb[0], &rgb[1], &rgb[2]) == 3);
                }
              }
            } s_balance_override;
            if (s_balance_override.active) {
              ps.balance[0] = s_balance_override.rgb[0];
              ps.balance[1] = s_balance_override.rgb[1];
              ps.balance[2] = s_balance_override.rgb[2];
            }
            ps.bloom = (app.bloom_flag >= 0 ? app.bloom_flag == 1 : !app.low_preset) && slice12.trainer.config.debug_bloom;
            ps.bloom_cutoff = std::max(0.05f, bt.cutoff * tod.bloom_cutoff_mult);
            ps.bloom_scale = std::max(0.0f, bt.scale * tod.bloom_scale_mult);
            ps.bloom_persist = std::clamp(bt.persist * tod.bloom_persist_mult, 0.0f, 0.35f);
            ps.bloom_lower_grad = std::max(0.0f, bt.lower_grad * tod.bloom_lower_grad_mult);
            ps.bloom_upper_grad = std::max(0.05f, bt.upper_grad * tod.bloom_upper_grad_mult);
            for (int k = 0; k < 5; ++k) ps.bloom_weights[k] = bt.weights[k];
            ps.vignette_amount = std::clamp(tod.vignette_amount, 0.0f, 1.0f);
            ps.contrast = std::clamp((1.0f + cs.contrast) * tod.contrast_mult, 0.5f, 1.8f);
            ps.brightness = std::clamp(cs.brightness, -0.35f, 0.35f);
            ps.paired_vignette = !app.tod_system.zones.vignette_templates.empty() && !app.low_preset;
            const float lr_int = std::clamp(tod.light_rays_intensity, 0.0f, 1.5f);
            const float lr_w = std::clamp(lr_int, 0.0f, 1.0f);
            const float sc_dist_rays =
                std::clamp((3500.0f - tod.fog_sun_scatter_start) / std::max(tod.fog_sun_scatter_rampup, 1.0f),
                           0.15f, 1.0f);
            for (int k = 0; k < 3; ++k) {
              ps.vig_top_color[k] = vt.color[k];
              ps.vig_bot_color[k] = vb.color[k];
              const float fog_sc =
                  tod.fog_color[k] + (tod.fog_sun_scatter_color[k] - tod.fog_color[k]) * sc_dist_rays;
              const float base_scatter = fog_sc * 1.45f + tod.sun_color[k] * 0.45f;
              ps.sun_scatter_color[k] =
                  std::clamp(base_scatter * (1.0f - lr_w) + tod.light_rays_color[k] * lr_w, 0.05f, 2.0f);
            }
            constexpr float kDegToRad = 3.14159265358979323846f / 180.0f;
            const float vt_span = std::clamp(vt.max_intensity - vt.min_intensity, 0.0f, 1.0f);
            const float vb_span = std::clamp(vb.max_intensity - vb.min_intensity, 0.0f, 1.0f);
            ps.vig_top_opacity = std::clamp(vt.color[3], 0.0f, 1.0f) * vt_span;
            ps.vig_top_center[0] = 0.5f + vt.pos_x * 0.5f;
            ps.vig_top_center[1] = 0.5f - vt.pos_y * 0.5f;
            ps.vig_top_radius[0] = std::max(vt.scale_x, 0.005f);
            ps.vig_top_radius[1] = std::max(vt.scale_y, 0.005f);
            ps.vig_top_rot = vt.angle_deg * kDegToRad;
            ps.vig_top_feather = std::clamp(vt.power, 0.25f, 8.0f);
            ps.vig_bot_opacity = std::clamp(vb.color[3], 0.0f, 1.0f) * vb_span;
            ps.vig_bot_center[0] = 0.5f + vb.pos_x * 0.5f;
            ps.vig_bot_center[1] = 0.5f - vb.pos_y * 0.5f;
            ps.vig_bot_radius[0] = std::max(vb.scale_x, 0.005f);
            ps.vig_bot_radius[1] = std::max(vb.scale_y, 0.005f);
            ps.vig_bot_rot = vb.angle_deg * kDegToRad;
            ps.vig_bot_feather = std::clamp(vb.power, 0.25f, 8.0f);
            // Optical post-FX: camera motion blur, DoF, god rays & lens flare/dirt.
            // Motion blur follows the camera's screen motion with the track's
            // motionBlurAmount (0 in free roam) and no floor (FEEL-31).
            ps.motion_blur = live_motion_blur && slice12.trainer.config.debug_motion_blur && (!app.bench || app.bench_full_fx);
            ps.motion_blur_strength = cfg.motion_blur_strength(vehicle.speed());
            ps.motion_blur_directional = true;
            ps.motion_blur_car_protect = tod_cockpit_cam ? 2.2f : 6.8f;
            // Respect TrackSettings.xml dofFocalMaxBlur (0.0 in retail free roam / races;
            // non-zero in cutscenes, photo mode, and 3D hubs) so normal driving stays razor sharp.
            const bool track_wants_dof = cfg.dof_focal_max_blur > 0.005f;
            ps.dof = live_dof && track_wants_dof && slice12.trainer.config.debug_dof && (!app.bench || app.bench_full_fx);
            ps.dof_focal_distance = std::clamp(cfg.dof_focal_distance, 5.0f, 40.0f);
            ps.dof_focal_range = 42.0f;
            ps.dof_max_blur = std::clamp(cfg.dof_focal_max_blur * 0.55f, 0.0f, 0.65f);
            // A popup over the game (STAY IN CAR, the pause confirmations)
            // blurs the frame behind it, as do the option and stats pages.
            if (popup_backdrop() || page_backdrop()) {
              ps.backdrop_blur = true;
              ps.dof_max_blur = 1.0f;
            }
            ps.near_plane = active_near;
            // Decouple screen-space sun light rays from ps.bloom so disabling Bloom keeps sun rays active.
            ps.god_rays = !app.low_preset && (!app.bench || app.bench_full_fx);
            // FH1 does not render synthetic anamorphic lens flare or procedural lens dirt
            // (VFX_AND_PARTICLES.md §7.5; world.toml). Keep off by default.
            ps.lens_flare = false;
            // Apply retail TimeOfDay.xml <lightrays intensity="0.5"/> scale so sunset shafts stay smooth & balanced.
            ps.god_ray_strength = 0.48f * lr_int * (1.0f - tunnel_t);
            ps.lens_flare_strength = 0.0f;
            ps.time_sec = anim_time_f;
            ps.lut_enabled = true;
            if (app.exposure_given > 0) {
              ps.auto_exposure = false;
              ps.exposure = float(app.exposure_given);
            } else {
              ps.auto_exposure = true;
              const bool cockpit = tod_cockpit_cam;
              const float* keys = cockpit ? cfg.cockpit_keys : cfg.exterior_keys;
              const float* evs = cockpit ? cfg.cockpit_ev : cfg.exterior_ev;
              // Apply TrackSettings filmicTone.exposure + blended zone ExposureBias + tunnel adaptation,
              // respecting parsed CameraExposureRange [exposure_min, exposure_max] (SKY_AND_TOD §5.2).
              const float ev_min = std::min(cfg.exposure_min, cfg.exposure_max);
              const float ev_max = std::max(cfg.exposure_min, cfg.exposure_max);
              const float tunnel_ev = 0.35f * tunnel_t;
              ps.exposure = std::clamp(cfg.filmic_exposure + cs.exposure_bias + tunnel_ev, ev_min, ev_max);
              for (int k = 0; k < 4; ++k) {
                ps.exp_keys[k] = keys[k];
                ps.exp_ev[k] = std::clamp(evs[k] + ps.exposure, ev_min, ev_max) - ps.exposure;
              }
              const float tau = std::max(cfg.tonemap_delay * 10.0f * (1.0f - 0.35f * tunnel_t), 0.05f);
              ps.adapt_alpha = app.headless
                                   ? 1.0f
                                   : (sim_visual_dt <= 0.0
                                          ? 0.0f
                                          : float(1.0 - std::exp(-sim_visual_dt / double(tau))));
            }
            // A hub room drawn as the world (MENU-02) has its own post chain
            // (Q222).
            const carview::HubRoomScenery* room_post = host.room_world_scenery();
            if (room_post) carview::apply_hub_room_post(*room_post, ps);
            // Apply authored cutscene PostEffectsAnim (Manual DOF & motion blur) when an
            // in-engine cutscene camera is active.
            if ((app.campaign.cutscenes().active() || race_cuts.active()) && !photo_mode.active() &&
                !popup_backdrop() && !page_backdrop()) {
              const cutscene::PostSample cp = app.campaign.cutscenes().active()
                                                  ? app.campaign.cutscenes().current_post()
                                                  : race_cuts.current_post();
              if (cp.dof && cp.focal_max_blur > 0.01 && live_dof && slice12.trainer.config.debug_dof &&
                  (!app.bench || app.bench_full_fx)) {
                ps.dof = true;
                ps.dof_focal_distance = std::clamp(float(cp.focal_distance), 0.8f, 120.0f);
                ps.dof_focal_range = std::clamp(float(std::max(1.5, cp.focal_length * 2.5)), 2.5f, 80.0f);
                ps.dof_max_blur = std::clamp(float(cp.focal_max_blur) * 0.05f, 0.0f, 0.55f);
              }
              if (cp.motion_blur > 0.005 && live_motion_blur && slice12.trainer.config.debug_motion_blur &&
                  (!app.bench || app.bench_full_fx)) {
                ps.motion_blur = true;
                ps.motion_blur_strength = std::max(ps.motion_blur_strength, std::clamp(float(cp.motion_blur), 0.0f, 0.6f));
              }
            }
            if (photo_mode.active()) {
              ps = photo_mode.effects().apply_to_post(ps);
            }
            host.renderer.set_post_settings(ps);
            if (!host.user_lut_active) {
              static carview::HubRoom s_uploaded_room_lut = carview::HubRoom::kNone;
              if (room_post && ps.lut_enabled) {
                if (s_uploaded_room_lut != room_post->room) {
                  const char* track = carview::hub_room_track(room_post->room);
                  world::ColorLut16 room_lut;
                  if (track &&
                      room_lut.load_dds_file(app.game_root_of() / "media" / "tracks" / track / "ColorGradingLookup.dds",
                                             nullptr)) {
                    host.renderer.set_post_lut(room_lut.rgba);
                    s_uploaded_room_lut = room_post->room;
                    have_post_lut = false;
                  }
                }
              } else {
                s_uploaded_room_lut = carview::HubRoom::kNone;
              }
            }
            if (!host.user_lut_active && !room_post) {
              static const DriveWorldHost* s_lut_host = nullptr;
              static world::ColorLutBlender s_lut_blender;
              // AI-42: Hold LUT blender on dt <= 0; only snap on explicit host/init/headless reset.
              const bool reset_lut = (s_lut_host != &host || !have_post_lut || app.headless);
              if (s_lut_host != &host) s_lut_host = &host;
              if (!have_post_lut || zone_idx != last_lut_zone ||
                  std::fabs(tod.day_color_grade - last_lut_day) > 0.005f ||
                  std::fabs(tod.night_color_grade - last_lut_night) > 0.005f) {
                last_lut_zone = zone_idx;
                last_lut_day = tod.day_color_grade;
                last_lut_night = tod.night_color_grade;
                target_post_lut = world::ColorLut16::blend(app.tod_system.zones.day_lut_for(zone_idx),
                                                           app.tod_system.zones.night_lut_for(zone_idx),
                                                           tod.day_color_grade, tod.night_color_grade);
                if (reset_lut) {
                  s_lut_blender.snap(target_post_lut);
                  cur_post_lut = s_lut_blender.current;
                  have_post_lut = true;
                  post_lut_blending = false;
                  host.renderer.set_post_lut(cur_post_lut.rgba);
                } else {
                  post_lut_blending = true;
                }
              }
              if (post_lut_blending && have_post_lut && sim_visual_dt > 0.0) {
                const float zone_lerp_s =
                    (zone_idx >= 0 && size_t(zone_idx) < app.tod_system.zones.zones.size())
                        ? std::max(app.tod_system.zones.zones[size_t(zone_idx)].lerp_time, 1.0f)
                        : 15.0f;
                const float lut_tau = std::clamp(zone_lerp_s * 0.20f, 2.0f, 4.0f);
                const float lut_dt = float(std::clamp(sim_visual_dt, 0.0, 0.25));
                if (s_lut_blender.update(target_post_lut, lut_dt, lut_tau, false)) {
                  cur_post_lut = s_lut_blender.current;
                  host.renderer.set_post_lut(cur_post_lut.rgba);
                }
                if (s_lut_blender.settled(target_post_lut, 0.25f)) {
                  s_lut_blender.snap(target_post_lut);
                  cur_post_lut = target_post_lut;
                  host.renderer.set_post_lut(cur_post_lut.rgba);
                  post_lut_blending = false;
                }
              }
            }
          }
        } else {
          rotate_direction(m, kSunGame, sun);
          host.showroom.set_world_light(sun, up, 1.0f);
          if (host.have_shadow_light) {
            float towards[3];
            rotate_direction(m, host.shadow_light_game, towards);
            host.showroom.set_shadow_direction(towards);
          }
        }
        if (!app.bench || app.bench_full_fx) {
          // Persistent scratch buffers avoid ~3-4 MB/frame heap alloc/free churn in place_world().
          static thread_local std::vector<world::SkidVertex> asph_tris, rut_tris;
          static thread_local std::vector<world::DebrisVertex> debris_tris;
          static thread_local std::vector<carview::Showroom::ShowcaseVertex> showcase_tris;
          static thread_local std::vector<world::ParticleSprite> p_alpha, p_add;
          asph_tris.clear();
          rut_tris.clear();
          debris_tris.clear();
          showcase_tris.clear();
          p_alpha.clear();
          p_add.clear();
          host.skid_sys.build_geometry(asph_tris, rut_tris);
          host.showroom.set_skidmarks(asph_tris, rut_tris);
          app.smashables.build_debris_mesh(debris_tris);
          if (!debris_tris.empty()) {
            // Ensure every real FH1 smashable debris texture record is immediately resident in
            // Showroom before the first flying debris frame draws. Only remember permanent decode
            // failures so textures evicted by the world LRU during long sessions are cleanly
            // re-uploaded instead of falling back to flat grey untextured vertex colour.
            static std::filesystem::path s_debris_tex_world;
            static std::unordered_set<uint32_t> s_debris_tex_failed;
            if (s_debris_tex_world != app.world_dir) {
              s_debris_tex_world = app.world_dir;
              s_debris_tex_failed.clear();
            }
            std::unordered_set<uint32_t> seen_this_frame;
            for (const auto& dv : debris_tris) {
              const uint32_t rec = dv.texture_record;
              if (rec == world::kNoTexture || !seen_this_frame.insert(rec).second) continue;
              if (host.showroom.has_or_queued_world_texture(rec) || s_debris_tex_failed.count(rec)) continue;
              fh1::WorldTexture wt;
              if (app.smashables.read_texture(rec, wt)) {
                auto td = std::make_shared<WorldTextureData>();
                td->record = rec;
                td->srgb = wt.format.gamma;
                char tname[40];
                std::snprintf(tname, sizeof tname, "debris:_rec_%u", rec);
                td->texture.name = tname;
                td->texture.format = cars::bake::TextureFormat(uint32_t(wt.blocks.format));
                td->texture.swizzle = wt.blocks.swizzle;
                for (auto& l : wt.blocks.levels) td->texture.levels.push_back({l.width, l.height, std::move(l.blocks)});
                host.showroom.queue_deferred_world_texture(std::move(td));
              } else {
                s_debris_tex_failed.insert(rec);
              }
            }
          }
          if (app.race && app.race->is_showcase()) {
            std::string sc_err;
            host.showroom.load_showcase_texture(app.game_root_of(), int(app.race->showcase().spec().kind), sc_err);
            app.race->build_showcase_mesh(showcase_tris);
          }
          host.showroom.set_showcase_mesh(showcase_tris);
          const drive::Vec3 vpos = vehicle.position();
          // Simulate real baked 3D car meshes (bumper, side mirror, rear wing) tumbling in world
          // space when detached on heavy impact instead of spawning synthetic placeholder boxes.
          {
            struct DetachedTracker {
              std::string car_name;
              uint8_t prev_mask = 0u;
              bool initialized = false;
            };
            static std::unordered_map<const DriveSession*, DetachedTracker> s_detached_trackers;
            auto& trk = s_detached_trackers[this];
            const bool damage_on = (car_damage.mode != drive::DamageMode::kNone);
            const uint8_t cur_mask = damage_on
                ? uint8_t((car_damage.front_bumper_detached ? (1u << 0) : 0u) |
                          (car_damage.rear_bumper_detached ? (1u << 1) : 0u) |
                          (car_damage.left_mirror_detached ? (1u << 2) : 0u) |
                          (car_damage.right_mirror_detached ? (1u << 3) : 0u) |
                          (car_damage.wing_detached ? (1u << 4) : 0u))
                : 0u;
            float car_m[16];
            drive::model_to_world(info, vehicle, car_m);
            if (!trk.initialized || trk.car_name != app.car) {
              trk.car_name = app.car;
              trk.prev_mask = cur_mask;
              trk.initialized = true;
              clear_detached_car_parts(this);
              host.showroom.clear_detached_part_transforms();
            } else {
              const uint8_t newly_detached = uint8_t(cur_mask & ~trk.prev_mask);
              if (newly_detached != 0u && !rewind_buf.active() && !replay_viewer.active()) {
                const drive::Quat vrot = vehicle.orientation();
                const drive::Vec3 vvel = vehicle.velocity();
                const drive::Vec3 vfwd = drive::rotate(vrot, {0, 0, 1});
                const drive::Vec3 vright = drive::rotate(vrot, {1, 0, 0});
                const drive::Vec3 vup = drive::rotate(vrot, {0, 1, 0});
                const std::array<float, 3> cf{float(vfwd.x), float(vfwd.y), float(vfwd.z)};
                const std::array<float, 3> cr{float(vright.x), float(vright.y), float(vright.z)};
                const std::array<float, 3> cu{float(vup.x), float(vup.y), float(vup.z)};
                const std::array<float, 3> cv{float(vvel.x), float(vvel.y), float(vvel.z)};
                for (int pk = 0; pk < 5; ++pk) {
                  if ((newly_detached & (1u << pk)) == 0u) continue;
                  std::array<float, 3> pc{}, phe{};
                  if (host.showroom.detached_part_bounds(pk, pc, phe)) {
                    spawn_detached_car_part(this, pk, car_m, pc, phe, cv, cf, cr, cu);
                  }
                }
              }
              trk.prev_mask = cur_mask;
            }
            const float debris_dt = (rewind_buf.active() || sim_visual_dt <= 0.0)
                                        ? 0.0f
                                        : float(std::clamp(sim_visual_dt, 0.0, 0.05));
            step_detached_car_parts(this, debris_dt, host.ground, car_m, host.showroom);
          }
          // Decouple smashable debris budget (up to 131k verts) from world_anim budget (up to 131k
          // verts) so heavy festival scenes never truncate flying debris or vice versa.
          constexpr size_t kHalfDebrisCap = 131072u;
          if (debris_tris.size() > kHalfDebrisCap) debris_tris.resize((kHalfDebrisCap / 3u) * 3u);
          static thread_local std::vector<world::AnimatedPgeoInstance> pgeo_insts;
          static thread_local std::vector<world::DebrisVertex> anim_tris;
          pgeo_insts.clear();
          anim_tris.clear();
          app.world_anim.build_pgeo_instances(vpos.x, vpos.y + 1.5, vpos.z, anim_time_f, host.ground,
                                              pgeo_insts, anim_tris);
          host.showroom.set_pgeo_instances(pgeo_insts);
          // Enable near grass fins/shells only when authentic textured grass assets are loaded and
          // TrackSettings.xml grass shell parameters are active (never fall back to untextured pyramids).
          const auto& gcfg = app.tod_system.post_config;
          const bool track_grass_active = app.tod_system.loaded_tod && gcfg.grass_height_scale > 0.01f &&
                                          gcfg.grass_min_shells > 0 && gcfg.grass_fade_end > gcfg.grass_fade_start;
          const bool include_near_grass = track_grass_active && anim_has_textured_grass(app.world_anim);
          app.world_anim.build_mesh(vpos.x, vpos.y + 1.5, vpos.z, anim_time_f, host.ground, anim_tris,
                                    include_near_grass, true);
          if (anim_tris.size() > kHalfDebrisCap) anim_tris.resize((kHalfDebrisCap / 3u) * 3u);
          debris_tris.insert(debris_tris.end(), anim_tris.begin(), anim_tris.end());
          host.showroom.set_debris_mesh(debris_tris);
          {
            std::array<float, 3> eye_game{float(vpos.x), float(vpos.y + 1.5), float(vpos.z)};
            const auto ce = host.showroom.camera_eye_car();
            if (std::isfinite(ce[0]) && std::isfinite(ce[1]) && std::isfinite(ce[2]) &&
                (ce[0] * ce[0] + ce[1] * ce[1] + ce[2] * ce[2]) > 1e-4f) {
              float cm[16];
              drive::model_to_world(info, vehicle, cm);
              eye_game = {
                  cm[0] * ce[0] + cm[4] * ce[1] + cm[8] * ce[2] + cm[12],
                  cm[1] * ce[0] + cm[5] * ce[1] + cm[9] * ce[2] + cm[13],
                  cm[2] * ce[0] + cm[6] * ce[1] + cm[10] * ce[2] + cm[14],
              };
            }
            host.particle_sys.build_sprites(eye_game, p_alpha, p_add);
          }
          host.showroom.set_particles(p_alpha, p_add, host.particle_sys.used_textures(), active_near, tod_cockpit_cam);
        }
}

audio::View DriveSession::audio_view() {
        return (have_rig && !app.front) ? carview::engine_audio_view(rig.mode())
                                    : (app.front ? audio::View::kFront : audio::View::kFollow);
}

void DriveSession::prune_world_rewind() {
        const auto keep = rewind_buf.active_snapshot_ids();
        for (auto it = world_rewind_snaps.begin(); it != world_rewind_snaps.end();) {
          if (std::find(keep.begin(), keep.end(), it->first) == keep.end()) it = world_rewind_snaps.erase(it);
          else ++it;
        }
        auto& extra = world_rewind_extra_map()[this];
        for (auto it = extra.celebrations.begin(); it != extra.celebrations.end();) {
          if (std::find(keep.begin(), keep.end(), it->first) == keep.end()) it = extra.celebrations.erase(it);
          else ++it;
        }
}

void DriveSession::capture_world_rewind(uint64_t snap_id) {
        if (snap_id == 0u) return;
        WorldRewindSnapshot ws;
        if (app.race) {
          ws.has_race = true;
          ws.race = app.race->capture_rewind();
        }
        if (traffic) {
          ws.has_traffic = true;
          ws.traffic = traffic->capture_rewind();
        }
        if (festival_mgr) {
          ws.has_festival = true;
          ws.festival = festival_mgr->capture_rewind();
        }
        if (app.skill_tracker) {
          ws.has_skills = true;
          ws.skills = app.skill_tracker->capture_rewind();
        }
        ws.smashables = app.smashables.capture_rewind();
        ws.car_damage = car_damage;
        {
          // AI-54 & PHY-35: Snapshot finish cannon celebration state & seed any
          // newly broken prop timestamps for exact-time scrub un-smashing.
          auto& extra = world_rewind_extra_map()[this];
          extra.celebrations[snap_id] = race_celebration;
          const double cur_t = vehicle.time();
          for (uint32_t idx : ws.smashables.broken_indices) {
            extra.prop_smash_time.try_emplace(idx, cur_t);
          }
        }
        // On trigger (cancel snapshot), attach exact trigger-frame actor poses to the
        // rewind stream so reverse scrub begins in seamless lockstep with zero gap.
        if (snap_id == rewind_buf.cancel_snapshot_id()) {
          auto lane_quat = [](double heading, double pitch) {
            const drive::Quat yq{0, std::sin(heading * 0.5), 0, std::cos(heading * 0.5)};
            const drive::Quat pq{std::sin(-pitch * 0.5), 0, 0, std::cos(-pitch * 0.5)};
            return drive::Quat{
                yq.w * pq.x + yq.x * pq.w + yq.y * pq.z - yq.z * pq.y,
                yq.w * pq.y - yq.x * pq.z + yq.y * pq.w + yq.z * pq.x,
                yq.w * pq.z + yq.x * pq.y - yq.y * pq.x + yq.z * pq.w,
                yq.w * pq.w - yq.x * pq.x - yq.y * pq.y - yq.z * pq.z,
            };
          };
          std::vector<drive::RewindActorPose> actors;
          actors.reserve(40);
          if (app.race) app.race->collect_rewind_actors(actors);
          if (ws.has_traffic) {
            for (const auto& c : ws.traffic.population.cars) {
              drive::RewindActorPose ap{};
              ap.kind = 1u;
              ap.id = c.id;
              const auto bit = ws.traffic.bodies.bodies.find(c.id);
              if (bit != ws.traffic.bodies.bodies.end()) {
                ap.pos = bit->second.vehicle.position();
                ap.rot = bit->second.vehicle.orientation();
                ap.vel = bit->second.vehicle.velocity();
              } else {
                ap.pos = {c.position.x, c.position.y, c.position.z};
                ap.rot = lane_quat(c.heading, c.pitch);
                ap.vel = {std::sin(c.heading) * c.speed, 0.0, std::cos(c.heading) * c.speed};
              }
              ap.steer = float(c.heading);
              ap.wheel_spin = float(c.speed);
              ap.extra0 = float(c.pitch);
              actors.push_back(ap);
            }
          }
          if (ws.has_festival) {
            for (const auto& fc : ws.festival.cars) {
              drive::RewindActorPose ap{};
              ap.kind = 2u;
              ap.id = fc.id;
              ap.pos = {fc.position.x, fc.position.y, fc.position.z};
              ap.rot = lane_quat(fc.heading, fc.pitch);
              ap.vel = {fc.vx, fc.vy, fc.vz};
              ap.steer = float(fc.heading);
              ap.wheel_spin = float(fc.speed);
              ap.extra0 = float(fc.pitch);
              actors.push_back(ap);
            }
          }
          if (!actors.empty()) rewind_buf.attach_latest_stream_actors(std::move(actors));
        }
        world_rewind_snaps[snap_id] = std::move(ws);
        prune_world_rewind();
}

void DriveSession::apply_world_rewind_scrub() {
        drive::RewindBuffer::RewindBracket br{};
        if (!rewind_buf.sampled_snapshot_bracket(br)) return;
        const auto it_a = world_rewind_snaps.find(br.snap_a);
        const auto it_b = world_rewind_snaps.find(br.snap_b);
        if (it_a == world_rewind_snaps.end() && it_b == world_rewind_snaps.end()) return;
        const WorldRewindSnapshot& ws_a = (it_a != world_rewind_snaps.end()) ? it_a->second : it_b->second;
        const WorldRewindSnapshot& ws_b = (it_b != world_rewind_snaps.end()) ? it_b->second : it_a->second;
        const double alpha = (it_a != world_rewind_snaps.end() && it_b != world_rewind_snaps.end()) ? br.alpha : 0.0;

        auto lane_quat = [](double heading, double pitch) {
          const drive::Quat yq{0, std::sin(heading * 0.5), 0, std::cos(heading * 0.5)};
          const drive::Quat pq{std::sin(-pitch * 0.5), 0, 0, std::cos(-pitch * 0.5)};
          return drive::Quat{
              yq.w * pq.x + yq.x * pq.w + yq.y * pq.z - yq.z * pq.y,
              yq.w * pq.y - yq.x * pq.z + yq.y * pq.w + yq.z * pq.x,
              yq.w * pq.z + yq.x * pq.y - yq.y * pq.x + yq.z * pq.w,
              yq.w * pq.w - yq.x * pq.x - yq.y * pq.y - yq.z * pq.z,
          };
        };
        auto lerp_angle = [](double a0, double a1, double t) {
          double d = a1 - a0;
          constexpr double kPi = 3.14159265358979323846;
          while (d > kPi) d -= 2.0 * kPi;
          while (d < -kPi) d += 2.0 * kPi;
          return a0 + d * t;
        };

        // Sample high-rate (20 Hz) world actor stream when recorded; falls back to
        // velocity-aware cubic Hermite interpolation across keyframe snapshots.
        std::vector<drive::RewindActorPose> stream_actors;
        const bool have_stream_actors = rewind_buf.sampled_actor_poses(stream_actors);
        std::unordered_map<uint32_t, const drive::RewindActorPose*> race_stream;
        std::unordered_map<uint32_t, const drive::RewindActorPose*> traffic_stream;
        std::unordered_map<uint32_t, const drive::RewindActorPose*> festival_stream;
        const drive::RewindActorPose* showcase_stream = nullptr;
        if (have_stream_actors) {
          for (const auto& ap : stream_actors) {
            if (ap.kind == 0u) race_stream.emplace(ap.id, &ap);
            else if (ap.kind == 1u) traffic_stream.emplace(ap.id, &ap);
            else if (ap.kind == 2u) festival_stream.emplace(ap.id, &ap);
            else if (ap.kind == 3u) showcase_stream = &ap;
          }
        }

        // 1. Smoothly scrub AI race rivals and Showcase aircraft.
        if (app.race && ws_a.has_race && ws_b.has_race) {
          RaceView::RewindSnapshot blended = (alpha < 0.5) ? ws_a.race : ws_b.race;
          const size_t n = blended.cars.size();
          for (size_t i = 0; i < n; ++i) {
            if (const auto sit = race_stream.find(uint32_t(i)); sit != race_stream.end()) {
              const auto& ap = *sit->second;
              drive::Vehicle::Pose p = blended.cars[i].body.pose();
              p.pos = ap.pos;
              p.rot = ap.rot;
              p.vel = ap.vel;
              p.wheels[0].steer = ap.steer;
              p.wheels[1].steer = ap.steer;
              for (size_t wi = 0; wi < 4; ++wi) p.wheels[wi].spin = ap.wheel_spin;
              blended.cars[i].body.set_pose(p);
              blended.cars[i].before = p;
            } else if (i < ws_a.race.cars.size() && i < ws_b.race.cars.size()) {
              const drive::Vehicle::Pose p = blend_vehicle_pose_hermite(
                  ws_a.race.cars[i].body.pose(), ws_b.race.cars[i].body.pose(), br.span_s, alpha);
              blended.cars[i].body.set_pose(p);
              blended.cars[i].before = p;
            }
          }
          if (ws_a.race.has_showcase && ws_b.race.has_showcase) {
            const auto& sa = ws_a.race.showcase;
            const auto& sb = ws_b.race.showcase;
            auto& sc = blended.showcase;
            sc.pose.progress_m = sa.pose.progress_m + (sb.pose.progress_m - sa.pose.progress_m) * alpha;
            sc.pose.fraction = sa.pose.fraction + (sb.pose.fraction - sa.pose.fraction) * alpha;
            sc.pose.speed_mps = sa.pose.speed_mps + (sb.pose.speed_mps - sa.pose.speed_mps) * alpha;
            sc.pose.ground_y = sa.pose.ground_y + (sb.pose.ground_y - sa.pose.ground_y) * alpha;
            sc.pose.agl_m = sa.pose.agl_m + (sb.pose.agl_m - sa.pose.agl_m) * alpha;
            sc.anim_time = sa.anim_time + (sb.anim_time - sa.anim_time) * alpha;
            sc.anim_speed_mult = sa.anim_speed_mult + (sb.anim_speed_mult - sa.anim_speed_mult) * alpha;
            sc.altitude_y = sa.altitude_y + (sb.altitude_y - sa.altitude_y) * alpha;
            sc.smoothed_pitch = sa.smoothed_pitch + (sb.smoothed_pitch - sa.smoothed_pitch) * alpha;
            sc.smoothed_roll = sa.smoothed_roll + (sb.smoothed_roll - sa.smoothed_roll) * alpha;
            if (showcase_stream) {
              sc.pose.position = {showcase_stream->pos.x, showcase_stream->pos.y, showcase_stream->pos.z};
              sc.pose.heading = showcase_stream->steer;
              sc.pose.speed_mps = showcase_stream->wheel_spin;
              sc.pose.pitch = showcase_stream->extra0;
              sc.pose.roll = showcase_stream->extra1;
              sc.pose.rotor_angle = showcase_stream->extra2;
              sc.prev_heading = sc.pose.heading;
            } else {
              const drive::Vec3 pa{sa.pose.position[0], sa.pose.position[1], sa.pose.position[2]};
              const drive::Vec3 pb{sb.pose.position[0], sb.pose.position[1], sb.pose.position[2]};
              const double cpa = std::cos(sa.pose.pitch);
              const double cpb = std::cos(sb.pose.pitch);
              const drive::Vec3 va{std::sin(sa.pose.heading) * cpa * sa.pose.speed_mps,
                                   std::sin(sa.pose.pitch) * sa.pose.speed_mps,
                                   std::cos(sa.pose.heading) * cpa * sa.pose.speed_mps};
              const drive::Vec3 vb{std::sin(sb.pose.heading) * cpb * sb.pose.speed_mps,
                                   std::sin(sb.pose.pitch) * sb.pose.speed_mps,
                                   std::cos(sb.pose.heading) * cpb * sb.pose.speed_mps};
              const drive::Vec3 p = hermite_vec3(pa, va, pb, vb, br.span_s, alpha);
              sc.pose.position = {p.x, p.y, p.z};
              sc.pose.heading = lerp_angle(sa.pose.heading, sb.pose.heading, alpha);
              sc.pose.pitch = sa.pose.pitch + (sb.pose.pitch - sa.pose.pitch) * alpha;
              sc.pose.roll = sa.pose.roll + (sb.pose.roll - sa.pose.roll) * alpha;
              sc.pose.rotor_angle = sa.pose.rotor_angle + (sb.pose.rotor_angle - sa.pose.rotor_angle) * alpha;
              sc.prev_heading = sc.pose.heading;
            }
          }
          app.race->restore_rewind(blended, false);
          app.race->set_blend(1.0);
        }

        // 2. Smoothly scrub open-world & street-race traffic.
        if (traffic && ws_a.has_traffic && ws_b.has_traffic) {
          TrafficView::RewindSnapshot blended = (alpha < 0.5) ? ws_a.traffic : ws_b.traffic;
          blended.before.clear();
          struct TrafficSampleA {
            TrafficPose pose{};
            drive::Vec3 vel{};
            double heading = 0.0;
            double pitch = 0.0;
            double speed = 0.0;
          };
          std::unordered_map<uint32_t, TrafficSampleA> map_a, map_b;
          auto fill_map = [&](const TrafficView::RewindSnapshot& src, std::unordered_map<uint32_t, TrafficSampleA>& dst) {
            dst.reserve(src.population.cars.size());
            for (const auto& c : src.population.cars) {
              TrafficSampleA s{};
              const auto bit = src.bodies.bodies.find(c.id);
              if (bit != src.bodies.bodies.end()) {
                s.pose = {bit->second.vehicle.position(), bit->second.vehicle.orientation()};
                s.vel = bit->second.vehicle.velocity();
              } else {
                s.pose = {{c.position.x, c.position.y, c.position.z}, lane_quat(c.heading, c.pitch)};
                s.vel = {std::sin(c.heading) * c.speed, 0.0, std::cos(c.heading) * c.speed};
              }
              s.heading = c.heading;
              s.pitch = c.pitch;
              s.speed = c.speed;
              dst.emplace(c.id, s);
            }
          };
          fill_map(ws_a.traffic, map_a);
          fill_map(ws_b.traffic, map_b);

          auto apply_traffic_body_pose = [&](uint32_t id, const TrafficPose& tp, const drive::Vec3& vel) {
            auto bit = blended.bodies.bodies.find(id);
            if (bit == blended.bodies.bodies.end()) return;
            auto& v = bit->second.vehicle;
            const drive::Quat cur_q = v.orientation();
            const drive::Quat inv_q{-cur_q.x, -cur_q.y, -cur_q.z, cur_q.w};
            const drive::Vec3 com_local = drive::rotate(inv_q, v.centre_of_mass() - v.position());
            drive::Vehicle::Pose p = v.pose();
            p.pos = tp.pos + drive::rotate(tp.rot, com_local);
            p.rot = tp.rot;
            p.vel = vel;
            v.set_pose(p);
          };

          for (auto& c : blended.population.cars) {
            if (const auto sit = traffic_stream.find(c.id); sit != traffic_stream.end()) {
              const auto& ap = *sit->second;
              c.position = {ap.pos.x, ap.pos.y, ap.pos.z};
              c.heading = ap.steer;
              c.pitch = ap.extra0;
              c.speed = ap.wheel_spin;
              const TrafficPose tp{ap.pos, ap.rot};
              apply_traffic_body_pose(c.id, tp, ap.vel);
              blended.before.emplace(c.id, tp);
            } else {
              const auto ait = map_a.find(c.id);
              const auto bit = map_b.find(c.id);
              if (ait != map_a.end() && bit != map_b.end()) {
                const TrafficPose tp = blend_traffic_pose_hermite(
                    ait->second.pose, ait->second.vel, bit->second.pose, bit->second.vel, br.span_s, alpha);
                const drive::Vec3 vel = ait->second.vel + (bit->second.vel - ait->second.vel) * alpha;
                c.position = {tp.pos.x, tp.pos.y, tp.pos.z};
                c.heading = lerp_angle(ait->second.heading, bit->second.heading, alpha);
                c.pitch = ait->second.pitch + (bit->second.pitch - ait->second.pitch) * alpha;
                c.speed = ait->second.speed + (bit->second.speed - ait->second.speed) * alpha;
                apply_traffic_body_pose(c.id, tp, vel);
                blended.before.emplace(c.id, tp);
              }
            }
          }
          traffic->restore_rewind(blended);
          traffic->set_blend(1.0);
        }

        // 3. Smoothly scrub roaming Festival AI & H2H rivals.
        if (festival_mgr && ws_a.has_festival && ws_b.has_festival) {
          freeroam::FestivalManager::RewindSnapshot blended = (alpha < 0.5) ? ws_a.festival : ws_b.festival;
          std::unordered_map<uint32_t, const freeroam::FestivalAiCar*> map_a, map_b;
          map_a.reserve(ws_a.festival.cars.size());
          map_b.reserve(ws_b.festival.cars.size());
          for (const auto& c : ws_a.festival.cars) map_a.emplace(c.id, &c);
          for (const auto& c : ws_b.festival.cars) map_b.emplace(c.id, &c);
          for (auto& c : blended.cars) {
            if (const auto sit = festival_stream.find(c.id); sit != festival_stream.end()) {
              const auto& ap = *sit->second;
              c.position = {ap.pos.x, ap.pos.y, ap.pos.z};
              c.heading = ap.steer;
              c.pitch = ap.extra0;
              c.speed = ap.wheel_spin;
              c.vx = ap.vel.x;
              c.vy = ap.vel.y;
              c.vz = ap.vel.z;
            } else {
              const auto ait = map_a.find(c.id);
              const auto bit = map_b.find(c.id);
              if (ait != map_a.end() && bit != map_b.end()) {
                const auto& ca = *ait->second;
                const auto& cb = *bit->second;
                const drive::Vec3 pa{ca.position.x, ca.position.y, ca.position.z};
                const drive::Vec3 pb{cb.position.x, cb.position.y, cb.position.z};
                const drive::Vec3 d = pb - pa;
                if (drive::dot(d, d) <= 62500.0) {
                  const drive::Vec3 va{ca.vx, ca.vy, ca.vz};
                  const drive::Vec3 vb{cb.vx, cb.vy, cb.vz};
                  const drive::Vec3 p = hermite_vec3(pa, va, pb, vb, br.span_s, alpha);
                  c.position = {p.x, p.y, p.z};
                  c.heading = lerp_angle(ca.heading, cb.heading, alpha);
                  c.pitch = ca.pitch + (cb.pitch - ca.pitch) * alpha;
                  c.speed = ca.speed + (cb.speed - ca.speed) * alpha;
                  c.vx = ca.vx + (cb.vx - ca.vx) * alpha;
                  c.vy = ca.vy + (cb.vy - ca.vy) * alpha;
                  c.vz = ca.vz + (cb.vz - ca.vz) * alpha;
                }
              }
            }
          }
          festival_mgr->restore_rewind(blended);
        }

        // 4. PHY-35: Restore smashable prop states at their exact recorded smash sim_time
        // as rewind scrubs past impacts (instead of snapping all props at keyframe midpoint alpha < 0.5).
        {
          auto& extra = world_rewind_extra_map()[this];
          const double scrub_t = rewind_buf.playback_time();
          world::SmashableWorld::RewindSnapshot exact_snap;
          exact_snap.broken_indices.reserve(std::max(ws_a.smashables.broken_indices.size(),
                                                     ws_b.smashables.broken_indices.size()));
          std::unordered_set<uint32_t> added;
          added.reserve(ws_a.smashables.broken_indices.size() + ws_b.smashables.broken_indices.size());
          for (uint32_t idx : ws_a.smashables.broken_indices) {
            if (added.insert(idx).second) exact_snap.broken_indices.push_back(idx);
          }
          for (uint32_t idx : ws_b.smashables.broken_indices) {
            if (added.count(idx)) continue;
            const auto tit = extra.prop_smash_time.find(idx);
            const bool broken_at_t = (tit != extra.prop_smash_time.end()) ? (tit->second <= scrub_t) : (alpha >= 0.5);
            if (broken_at_t && added.insert(idx).second) {
              exact_snap.broken_indices.push_back(idx);
            }
          }
          std::sort(exact_snap.broken_indices.begin(), exact_snap.broken_indices.end());
          if (!extra.has_last_scrub || exact_snap.broken_indices != extra.last_scrub_broken) {
            extra.last_scrub_broken = exact_snap.broken_indices;
            extra.has_last_scrub = true;
            last_rewind_smash_snap = (alpha < 0.5) ? br.snap_a : br.snap_b;
            const auto unhidden = app.smashables.restore_rewind(exact_snap);
            for (const auto& hs : unhidden) host.showroom.unhide_world_props_near(hs.pos, hs.radius);
            host.world_gather_options.hidden_positions = app.smashables.broken_hidden_positions();
            if (host.streamer) host.streamer->set_hidden_positions(host.world_gather_options.hidden_positions);
          }
        }
}

void DriveSession::restore_world_rewind(uint64_t snap_id, bool is_resume) {
        last_rewind_smash_snap = 0u;
        auto& extra = world_rewind_extra_map()[this];
        extra.has_last_scrub = false;
        extra.last_scrub_broken.clear();
        auto it = world_rewind_snaps.find(snap_id);
        if (it != world_rewind_snaps.end()) {
          const auto& ws = it->second;
          if (app.race && ws.has_race) {
            app.race->restore_rewind(ws.race, is_resume && rewind_buf.lap_uncertified());
            app.audio_host.clear_codriver();
          }
          if (traffic && ws.has_traffic) traffic->restore_rewind(ws.traffic);
          if (festival_mgr && ws.has_festival) festival_mgr->restore_rewind(ws.festival);
          if (app.skill_tracker && ws.has_skills) app.skill_tracker->restore_rewind(ws.skills);
          const auto unhidden = app.smashables.restore_rewind(ws.smashables);
          for (const auto& hs : unhidden) host.showroom.unhide_world_props_near(hs.pos, hs.radius);
          host.world_gather_options.hidden_positions = app.smashables.broken_hidden_positions();
          if (host.streamer) host.streamer->set_hidden_positions(host.world_gather_options.hidden_positions);
          if (is_resume) {
            // Drop recorded smash times for props restored back to intact so re-smashing
            // after resume records the fresh post-rewind sim_time.
            std::unordered_set<uint32_t> still_broken(ws.smashables.broken_indices.begin(),
                                                      ws.smashables.broken_indices.end());
            for (auto pit = extra.prop_smash_time.begin(); pit != extra.prop_smash_time.end();) {
              pit = still_broken.count(pit->first) ? std::next(pit) : extra.prop_smash_time.erase(pit);
            }
          }
          // AI-54: Restore finish cannon celebration state (preventing leaked VFX/crowd roar
          // when rewinding back past the finish cannon trigger).
          if (auto cit = extra.celebrations.find(snap_id); cit != extra.celebrations.end()) {
            race_celebration = cit->second;
            if (!race_celebration.finish_triggered) {
              app.audio_host.set_crowd_excitement(0.0f);
            }
          } else {
            race_celebration.reset();
            app.audio_host.set_crowd_excitement(0.0f);
          }
          car_damage = ws.car_damage;
          const drive::DamageMultipliers dm = car_damage.multipliers();
          // PHY-29: Restore all fields of DamageMods cleanly on rewind restore.
          drive::Vehicle::DamageMods vdm;
          vdm.engine_torque = dm.engine_torque;
          vdm.shift_time_add = dm.shift_time_add;
          vdm.shift_time_scale = dm.shift_time_scale;
          vdm.aero_downforce_front = dm.aero_downforce_front;
          vdm.aero_downforce_rear = dm.aero_downforce_rear;
          vdm.brake_power_axle = dm.brake_power_axle;
          vdm.clutch_capacity = dm.clutch_capacity;
          vdm.brake_power = dm.brake_power;
          vdm.aero_drag = dm.aero_drag;
          vdm.aero_downforce = 1.0;  // front/rear factors carry it
          vdm.tyre_grip = dm.tyre_grip;
          vdm.suspension_scale = dm.suspension_scale;
          vdm.steer_pull_rad = dm.steer_pull_rad;
          vdm.engine_damage = car_damage.mechanical() ? car_damage.engine_damage : 0.0;
          vdm.sputter_full_rate = car_damage.mode == drive::DamageMode::kSimulation;
          vdm.mechanical_damage = car_damage.mechanical();
          vehicle.set_damage_mods(vdm);
          host.showroom.set_damage_state(car_damage);
          clear_detached_car_parts(this);
          host.showroom.clear_detached_part_transforms();
        } else {
          race_celebration.reset();
          app.audio_host.set_crowd_excitement(0.0f);
          app.smashables.clear_debris();
          clear_detached_car_parts(this);
          host.showroom.clear_detached_part_transforms();
        }
        prune_world_rewind();
        if (is_resume) have_prev_speed_pos = false;
        sync_rewind_guard(this, &host, app.car, vehicle.time());
}

namespace {

// `authored`: a cutscene's PlacePlayerCar. The original keeps the authored
// x/z and heading and drops the car onto the surface nearest the authored
// height (any surface facing up, not only road), so the cutscene's cameras
// frame it where they were authored; the road search below would move it.
void prime_world_and_snap_impl(DriveSession& s, std::array<double, 3> target_pos, double target_heading,
                               bool authored) {
  const auto t0 = std::chrono::steady_clock::now();
  double px = target_pos[0];
  double py = target_pos[1];
  double pz = target_pos[2];
  double ph = target_heading;

  if (s.host.streamer) {
    const double prime_radius = std::max(100.0, s.host.streamer->regather_distance());
    auto sync_prime_at = [&](double cx, double cz) {
      s.host.streamer->clear_preload();
      const bool resident_ok =
          s.host.streamer->gathers() > 0 &&
          std::hypot(cx - s.host.streamer->centre_x(), cz - s.host.streamer->centre_z()) <= prime_radius;
      const bool target_ok =
          !s.host.streamer->gathering() ||
          std::hypot(cx - s.host.streamer->target_x(), cz - s.host.streamer->target_z()) <= prime_radius;
      const bool forced_regather = s.host.streamer->has_forced_regather();
      // Fast-path: resident world already covers (cx, cz) within the regather radius,
      // no forced hidden-set regather (e.g. barn doors/derelict swap) is pending, and
      // any in-flight async gather is also targeting the same area.
      if (resident_ok && target_ok && !forced_regather) return;
      bool any_changed = false;
      for (int wait_i = 0; wait_i < 2000 && s.host.streamer->gathering(); ++wait_i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        bool ch = false;
        s.host.streamer->update(cx, cz, &ch, &s.app.error);
        any_changed = any_changed || ch;
      }
      s.host.streamer->set_async(false);
      const double dist_centre = std::hypot(cx - s.host.streamer->centre_x(), cz - s.host.streamer->centre_z());
      if (s.host.streamer->gathers() == 0 || dist_centre > prime_radius || forced_regather ||
          s.host.streamer->has_forced_regather()) {
        if (s.host.free_roam) s.host.hidden_sent = s.host.free_roam->hidden();
        s.host.world_gather_options.hidden = s.host.hidden_sent;
        s.host.world_gather_options.hidden_positions = s.app.smashables.broken_hidden_positions();
        s.host.streamer->set_hidden(s.host.hidden_sent);
        s.host.streamer->set_hidden_positions(s.host.world_gather_options.hidden_positions);
        bool ch = false;
        s.host.streamer->update(cx, cz, &ch, &s.app.error);
        any_changed = any_changed || ch;
      }
      s.host.streamer->set_async(s.host.streamer_async);
      if (any_changed && s.host.streamer->prepared()) {
        s.host.ground = &s.host.streamer->ground();
        s.host.follower.set_ground(&s.host.streamer->ground());
        s.host.set_staged_world();
      }
    };

    auto raycast_ground = [&](double rx, double ry_hint, double rz, double& out_y, drive::Hit& out_hit) -> bool {
      const double y_from = ry_hint + 25.0;
      if (s.host.streamer->ground().raycast({rx, y_from, rz}, {0, -1, 0}, 60.0, out_hit)) {
        out_y = y_from - out_hit.distance;
        return true;
      }
      if (s.host.streamer->ground().raycast({rx, 2000.0, rz}, {0, -1, 0}, 4000.0, out_hit)) {
        out_y = 2000.0 - out_hit.distance;
        return true;
      }
      return false;
    };

    auto is_drivable_road = [&](const drive::Hit& hit) -> bool {
      if (hit.normal.y < 0.7) return false;
      const auto& surfs = s.host.collision.surfaces();
      if (hit.surface >= 0 && size_t(hit.surface) < surfs.size()) {
        return surfs[size_t(hit.surface)].off_roadness < 0.5f;
      }
      return hit.surface <= 1;
    };

    sync_prime_at(px, pz);

    if (authored) {
      // Down from just above the authored height, and from high up: the hit
      // nearest the authored height that faces up wins.
      double best_y = py, best_d = 1e30;
      for (const double from : {py + 3.0, py + 1000.0}) {
        drive::Hit h{};
        if (!s.host.streamer->ground().raycast({px, from, pz}, {0, -1, 0}, 2000.0, h) || h.normal.y < 0.2) continue;
        const double y = from - h.distance;
        if (std::abs(y - py) < best_d) {
          best_d = std::abs(y - py);
          best_y = y;
        }
      }
      py = best_y + 0.03;
    }

    double hit_y = py;
    drive::Hit hit{};
    const bool direct_hit = !authored && raycast_ground(px, py, pz, hit_y, hit);
    if (authored) {
    } else if (direct_hit && is_drivable_road(hit)) {
      py = hit_y + 0.03;
    } else {
      world::Spawn sp;
      if (world::find_spawn(s.host.streamer->mesh(), px, pz, sp, &ph)) {
        px = sp.position[0];
        pz = sp.position[2];
        ph = sp.heading;
        if (std::hypot(px - s.host.streamer->centre_x(), pz - s.host.streamer->centre_z()) > prime_radius) {
          sync_prime_at(px, pz);
        }
        double snap_y = sp.position[1];
        drive::Hit snap_hit{};
        if (raycast_ground(px, sp.position[1], pz, snap_y, snap_hit)) {
          py = snap_y + 0.03;
        } else {
          py = sp.position[1] + 0.03;
        }
        const drive::Vec3 p{px, py, pz};
        if (world::wall_between(s.host.streamer->ground(), p, p.x + 10.0 * std::sin(ph),
                                p.z + 10.0 * std::cos(ph))) {
          ph = std::remainder(ph + 3.14159265358979323846, 2.0 * 3.14159265358979323846);
        }
      } else if (direct_hit) {
        py = hit_y + 0.03;
      }
    }
  }

  s.vehicle.reset(drive::Vec3{px, py, pz}, ph);
  s.host.start = {px, py, pz};
  s.host.start_heading = ph;
  s.have_touch = true;
  s.last_touch_y = s.vehicle.position().y;
  s.camera_pull = CameraPull{};
  if (s.have_rig) s.rig.restart();
  s.rig_accel.reset();
  s.drawn_before = s.vehicle.pose();
  s.rewind_buf.reset_history(s.vehicle.time());
  s.world_rewind_snaps.clear();
  sync_rewind_guard(&s, &s.host, s.app.car, s.vehicle.time());
  s.host.showroom.invalidate_dyn_env();
  s.place_world();
  std::printf("campaign teleport: primed world at (%.2f, %.2f, %.2f) heading %.4f rad%s in %.0f ms\n", px, py, pz, ph,
              authored ? " (as authored)" : "",
              std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
}

}  // namespace

void prime_world_and_snap_vehicle(DriveSession& s, std::array<double, 3> target_pos, double target_heading) {
  prime_world_and_snap_impl(s, target_pos, target_heading, false);
}

void prime_world_and_place_vehicle_as_authored(DriveSession& s, std::array<double, 3> target_pos,
                                               double target_heading) {
  prime_world_and_snap_impl(s, target_pos, target_heading, true);
}

void prime_world_at(DriveSession& s, double x, double z) {
  // Streams the world around (x, z) without moving the car: an immediate
  // cutscene camera anchor or synchronous (headless) preload.
  if (!s.host.streamer) return;
  const auto t0 = std::chrono::steady_clock::now();
  const double prime_radius = std::max(100.0, s.host.streamer->regather_distance());
  s.host.streamer->clear_preload();
  const bool resident_ok =
      s.host.streamer->gathers() > 0 &&
      std::hypot(x - s.host.streamer->centre_x(), z - s.host.streamer->centre_z()) <= prime_radius;
  const bool target_ok =
      !s.host.streamer->gathering() ||
      std::hypot(x - s.host.streamer->target_x(), z - s.host.streamer->target_z()) <= prime_radius;
  const bool forced_regather = s.host.streamer->has_forced_regather();
  if (resident_ok && target_ok && !forced_regather) {
    std::printf("cutscene preload: (%.1f, %.1f) already resident (0 ms)\n", x, z);
    return;
  }
  bool any_changed = false;
  for (int wait_i = 0; wait_i < 2000 && s.host.streamer->gathering(); ++wait_i) {
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
    bool ch = false;
    s.host.streamer->update(x, z, &ch, &s.app.error);
    any_changed = any_changed || ch;
  }
  s.host.streamer->set_async(false);
  const double dist_centre = std::hypot(x - s.host.streamer->centre_x(), z - s.host.streamer->centre_z());
  if (s.host.streamer->gathers() == 0 || dist_centre > prime_radius || forced_regather ||
      s.host.streamer->has_forced_regather()) {
    if (s.host.free_roam) s.host.hidden_sent = s.host.free_roam->hidden();
    s.host.world_gather_options.hidden = s.host.hidden_sent;
    s.host.world_gather_options.hidden_positions = s.app.smashables.broken_hidden_positions();
    s.host.streamer->set_hidden(s.host.hidden_sent);
    s.host.streamer->set_hidden_positions(s.host.world_gather_options.hidden_positions);
    bool ch = false;
    s.host.streamer->update(x, z, &ch, &s.app.error);
    any_changed = any_changed || ch;
  }
  s.host.streamer->set_async(s.host.streamer_async);
  if (any_changed && s.host.streamer->prepared()) {
    s.host.ground = &s.host.streamer->ground();
    s.host.follower.set_ground(&s.host.streamer->ground());
    s.host.set_staged_world();
  }
  std::printf("cutscene preload: primed world at (%.1f, %.1f) in %.0f ms\n", x, z,
              std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
}

void preload_world_at_async(DriveSession& s, double x, double z) {
  // Advisory cutscene preload (CPrepareCutscene / next-cutscene lookahead):
  // keeps async streaming enabled so the main thread does not stall during
  // movies, loading screens, or lead-in cutscenes. Headless / sync runs fall
  // back to the deduplicated synchronous prime.
  if (!s.host.streamer) return;
  if (!s.host.streamer_async || s.app.headless || s.host.streamer->gathers() == 0) {
    prime_world_at(s, x, z);
    return;
  }
  const double prime_radius = std::max(100.0, s.host.streamer->regather_distance());
  const double dist_target = std::hypot(x - s.host.streamer->target_x(), z - s.host.streamer->target_z());
  if (s.host.streamer->preload_async(x, z)) {
    if (dist_target <= prime_radius) {
      std::printf("cutscene preload: (%.1f, %.1f) already resident/in-flight (%.0f m, 0 ms)\n", x, z, dist_target);
    } else {
      std::printf("cutscene preload: queued async gather at (%.1f, %.1f) (%.0f m away, 0 ms)\n", x, z, dist_target);
    }
  }
}

}  // namespace carview
