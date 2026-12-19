#include "drive_session.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <deque>
#include <string>
#include <vector>

#include "campaign_ui.h"
#include "cars/livery.h"
#include "first_time_career_ui.h"
#include "fh1data/xds.h"
#include "hub_scene.h"
#include "pause_screen.h"
#include "perf_overlay.h"
#include "race_screens.h"
#include "ui4_chrome.h"
#include "ui_widgets.h"

namespace carview {

namespace {

// Draws a titled retail disc menu on H_GENERIC_TITLE (kGridMenuScene) with up to 7
// windowed rows and hit zones remapped to the caller's full row indices.
bool draw_generic_title_scene(ui::List& l, float w, float h, const std::string& mini_title,
                              const std::string& main_title, const std::vector<std::string>& rows, int selected,
                              const std::vector<std::pair<std::string, std::string>>& prompts,
                              const std::string& detail_line = {}) {
  SceneScreen sc(carview::kGridMenuScene);
  if (!sc.ok()) return false;
  const SceneFrame f = SceneScreen::frame(w, h);
  const SceneDraw& sd = sc.scene();
  sc.bindings().fit_text = false;
  sc.hide(sc.node("ButtonBar"));

  auto fit_title_tapes = [&](int group, float width_px, uint32_t tint) {
    if (group < 0) return;
    for (int c : sd.children_of(group)) {
      std::string low(sd.object_name(c));
      for (char& ch : low) ch = char(std::tolower(static_cast<unsigned char>(ch)));
      if (low.find("crisp") != std::string::npos || low.find("smudge") != std::string::npos) {
        if (low.find("right") == std::string::npos) sc.at(c).visible_width = width_px;
        sc.at(c).tint = tint;
      } else if (low.find("dirt") != std::string::npos) {
        sc.at(c).tint = tint;
      }
    }
  };
  auto up_str = [](std::string s) {
    for (char& ch : s) ch = char(std::toupper(static_cast<unsigned char>(ch)));
    return s;
  };
  constexpr uint32_t kTapeBlack = 0xFF141418u;
  constexpr uint32_t kTapePink = 0xFFFF0066u;
  constexpr float kTitleTapePad = 64.0f;
  constexpr float kTitleTapeEnd = 30.0f;

  const std::string mini_u = up_str(mini_title);
  const std::string main_u = up_str(main_title);
  const int mini_n = sc.node("MiniTape");
  const int main_n = sc.node("TitleTapeText");
  sc.text(mini_n, mini_u);
  sc.text(main_n, main_u);
  if (mini_n >= 0) fit_title_tapes(sc.node("MiniTitle"), sd.measure(mini_n, mini_u) + kTitleTapePad, kTapeBlack);
  if (main_n >= 0) {
    const float tw = sd.measure(main_n, main_u);
    fit_title_tapes(sc.node("MainTitle"), tw + kTitleTapePad, kTapePink);
    if (const int right = sc.node("MainTitle/Crisp_right"); right >= 0) {
      const auto rr = sd.rect(right);
      const float shown = std::min(tw + kTitleTapePad, rr[2] - rr[0]);
      sc.at(right).dx = sd.at(main_n)[0] + tw + kTitleTapeEnd - (rr[0] + shown);
    }
    sc.hide(sc.node("MainTitle/Crisp/specular"));
  }

  const int total = int(rows.size());
  const int clamped_sel = total > 0 ? std::clamp(selected, 0, total - 1) : 0;
  const int first = carview::window_first(clamped_sel, total, 7);
  std::vector<std::string> win_rows;
  const int end = std::min(total, first + 7);
  win_rows.reserve(size_t(std::max(0, end - first)));
  for (int i = first; i < end; ++i) win_rows.push_back(rows[size_t(i)]);

  ui::List tmp_hits;
  carview::bind_menu_rows(sc, tmp_hits, f, win_rows, clamped_sel - first);
  for (const auto& hz : tmp_hits.hits()) {
    l.add_hit(hz.x0, hz.y0, hz.x1, hz.y1, hz.group, hz.group == ui::kHitRow ? (hz.index + first) : hz.index);
  }
  sc.draw(l, f);

  if (!detail_line.empty()) {
    const float u = std::max(0.5f, h / 720.0f);
    const auto ts = ui4::style(ui::Font::kB, 14.0f * u, ui4::kWhite, ui::Align::kLeft, true);
    const float bx = 86.0f * u;
    const float by = h - 98.0f * u;
    const float bw = std::min(w - 172.0f * u, ui::List::measure(detail_line, ts) + 28.0f * u);
    l.rect(bx, by, bx + bw, by + 30.0f * u, ui::rgba(14, 15, 20, 195));
    l.text(bx + 14.0f * u, by + 7.0f * u, detail_line, ts);
  }
  std::vector<ui4::Prompt> bar_prompts;
  bar_prompts.reserve(prompts.size());
  for (const auto& [btn, lbl] : prompts) bar_prompts.push_back({btn.c_str(), lbl.c_str()});
  ui4::button_bar(l, bar_prompts, w, h);
  return true;
}

// AI-64: Resolve per-difficulty PR Stunt targets matching PrStuntSession::start().
int pr_stunt_difficulty_tier(race::Difficulty diff) { return std::clamp(int(diff), 0, 2); }

double pr_stunt_target_mph(const freeroam::PrStunt& st, race::Difficulty diff) {
  const int tier = pr_stunt_difficulty_tier(diff);
  return st.target_mph_tiers[size_t(tier)] > 0.0 ? st.target_mph_tiers[size_t(tier)] : st.target_mph;
}

int pr_stunt_target_points(const freeroam::PrStunt& st, race::Difficulty diff) {
  const int tier = pr_stunt_difficulty_tier(diff);
  return st.target_points_tiers[size_t(tier)] > 0 ? st.target_points_tiers[size_t(tier)] : st.target_points;
}

double pr_stunt_time_limit_s(const freeroam::PrStunt& st, race::Difficulty diff) {
  const int tier = pr_stunt_difficulty_tier(diff);
  return st.time_limit_tiers[size_t(tier)] > 0.0 ? st.time_limit_tiers[size_t(tier)] : st.time_limit_s;
}

// AI-35: Snapshot the player's active showroom paint state when entering Autoshow so
// backing out after previewing swatches on the same car model restores paint/livery cleanly.
struct AutoshowPaintGuard {
  const DriveSession* owner = nullptr;
  const Showroom* sr = nullptr;
  std::string car_media;
  size_t colour_index = 0;
  bool active = false;
  bool mutated = false;
};
AutoshowPaintGuard g_as_paint_guard{};
const Showroom* g_last_as_sr = nullptr;
std::string g_last_as_media;
size_t g_last_as_col = SIZE_MAX;
carview::AutoshowPaintFinish g_last_as_fin = carview::AutoshowPaintFinish::kFactory;

}  // namespace

ShowroomFrame DriveSession::drive_frame(float aspect, double dt) {
        if (have_rig && !app.front) {
          bool interior = false;
          double d = 0;
          ShowroomFrame f = rig_frame(rig, info, vehicle, host.ground, rig_accel, dt, aspect, host.renderer.reverse_z(), &interior,
                                      &d, &last_cam_view, &host.collision, cam_car_coll_long, cam_car_coll_lat,
                                      &cam_prev_wheel_comp, &host.cam_proj);
          have_cam_view = true;
          cockpit_steer_kick_rad = float(last_cam_view.steering_wheel_kick);
          // CarCollision is a pulse (SPEC-CAMERAS, layers): the frame's
          // impact reaches the layers once, then is spent.
          cam_car_coll_long = 0.0;
          cam_car_coll_lat = 0.0;
          if (rig.mode() == drive::CameraMode::kFollowLow || rig.mode() == drive::CameraMode::kFollowHigh) {
            rig_min_distance = std::min(rig_min_distance, d);
            rig_max_distance = std::max(rig_max_distance, d);
          }
          // BumperHigh hides the car; Cockpit/Hood/Follow draw it.
          host.showroom.set_draw_car(rig.mode() != drive::CameraMode::kBumper);
          return f;
        }
        host.showroom.set_draw_car(true);
        return chase_frame(info, vehicle, aspect, app.front, host.ground, &camera_pull, dt, host.renderer.reverse_z(), &host.cam_proj);
}

std::string DriveSession::race_banner() {
        if (!app.race) return {};
        return app.race->player_finished() && !app.headless ? app.race->banner() + "  A/Enter continue  Y restart" : app.race->banner();
}

int DriveSession::affinity_discount_pct() {
        if (!app.have_prog_tables) return 0;
        const int64_t mid = current_make_id();
        const auto it = app.career.make_affinity_xp.find(mid);
        const int axp = it == app.career.make_affinity_xp.end() ? 0 : it->second;
        return int(std::lround(app.prog_tables.affinity_discount_for_xp(axp) * 100.0));
}

int DriveSession::discount() {
        // Retail FH1 discounts upgrade parts via Discount Signs (0..100%) only,
        // without double-stacking Manufacturer Affinity on upgrade prices.
        return freeroam::upgrade_discount(host.free_roam ? host.free_roam->signs_found() : int(app.saved.signs_found.size()));
}

void DriveSession::current_car_info(int64_t& out_car_id, int& out_class_id) {
        out_car_id = 0, out_class_id = 2;
        if (app.have_garage) {
          const std::string cur_low = lower_ascii(app.car);
          auto matches_cur = [&](const garage::Car& gc) {
            auto it = app.baked_ids.find(gc.car_id);
            return it != app.baked_ids.end() && lower_ascii(it->second) == cur_low;
          };
          const garage::Car* match = nullptr;
          if (const garage::Car* sc = app.career_garage.selected_car(); sc && matches_cur(*sc)) {
            match = sc;
          } else {
            for (const auto& gc : app.career_garage.cars) {
              if (matches_cur(gc)) {
                match = &gc;
                break;
              }
            }
          }
          if (match) {
            out_car_id = match->car_id;
            out_class_id =
                app.class_bands.empty() ? match->class_id : garage::class_of(match->performance_index, app.class_bands);
            return;
          }
        }
        if (app.have_career_catalog) {
          if (const auto* spec = app.career_catalog.find_car_by_media(app.car)) {
            out_car_id = spec->car_id;
            out_class_id = app.class_bands.empty() ? spec->stock_class : garage::class_of(spec->stock_pi, app.class_bands);
          }
        }
}

void DriveSession::rebuild_outpost_hub() {
        outpost_hub_items.clear();
        const freeroam::Outpost* op = app.have_outposts ? app.outposts.find_outpost(outpost_hub_id) : nullptr;
        if (!op) return;
        const drive::Vec3 at = vehicle.position();
        for (const freeroam::PrStunt* st : app.outposts.stunts_for_outpost(op->id)) {
          const bool done = app.outpost_progress.is_stunt_completed(st->id);
          OutpostHubItem item;
          item.kind = OutpostHubItem::kPrStunt;
          item.ref_id = st->id;
          item.label = std::string(freeroam::pr_stunt_kind_name(st->kind)) + ": " + st->title + (done ? "  [DONE]" : "");
          item.detail_title = st->title;
          item.detail_lines.push_back(std::string("TYPE: ") + freeroam::pr_stunt_kind_name(st->kind));
          item.detail_lines.push_back(st->instruction);
          if (st->kind == freeroam::PrStuntKind::kSpeed) {
            const double tgt_mph = pr_stunt_target_mph(*st, app.race_options.difficulty);
            item.detail_lines.push_back("TARGET SPEED: " + carview::format_speed_unit(tgt_mph, app.metric_units, false));
          } else if (st->kind == freeroam::PrStuntKind::kSkill) {
            const int tgt_pts = pr_stunt_target_points(*st, app.race_options.difficulty);
            item.detail_lines.push_back("TARGET SCORE: " + carview::thousands(tgt_pts) + " SKILL PTS");
          } else {
            item.detail_lines.push_back("OBJECTIVE: REACH LANDMARK & SNAP PHOTO [P]");
          }
          const double tlim_s = pr_stunt_time_limit_s(*st, app.race_options.difficulty);
          if (tlim_s > 0.0) {
            item.detail_lines.push_back("TIME LIMIT: " + std::to_string(int(std::lround(tlim_s))) + " SEC");
          }
          // A PR stunt pays no credits or popularity: it lowers the outpost's fast-travel price.
          item.detail_lines.push_back("REWARD: FAST TRAVEL DISCOUNT");
          item.detail_lines.push_back(done ? "STATUS: COMPLETED (REPLAYABLE)" : "STATUS: NEW PR STUNT");
          outpost_hub_items.push_back(std::move(item));
        }
        {
          OutpostHubItem item;
          item.kind = OutpostHubItem::kGarage;
          item.label = "CHANGE CAR / GARAGE";
          item.detail_title = "HORIZON GARAGE";
          item.detail_lines = {"SWAP TO ANY OWNED CAR AT THIS OUTPOST",
                               "CARS AVAILABLE: " + std::to_string(app.baked_cars.size())};
          outpost_hub_items.push_back(std::move(item));
        }
        {
          OutpostHubItem item;
          item.kind = OutpostHubItem::kNearbyEvents;
          item.label = "NEARBY FESTIVAL EVENTS";
          item.detail_title = "EVENTS & RACE CENTRAL";
          item.detail_lines = {"BROWSE UNLOCKED COLORADO EVENTS AND", "STREET RACES FROM THIS REGIONAL OUTPOST"};
          outpost_hub_items.push_back(std::move(item));
        }
        {
          OutpostHubItem item;
          item.kind = OutpostHubItem::kFastTravelFestival;
          item.label = "FAST TRAVEL: HORIZON FESTIVAL";
          item.dest_x = world::kSpawnX;
          item.dest_z = world::kSpawnZ;
          const double dist_m = std::hypot(item.dest_x - at.x, item.dest_z - at.z);
          const std::string dist_line =
              "DISTANCE: " + carview::format_distance_unit(dist_m, app.metric_units) + "   •   0 CR";
          item.detail_title = "HORIZON FESTIVAL";
          item.detail_lines = {"RETURN TO RACE CENTRAL, AUTOSHOW,", "DAK'S GARAGE AND THE PAINT SHOP", dist_line};
          outpost_hub_items.push_back(std::move(item));
        }
        for (const auto& other : app.outposts.outposts) {
          if (other.id == op->id) continue;
          if (!app.outpost_progress.is_outpost_discovered(other.id)) continue;
          OutpostHubItem item;
          item.kind = OutpostHubItem::kFastTravelOutpost;
          item.ref_id = other.id;
          item.label = "FAST TRAVEL: " + other.display_name;
          item.dest_x = other.spawn.x;
          item.dest_z = other.spawn.z;
          const double dist_m = std::hypot(item.dest_x - at.x, item.dest_z - at.z);
          const int64_t ft_cost = outpost_travel_fee(other.id);  // the map's fee
          const std::string dist_line =
              "DISTANCE: " + carview::format_distance_unit(dist_m, app.metric_units) + "   •   " +
              carview::thousands(std::max<int64_t>(0, ft_cost)) + " CR";
          item.detail_title = other.display_name;
          item.detail_lines = {"FAST TRAVEL DIRECTLY TO THIS REGIONAL", "HORIZON OUTPOST", dist_line};
          outpost_hub_items.push_back(std::move(item));
        }
        if (outpost_hub_pick >= outpost_hub_items.size()) outpost_hub_pick = 0;
}

void DriveSession::open_outpost_hub(const std::string& id) {
        if (!app.have_outposts) return;
        const freeroam::Outpost* op = app.outposts.find_outpost(id);
        if (!op) return;
        // AI-72: Persist discovery immediately when an outpost is discovered via the World Map.
        if (app.outpost_progress.discover_outpost(op->id)) save_due = true;
        if ((app.saved.ach.festival_venues & drive::AchievementSignals::kMarketplace) == 0u) {
          app.saved.ach.festival_venues |= drive::AchievementSignals::kMarketplace;
          save_due = true;
        }
        outpost_hub_id = op->id;
        outpost_hub_pick = 0;
        rebuild_outpost_hub();
        outpost_hub_open = true;
}

void DriveSession::set_hud(int win_w, int win_h, const std::string& banner, const PauseMenu* menu) {
        const carview::modern::HudLayout hl = carview::modern::hud_layout(
            float(win_w), float(win_h), host.active_graphics.hud_lock_16_9, host.active_graphics.hud_scale,
            host.active_graphics.safe_zone);
        host.renderer.set_hud_layout(hl);
        last_hud_vp = {float(win_w), float(win_h), hl.origin_x, hl.origin_y, hl.scale, hl.virtual_w, hl.virtual_h};
        const int width = std::max(1, int(std::lround(hl.virtual_w)));
        const int height = std::max(1, int(std::lround(hl.virtual_h)));
        HudState st;
        st.banner = banner;
        std::string detail_title;
        std::vector<std::string> detail_lines;
        if (menu) menu->fill(st);
        // events_page and settings_page render directly via draw_events_ui4 / draw_settings_ui4
        // after clearing `list`; skip filling unused legacy st.menu vectors for them.
        if (outpost_hub_open) {
          const freeroam::Outpost* op = app.have_outposts ? app.outposts.find_outpost(outpost_hub_id) : nullptr;
          st.menu_title = (op ? op->display_name : std::string("HORIZON OUTPOST")) + ": ENTER SELECT   ESC BACK";
          st.menu.clear();
          for (const auto& item : outpost_hub_items) st.menu.push_back(item.label);
          st.menu_selected = outpost_hub_items.empty() ? 0 : int(std::min(outpost_hub_pick, outpost_hub_items.size() - 1));
          if (!outpost_hub_items.empty()) {
            detail_title = outpost_hub_items[size_t(st.menu_selected)].detail_title;
            detail_lines = outpost_hub_items[size_t(st.menu_selected)].detail_lines;
          }
        }
        if (garage_open) {
          st.menu_title = "GARAGE (" + std::to_string(app.baked_cars.size()) + " CARS): ENTER DRIVE   ESC BACK";
          st.menu.clear();
          const int n = int(app.baked_cars.size());
          const size_t gp = n > 0 ? std::min(garage_pick, size_t(n - 1)) : 0;
          const int first = std::clamp(int(gp) - 3, 0, std::max(0, n - 7));
          for (int i = first; i < std::min(n, first + 7); ++i) {
            std::string label = carview::car_name(app.baked_cars[size_t(i)]);
            if (app.have_garage && size_t(i) < app.pick_ids.size()) {
              if (const garage::Car* gc = app.career_garage.find(app.pick_ids[size_t(i)]); gc && !app.class_bands.empty()) {
                const std::string cls = app.class_bands[size_t(garage::class_of(gc->performance_index, app.class_bands))].name;
                label = "[" + cls + " " + std::to_string(garage::shown_index(gc->performance_index, app.class_bands)) + "]  " +
                        label + (gc->id == app.career_garage.selected ? "  (ACTIVE)" : "");
              }
            }
            st.menu.push_back(label);
          }
          st.menu_selected = n > 0 ? int(gp) - first : 0;
        }
        if (shop.is_open() && app.headless)
          shop.fill(app.class_bands, discount(), app.career.credits, st.menu_title, st.menu, st.menu_selected);
        if (autoshow.is_open()) autoshow.fill(app.class_bands, app.career.credits, st.menu_title, st.menu, st.menu_selected);
        if (career_page.is_open()) career_page.fill(st.menu_title, st.menu, st.menu_selected);
        // An option page lasts only as long as the settings page it rides on.
        if (!settings_page.is_open()) options_page = carview::OptionsPage::kNone;
        if (!career_page.is_open()) stats_tab = -1;
        if (paint_open) {
          st.menu_title = "PAINT SHOP (FREE): LEFT/RIGHT PREVIEW   ENTER APPLY";
          st.menu.clear();
          const auto& rows = host.showroom.colours();
          const size_t first = paint_pick >= 4 ? paint_pick - 4 : 0;
          for (size_t i = first; i < paint_order.size() && i < first + 9; ++i) {
            const auto& c = rows[paint_order[i]];
            char line[96];
            std::snprintf(line, sizeof line, "COLOUR %lld  #%06X%s%s%s", static_cast<long long>(c.sequence), c.rgb,
                          c.metallic ? "  METALLIC" : "", c.has_stripe ? "  STRIPE" : "",
                          paint_order[i] == paint_before ? "  (CURRENT)" : "");
            st.menu.push_back(line);
          }
          st.menu_selected = int(paint_pick - first);
        }
        st.kmh = vehicle.speed() * 3.6;
        st.gear = vehicle.gear();
        st.rpm = vehicle.rpm();
        st.redline_rpm = vehicle.params().redline_rpm;
        st.abs = vehicle.abs_active();
        carview::DriveHud d;
        d.time = app.show_title ? title_orbit_time : vehicle.time();
        const double dial_dt = d.time - dial_trail_last_t;
        if (dial_trail_last_t >= 0.0 && dial_dt > 1e-4 && dial_dt < 0.5) {
          dial_trail_rate += (((st.rpm - dial_trail_last_rpm) / dial_dt) - dial_trail_rate) * std::min(1.0, dial_dt * 10.0);
        } else if (dial_dt < 0.0 || dial_dt >= 0.5) {
          dial_trail_rate = 0.0;
        }
        dial_trail_last_rpm = st.rpm;
        dial_trail_last_t = d.time;
        d.kmh = st.kmh, d.rpm = st.rpm, d.rpm_rate = dial_trail_rate, d.redline_rpm = st.redline_rpm, d.gear = st.gear, d.abs = st.abs,
        d.tcs = vehicle.tcs_active(), d.stm = vehicle.stm_active();
        const auto va = vehicle.assists();
        d.abs_enabled = (va.braking != 2);
        d.tcs_enabled = va.traction_control;
        d.stm_enabled = va.stability_control;
        static carview::AssistFlashLatch s_assist_latch;
        if (app.show_title) s_assist_latch.reset();
        s_assist_latch.update(d.time, d.abs, d.tcs, d.stm);
        d.abs_flash_timer = s_assist_latch.abs_timer;
        d.tcs_flash_timer = s_assist_latch.tcs_timer;
        d.stm_flash_timer = s_assist_latch.stm_timer;
        {
          const int kf_count = rewind_buf.keyframe_count();
          const double oldest_t = kf_count > 0 ? rewind_buf.keyframe(0).replay_time : 0.0;
          const double latest_t = kf_count > 0 ? std::max(vehicle.time(), rewind_buf.keyframe(kf_count - 1).replay_time) : 0.0;
          const double pb_t = rewind_buf.active() ? rewind_buf.playback_time() : latest_t;
          const auto rw_sc = carview::compute_rewind_scrubber(
              kf_count, drive::RewindConfig::kMaxKeyframes, rewind_buf.selected_slot(), oldest_t, latest_t, pb_t, d.time);
          d.rewind_buffer_fraction = rw_sc.buffer_fraction;
          d.rewind_slot = rw_sc.current_slot;
          d.rewind_total_slots = rw_sc.total_slots;
          d.rewind_seconds_remaining = rw_sc.seconds_remaining;
        }
        d.has_boost = vehicle.params().has_turbo || vehicle.params().has_supercharger;
        d.boost_psi = vehicle.boost_psi();
        d.boost_max_psi = vehicle.params().boost_max_psi;
        d.speedo_mode = live_hud_speedo_mode;
        d.hud = live_hud;
        d.club_tag = app.saved.car_club_tag;
        // Barn Find proximity radar: signal strength [0..1] when driving inside an active rumour circle.
        if (!app.race && app.progress_loaded && !app.collectibles.barns.empty()) {
          const drive::Vec3 vp = vehicle.position();
          double best_prox = 0.0;
          for (size_t bi = 0; bi < app.collectibles.barns.size(); ++bi) {
            if (bi < app.progress.barns.size() && app.progress.barns[bi].status == freeroam::kBarnRumour) {
              const auto& b = app.collectibles.barns[bi];
              const double rx = std::max(80.0, b.hint_rx);
              const double rz = std::max(80.0, b.hint_rz);
              const double nx = (vp.x - b.hint_x) / rx;
              const double nz = (vp.z - b.hint_z) / rz;
              if (nx * nx + nz * nz <= 1.25) {
                const double dist = std::hypot(vp.x - b.at.x, vp.z - b.at.z);
                const double span = std::max(rx, rz);
                const double prox = std::clamp(1.0 - dist / std::max(60.0, span), 0.08, 1.0);
                best_prox = std::max(best_prox, prox);
              }
            }
          }
          d.barn_radar_proximity = best_prox;
        }
        d.detail_title = std::move(detail_title);
        d.detail_lines = std::move(detail_lines);
        // Title Screen HUD (when active and settings isn't open over it).
        carview::TitleScreenHud ts_hud;
        if (app.show_title && !settings_page.is_open()) {
          ts_hud.active = true;
          ts_hud.menu = app.title;
          d.title_screen = &ts_hud;
        }
        if (ceremony.active) d.ceremony = &ceremony;
        if (map_overlay.active) {
          map_overlay.center_x = map_cx;
          map_overlay.center_z = map_cz;
          map_overlay.scale_mpp = (map_w > 64 && map_h > 64) ? app.map_view.map_scale(map_w, map_h, map_zoom) : 0.0;
          map_overlay.marker_icon_tag.clear();
          map_overlay.detail_line.clear();
          if (map_selected_marker >= 0 && size_t(map_selected_marker) < cached_map_markers.size()) {
            const auto& mk = cached_map_markers[size_t(map_selected_marker)];
            map_overlay.marker_icon_tag = (mk.kind == MapMarker::kPrStunt) ? std::string("pr_stunt") : mk.icon_tag;
            map_overlay.detail_line = mk.detail_line;
          } else if (map_overlay.title.rfind("BARN FIND", 0) == 0) {
            map_overlay.marker_icon_tag = "barnfind";
            map_overlay.detail_line = "CLASSIC CAR RESTORATION RUMOUR";
          } else if (map_overlay.title.rfind("DISCOUNT SIGN", 0) == 0) {
            map_overlay.marker_icon_tag = "flyer";
            map_overlay.detail_line = "SMASH FOR 1% UPGRADE DISCOUNT AT DAK'S GARAGE";
          } else if (app.progress_loaded && !app.collectibles.barns.empty()) {
            // Check if the crosshair is hovering inside an active Barn Find rumour circle!
            for (size_t bi = 0; bi < app.collectibles.barns.size() && bi < app.progress.barns.size(); ++bi) {
              if (app.progress.barns[bi].status != freeroam::kBarnRumour) continue;
              const auto& b = app.collectibles.barns[bi];
              const double rx = std::max(80.0, b.hint_rx);
              const double rz = std::max(80.0, b.hint_rz);
              const double nx = (map_cx - b.hint_x) / rx;
              const double nz = (map_cz - b.hint_z) / rz;
              if (nx * nx + nz * nz <= 1.0) {
                map_overlay.title = "BARN FIND RUMOUR";
                map_overlay.subtitle = b.name.empty() ? "SEARCH AREA FOR HIDDEN CLASSIC CAR" : b.name;
                map_overlay.detail_line = "DRIVE INSIDE THE PURPLE ZONE TO TRACK THE SIGNAL";
                map_overlay.marker_icon_tag = "barnfind";
                const drive::Vec3 vp = vehicle.position();
                map_overlay.distance_m = std::hypot(b.hint_x - vp.x, b.hint_z - vp.z);
                break;
              }
            }
          }
          map_screen_fill();
          map_overlay.screen = &map_screen_hud;
          d.map_overlay = &map_overlay;
        }
        carview::SkillChainHud sk_hud;
        static carview::PopularityBadgeAnimator s_pop_anim;
        if (app.show_title || !app.skill_tracker) {
          s_pop_anim.reset();
        }
        if (app.skill_tracker) {
          const auto sh = app.skill_tracker->hud();
          sk_hud.active = sh.active;
          sk_hud.chain_points = sh.chain_points;
          static carview::SkillTotalCountUp s_total_count;
          sk_hud.shown_points = s_total_count.update(sh.active, sh.chain_points, d.time);
          sk_hud.multiplier = sh.multiplier;
          sk_hud.multiplier_f = sh.multiplier_f > 0.0f ? sh.multiplier_f : float(std::max(1, sh.multiplier));
          sk_hud.chain_remaining_s = app.skill_tracker->chain_remaining_s(d.time);
          sk_hud.chain_timeout_s = app.skills_data.bank_timeout > 0.1 ? app.skills_data.bank_timeout : 3.0;
          sk_hud.last_skill = sh.last_skill;
          sk_hud.last_points = sh.last_points;
          sk_hud.last_skill_is_combo = sh.last_skill_is_combo;
          sk_hud.last_skill_at = sh.last_skill_at;
          sk_hud.banked_total = sh.banked_total;
          sk_hud.banked_at = sh.banked_at;
          sk_hud.lost_at = sh.lost_at;
          sk_hud.popularity_rank = sh.popularity_rank;
          sk_hud.popularity_progress = sh.popularity_progress;
          sk_hud.rank_up_at = sh.rank_up_at;
          s_pop_anim.update(sk_hud, d.time);
          s_pop_anim.apply(sk_hud);
          d.skills = &sk_hud;
        }
        if (world_marker.visible && !app.race) d.world_marker = &world_marker;
        d.suppress_world_marker = app.campaign.ftc_active() && app.campaign.ftc().hud_visible() &&
                                  (!app.campaign.ftc().large_instruction_1().empty() ||
                                   !app.campaign.ftc().large_instruction_2().empty());
  if (event_summary_open() && !app.race) d.event_summary = &event_summary_hud;
        else if (entry_black && !app.race) {
          // The fade's end held black until the load screen (event entry).
          event_summary_hud.screen = race_flow::Screen::kEntryFade;
          event_summary_hud.fade = 1.0;
          d.event_summary = &event_summary_hud;
        }
  if (ftc_ticket_at >= 0.0 && !app.race) {
    ftc_ticket_hud.t = vehicle.time() - ftc_ticket_at;
    d.event_summary = &ftc_ticket_hud;
  }
        carview::GpsHud gps_hud;
        static double s_gps_uturn_since = -1.0;
        static struct {
          bool active = false;
          double dest_x = 0.0;
          double dest_z = 0.0;
          double total_len = 0.0;
          size_t point_count = 0;
          double recalc_until = -1e9;
        } s_gps_recalc;
        if (!app.race && app.gps_nav.active()) {
          const auto& gg = app.gps_nav.guidance();
          const auto& gr = app.gps_nav.route();
          const bool same_dest = s_gps_recalc.active &&
                                 std::hypot(gr.dest_x - s_gps_recalc.dest_x, gr.dest_z - s_gps_recalc.dest_z) < 5.0;
          const bool route_changed = same_dest && (std::fabs(gr.total_length - s_gps_recalc.total_len) > 2.0 ||
                                                   gr.points.size() != s_gps_recalc.point_count);
          if (route_changed || gg.off_route_m > traffic::GpsNavigator::kOffRouteMeters * 0.78) {
            s_gps_recalc.recalc_until = d.time + 2.2;
          }
          s_gps_recalc.active = true;
          s_gps_recalc.dest_x = gr.dest_x;
          s_gps_recalc.dest_z = gr.dest_z;
          s_gps_recalc.total_len = gr.total_length;
          s_gps_recalc.point_count = gr.points.size();

          const bool raw_uturn = (int(gg.next_turn) == 8) && (gg.dist_to_dest_m >= 50.0) &&
                                 (std::fabs(vehicle.speed()) > 4.5);
          if (raw_uturn) {
            if (s_gps_uturn_since < 0.0) s_gps_uturn_since = vehicle.time();
          } else {
            s_gps_uturn_since = -1.0;
          }
          gps_hud.active = true;
          gps_hud.turn_kind = int(gg.next_turn);
          gps_hud.turn_text = traffic::gps_turn_label(gg.next_turn);
          gps_hud.dest_label = gg.dest_label;
          gps_hud.dist_to_turn_m = gg.dist_to_turn_m;
          double total_dest_m = gg.dist_to_dest_m;
          // FTC initial_drive routes leg-by-leg through kInitialDrivePoints[0..2];
          // accumulate remaining legs so the distance readout counts down smoothly
          // to the Diner instead of jumping 0.2 MI -> 0.3 MI -> 1.8 MI.
          if (app.campaign.ftc_active() && app.campaign.ftc().stage() == race::FtcStage::kInitialDrive) {
            constexpr auto& kPts = race::FirstTimeCareer::kInitialDrivePoints;
            static bool s_leg_cached = false;
            static double s_leg_len[2] = {0.0, 0.0};
            if (!s_leg_cached) {
              for (int li = 0; li < 2; ++li) {
                const traffic::GpsRoute leg_r =
                    app.gps_solver.ready()
                        ? app.gps_solver.solve(kPts[li][0], kPts[li][2], kPts[li + 1][0], kPts[li + 1][2])
                        : traffic::GpsRoute{};
                if (leg_r.valid && leg_r.total_length > 1.0) {
                  s_leg_len[li] = leg_r.total_length;
                } else {
                  s_leg_len[li] = std::hypot(kPts[li + 1][0] - kPts[li][0], kPts[li + 1][2] - kPts[li][2]);
                }
              }
              if (app.gps_solver.ready()) s_leg_cached = true;
            }
            int active_leg = -1;
            double best_d = 45.0;
            for (int li = 0; li < 3; ++li) {
              const double d_pt = std::hypot(gr.dest_x - kPts[li][0], gr.dest_z - kPts[li][2]);
              if (d_pt < best_d) {
                best_d = d_pt;
                active_leg = li;
              }
            }
            if (active_leg >= 0 && active_leg < 2) {
              for (int li = active_leg; li < 2; ++li) total_dest_m += s_leg_len[li];
            }
          }
          gps_hud.dist_to_dest_m = total_dest_m;
          gps_hud.confirmed_uturn = raw_uturn && s_gps_uturn_since >= 0.0 && (vehicle.time() - s_gps_uturn_since >= 2.2);
          gps_hud.recalculating = (d.time < s_gps_recalc.recalc_until);
          gps_hud.time = d.time;
          d.gps = &gps_hud;
        } else {
          s_gps_uturn_since = -1.0;
          s_gps_recalc.active = false;
          s_gps_recalc.recalc_until = -1e9;
        }
        carview::PrStuntHud pr_hud;
        if (!app.race && app.pr_stunt_session.active()) {
          const auto& pst = app.pr_stunt_session.stunt();
          pr_hud.active = true;
          pr_hud.kind_badge = freeroam::pr_stunt_kind_name(pst.kind);
          pr_hud.title = pst.title;
          pr_hud.instruction = pst.instruction;
          pr_hud.status_line = app.pr_stunt_session.status_line(app.metric_units);
          pr_hud.time_remaining_s = app.pr_stunt_session.time_remaining_s();
          pr_hud.progress = app.pr_stunt_session.progress_fraction();
          pr_hud.in_zone = app.pr_stunt_session.in_target_zone();
          pr_hud.is_photo = pst.kind == freeroam::PrStuntKind::kPhoto;
          d.pr_stunt = &pr_hud;
        }
        freeroam::SpeedActivityHud speed_hud_state;
        if (!app.race && app.speed_tracker) {
          speed_hud_state = app.speed_tracker->hud(vehicle.time());
          if (speed_hud_state.zone_active && !speed_hud_state.active_zone_id.empty()) {
            if (const auto* zd = app.speed_data.find_zone(speed_hud_state.active_zone_id);
                zd && !zd->display_name.empty()) {
              const std::string loc = carview::game_text(zd->display_name);
              speed_hud_state.active_zone_id =
                  (!loc.empty() && loc.rfind("_&", 0) != 0) ? loc : zd->display_name;
            }
          }
          if (speed_hud_state.banner_active && !speed_hud_state.banner_title.empty()) {
            const std::string loc = carview::game_text(speed_hud_state.banner_title);
            if (!loc.empty() && loc.rfind("_&", 0) != 0) {
              speed_hud_state.banner_title = loc;
            } else if (speed_hud_state.banner_is_zone) {
              if (const auto* zd = app.speed_data.find_zone(speed_hud_state.banner_title);
                  zd && !zd->display_name.empty()) {
                speed_hud_state.banner_title = zd->display_name;
              }
            } else {
              if (const auto* td = app.speed_data.find_trap(speed_hud_state.banner_title);
                  td && !td->display_name.empty()) {
                speed_hud_state.banner_title = td->display_name;
              }
            }
          }
          d.speed_hud = &speed_hud_state;
        }
        freeroam::HeadToHeadHud h2h_hud_state;
        if (!app.race && festival_mgr) {
          h2h_hud_state = festival_mgr->hud(vehicle.time());
          // A win shows the original's banner and cash (h2h_screens), not the engine's.
          if (h2h_hud_state.finish_won && h2h_hud_state.finish_at <= h2h_finish_seen) h2h_hud_state.finish_banner = false;
          d.h2h = &h2h_hud_state;
        }
        d.driver_level = std::max(1, app.career.driver_level);
        d.driver_xp = app.career.driver_xp;
        if (app.have_prog_tables) {
          d.driver_next_xp = app.prog_tables.next_driver_level_xp(app.career.driver_xp);
          const int64_t mid = current_make_id();
          const auto ait = app.career.make_affinity_xp.find(mid);
          const int axp = ait == app.career.make_affinity_xp.end() ? 0 : ait->second;
          d.affinity_level = app.prog_tables.affinity_level_for_xp(axp);
          d.affinity_discount_pct = app.prog_tables.affinity_discount_for_xp(axp) * 100.0;
        }
        d.sponsor_title = app.sponsor_banner_title;
        d.sponsor_detail = app.sponsor_banner_detail;
        d.sponsor_at = app.sponsor_banner_at;
        // Convert physical swapchain tag positions [0..win_w, 0..win_h] into virtual HudLayout
        // coordinates so 16:9-locked / scaled / safe-zone HUDs keep nameplates locked directly
        // over each opponent car.
        d.name_tags.clear();
        d.name_tags.reserve(name_tags.size());
        const float inv_hl_scale = (hl.scale > 1e-4f) ? (1.0f / hl.scale) : 1.0f;
        for (const auto& t : name_tags) {
          NameTagHud vt = t;
          vt.screen_x = (t.screen_x - hl.origin_x) * inv_hl_scale;
          vt.screen_y = (t.screen_y - hl.origin_y) * inv_hl_scale;
          if (vt.screen_x >= -120.0f && vt.screen_x <= hl.virtual_w + 120.0f &&
              vt.screen_y >= -80.0f && vt.screen_y <= hl.virtual_h + 80.0f) {
            d.name_tags.push_back(std::move(vt));
          }
        }
        carview::RaceHud race_hud;
        const bool race_line = app.race && banner == race_banner();
        if (app.race) {
          race_hud = app.race->hud_info(), d.race = &race_hud;
          race_hud.results_page = results_page;
          race_hud.won_car_name = won_car_name;
          if (!app.race->player_finished()) results_table = false;
          race_hud.results_table = results_table && results_page == 0;
          results_points = race_hud.wristband > 0;
          race_hud.balance = app.career.credits;
          if (grid_menu_open) {
            race_hud.phase = carview::RaceHud::kGrid;
            race_hud.grid_menu_open = true;
            char dbuf[64];
            std::snprintf(dbuf, sizeof dbuf, "< DIFFICULTY: %s (+%d%%) >", difficulty_name(app.race_options.difficulty),
                          race::difficulty_bonus_percent(int(app.race_options.difficulty)));
            race_hud.grid_menu = {"START RACE", dbuf, "QUIT RACE"};
            // The original's PreRace rows (H_GENERIC_TITLE) when its scene draws.
            if (race_screens.active()) {
              race_hud.grid_menu.clear();
              for (auto g : carview::kGridRows) race_hud.grid_menu.push_back(carview::text_of(carview::grid_row_text(g)));
            }
            race_hud.grid_selected = std::clamp(grid_menu_selected, 0, int(race_hud.grid_menu.size()) - 1);
            int64_t cid = 0;
            int clid = 2;
            current_car_info(cid, clid);
            const std::string cname = !app.class_bands.empty() && size_t(clid) < app.class_bands.size()
                                          ? app.class_bands[size_t(clid)].name
                                          : "?";
            const int cpi = [&]() {
              if (const garage::Car* sc = app.career_garage.selected_car(); sc && !app.class_bands.empty())
                return garage::shown_index(sc->performance_index, app.class_bands);
              if (const auto* sp = app.have_career_catalog ? app.career_catalog.find_car(cid) : nullptr; sp && !app.class_bands.empty())
                return garage::shown_index(sp->stock_pi, app.class_bands);
              return 0;
            }();
            race_hud.grid_car_info = carview::car_name(app.car) + "  [" + cname + " " + std::to_string(cpi) + "]";
          }
          // The screens around the race (race_flow.h / race_screens.h).
          race_hud.screen = race_screens.screen();
          race_hud.screen_t = race_screens.elapsed();
          race_hud.stay_car = app.event_car_name;
          race_hud.rival_name = race_rival_name;
          race_hud.rival_reward = race_rival_reward;
          if (race_cuts.active()) {
            const auto o = race_cuts.overlay();
            race_hud.cut_fade = {o.rgb[0], o.rgb[1], o.rgb[2], o.alpha};
          }
          if (const auto* cev = app.have_career_catalog ? app.career_catalog.find_event(app.race_event) : nullptr) {
            race_hud.title = race::resolve_event_display_title(cev);
            race_hud.event_type = carview::event_type_text(cev->style);
          }
          // Wristband progress after award: keep `band_name` as the current wristband
          // during the fill animation and pass the newly unlocked wristband in `band_unlocked_name`.
          if (race_hud.phase == carview::RaceHud::kFinished && race_hud.wristband > 0 && !app.wristbands.levels.empty()) {
            const int after = app.career.wristband_points, before = after - race_hud.wristband;
            const int pending = app.have_career_catalog ? app.career_catalog.pending_wristband(after, app.collected_wristband) : -1;
            const int cur_i = std::clamp(app.collected_wristband, 0, int(app.wristbands.levels.size()) - 1);
            const int la = pending >= 0 ? pending : cur_i;
            race_hud.band_before = before, race_hud.band_after = after;
            race_hud.band_lo = app.wristbands.levels[size_t(cur_i)].first;
            race_hud.band_hi = size_t(cur_i + 1) < app.wristbands.levels.size() ? app.wristbands.levels[size_t(cur_i + 1)].first : -1;
            race_hud.band_name = carview::game_text(app.wristbands.levels[size_t(cur_i)].second);
            if (la >= 0 && size_t(la) < app.wristbands.levels.size())
              race_hud.band_unlocked_name = carview::game_text(app.wristbands.levels[size_t(la)].second);
            if (race_hud.band_hi > 0) race_hud.band_next = carview::game_text(app.wristbands.levels[size_t(cur_i + 1)].second);
            race_hud.band_up = pending >= 0;
          }
        }
        // A head-to-head's screens over free roam (race_encounters.xml).
        if (!app.race && h2h_screens.active()) {
          const bool intro = h2h_screens.screen() == race_flow::Screen::kEncounterIntro;
          race_hud.phase = intro ? carview::RaceHud::kRacing : carview::RaceHud::kFinished;
          race_hud.head_to_head = true;
          race_hud.screen = h2h_screens.screen();
          race_hud.screen_t = h2h_screens.elapsed();
          race_hud.place = 1;
          race_hud.rival_name = h2h_name;
          race_hud.rival_reward = h2h_reward;
          race_hud.encounter_make = h2h_make, race_hud.encounter_car = h2h_car;
          race_hud.encounter_class = h2h_class, race_hud.encounter_pi = h2h_pi;
          race_hud.base_credits = race_hud.credits = h2h_reward;
          race_hud.balance = app.career.credits;
          d.race = &race_hud;
        }
        // Populate exact world distance and class/PI metadata on projected car nameplates
        // for smooth FH1 distance scaling/fading and compact class+PI micro-badges (PT-37).
        if (!d.name_tags.empty()) {
          auto eq_icase = [](std::string_view a, std::string_view b) {
            if (a.size() != b.size()) return false;
            for (size_t i = 0; i < a.size(); ++i) {
              unsigned char ca = static_cast<unsigned char>(a[i]);
              unsigned char cb = static_cast<unsigned char>(b[i]);
              if (ca >= 'A' && ca <= 'Z') ca = static_cast<unsigned char>(ca + 32);
              if (cb >= 'A' && cb <= 'Z') cb = static_cast<unsigned char>(cb + 32);
              if (ca != cb) return false;
            }
            return true;
          };
          const drive::Vec3 at = vehicle.position();
          if (app.race) {
            thread_local std::vector<carview::RaceView::OpponentTag> otags;
            otags.clear();
            app.race->opponent_tags(otags);
            carview::RaceView::OpponentTag stag;
            const bool has_stag = app.race->showcase_tag(stag);
            for (auto& nt : d.name_tags) {
              if (nt.distance_m < 0.0) {
                for (const auto& ot : otags) {
                  if (eq_icase(ot.name, nt.name)) {
                    nt.distance_m = std::hypot(ot.x - at.x, ot.z - at.z);
                    break;
                  }
                }
                if (nt.distance_m < 0.0 && has_stag && eq_icase(stag.name, nt.name)) {
                  nt.distance_m = std::hypot(stag.x - at.x, stag.z - at.z);
                }
              }
              if (nt.car_class.empty() || nt.pi <= 0) {
                for (const auto& row : race_hud.rows) {
                  if (row.player) continue;
                  const size_t sp = row.name.find_last_of(' ');
                  const std::string row_last =
                      (sp != std::string::npos && sp + 1 < row.name.size()) ? row.name.substr(sp + 1) : row.name;
                  if (eq_icase(row.name, nt.name) || eq_icase(row_last, nt.name)) {
                    if (!row.car_class.empty()) nt.car_class = row.car_class;
                    if (row.pi > 0) nt.pi = row.pi;
                    break;
                  }
                }
              }
            }
          } else if (festival_mgr) {
            for (auto& nt : d.name_tags) {
              if (nt.distance_m >= 0.0 && !nt.car_class.empty() && nt.pi > 0) continue;
              for (const auto& fc : festival_mgr->cars()) {
                const std::string full =
                    "[" + fc.spec.car_class + " " + std::to_string(fc.spec.pi) + "] " + fc.spec.driver_name;
                if (eq_icase(full, nt.name) || eq_icase(fc.spec.driver_name, nt.name)) {
                  nt.distance_m = std::hypot(fc.position.x - at.x, fc.position.z - at.z);
                  if (nt.car_class.empty()) nt.car_class = fc.spec.car_class;
                  if (nt.pi <= 0) nt.pi = fc.spec.pi;
                  break;
                }
              }
            }
          }
        }
        if (!race_line) d.toast = banner;
        // FIFO queue for HUD notifications so concurrent toasts play sequentially
        // instead of clobbering each other (GlobalRegistry: BarnFindDiscovered = 10 s).
        {
          auto popup_life_s = [](carview::NotifyKind k) -> double {
            if (k == carview::NotifyKind::kBarnRumour || k == carview::NotifyKind::kBarnRestoring ||
                k == carview::NotifyKind::kBarnReady)
              return 10.0;
            return carview::notify_seconds(k, carview::kPopupSeconds);
          };
          struct PopupQueueState {
            const DriveSession* owner = nullptr;
            std::deque<DriveSession::Popup> pending;
            DriveSession::Popup active;
            bool has_active = false;
            double last_seen_at = -1e9;
            std::string last_seen_title;
            std::string last_seen_text;
            carview::NotifyKind last_seen_kind = carview::NotifyKind{};
          };
          static PopupQueueState s_pq;
          if (s_pq.owner != this || (s_pq.has_active && d.time < s_pq.active.at - 1.0)) {
            s_pq = PopupQueueState{};
            s_pq.owner = this;
          }
          if (!popup.title.empty() &&
              (std::fabs(popup.at - s_pq.last_seen_at) > 1e-4 || popup.title != s_pq.last_seen_title ||
               popup.text != s_pq.last_seen_text || popup.kind != s_pq.last_seen_kind)) {
            s_pq.last_seen_at = popup.at;
            s_pq.last_seen_title = popup.title;
            s_pq.last_seen_text = popup.text;
            s_pq.last_seen_kind = popup.kind;
            const bool active_live =
                s_pq.has_active && d.time >= s_pq.active.at && d.time < s_pq.active.at + popup_life_s(s_pq.active.kind);
            if (!active_live) {
              s_pq.active = popup;
              s_pq.has_active = true;
            } else {
              const bool dup_back = !s_pq.pending.empty() && s_pq.pending.back().title == popup.title &&
                                    s_pq.pending.back().text == popup.text;
              if (!dup_back && s_pq.pending.size() < 8) s_pq.pending.push_back(popup);
            }
          }
          if (s_pq.has_active && d.time >= s_pq.active.at + popup_life_s(s_pq.active.kind)) {
            if (!s_pq.pending.empty()) {
              s_pq.active = std::move(s_pq.pending.front());
              s_pq.pending.pop_front();
              s_pq.active.at = d.time;
            } else {
              s_pq.has_active = false;
            }
          }
          if (s_pq.has_active) {
            d.popup_title = s_pq.active.title, d.popup_text = s_pq.active.text, d.popup_at = s_pq.active.at;
            d.popup_progress = s_pq.active.progress, d.popup_colour = s_pq.active.colour;
            d.popup_kind = s_pq.active.kind, d.popup_icon = s_pq.active.icon, d.popup_tag = s_pq.active.tag,
            d.popup_logo = s_pq.active.logo;
          }
        }
        // Career header panels (pause menu & sub-menus) — skip string lookups & garage scan during clean free-roam.
        d.credits = app.career.credits;
        d.popularity_rank = app.current_pop_rank();
        d.pause = st.menu_title == "paused";
        const bool need_menu_header = !st.menu_title.empty() || !st.menu.empty() || career_page.is_open() ||
                                      (menu && menu->open) || map_overlay.active || app.rally_hub_open ||
                                      app.rally_service_open || d.event_summary != nullptr || event_summary_open() ||
                                      autoshow.is_open() || garage_open || club_open || car_club_open ||
                                      shop.is_open() || paint_open || outpost_hub_open || events_page.is_open();
        if (need_menu_header) {
          // No wristband row in the career's opening: the yellow band comes with
          // its rewards (the original's locked map, first30a captures).
          if (!app.wristbands.levels.empty() && !app.campaign.ftc_active()) {
            const int cur_i = std::clamp(app.collected_wristband, 0, int(app.wristbands.levels.size()) - 1);
            const int pending = app.have_career_catalog ? app.career_catalog.pending_wristband(app.career.wristband_points, app.collected_wristband) : -1;
            d.band_points = app.career.wristband_points;
            d.band_lo = app.wristbands.levels[size_t(cur_i)].first;
            d.band_hi = size_t(cur_i + 1) < app.wristbands.levels.size() ? app.wristbands.levels[size_t(cur_i + 1)].first : -1;
            d.band_name = carview::game_text(app.wristbands.levels[size_t(cur_i)].second) + " WRISTBAND";
            d.band_level = cur_i + 1;
            d.band_collect_ready = pending >= 0;
            const int next_i = pending >= 0 ? pending : (cur_i + 1);
            if (next_i >= 0 && size_t(next_i) < app.wristbands.levels.size())
              d.band_next = carview::game_text(app.wristbands.levels[size_t(next_i)].second);
          }
          d.car_name = carview::car_name(app.car);
          const garage::Car* active_gc = nullptr;
          if (app.have_garage) {
            const std::string cur_low = lower_ascii(app.car);
            auto matches_cur = [&](const garage::Car& gc) {
              auto it = app.baked_ids.find(gc.car_id);
              return it != app.baked_ids.end() && lower_ascii(it->second) == cur_low;
            };
            if (const garage::Car* sc = app.career_garage.selected_car(); sc && matches_cur(*sc)) {
              active_gc = sc;
            } else {
              for (const auto& gc : app.career_garage.cars) {
                if (matches_cur(gc)) {
                  active_gc = &gc;
                  break;
                }
              }
            }
          }
          if (active_gc && !app.class_bands.empty()) {
            d.car_class = app.class_bands[size_t(garage::class_of(active_gc->performance_index, app.class_bands))].name;
            d.car_pi = garage::shown_index(active_gc->performance_index, app.class_bands);
          } else if (app.have_career_catalog && !app.class_bands.empty()) {
            if (const auto* sp = app.career_catalog.find_car_by_media(app.car)) {
              d.car_class = app.class_bands[size_t(garage::class_of(sp->stock_pi, app.class_bands))].name;
              d.car_pi = garage::shown_index(sp->stock_pi, app.class_bands);
            }
          }
        }
        d.menu_title = st.menu_title;
        d.menu = st.menu;
        d.menu_selected = st.menu_selected;
        carview::CareerBoard board;
        if (career_page.is_open()) {
          board = app.career_board(career_page);
          if (app.road_discovery.ready()) {
            board.roads = app.road_discovery.discovered_count();
            board.roads_total = app.road_discovery.total_roads();
          }
          if (app.have_outposts) {
            board.outposts = app.outpost_progress.discovered_count(app.outposts);
            board.outposts_total = int(app.outposts.outposts.size());
            board.pr_stunts = app.outpost_progress.completed_stunt_count(app.outposts);
            board.pr_stunts_total = int(app.outposts.stunts.size());
          }
          if (app.have_skills_data) board.sponsors = sponsor_rows();
          board.show_sponsors = career_page.show_sponsors();
          board.sponsor_selected = career_page.sponsor_selected();
          d.career = &board;
        }
        // The pause menu from its scene (925_PAUSE_MENU and the screens it
        // opens).
        carview::PauseScreenHud pause_screen;
        std::vector<carview::SponsorChallengeRow> pause_sponsors;
        if (menu && menu->open) {
          const double now = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
          menu->note_shown(now);
          carview::fill_pause_screen(*menu, now, pause_screen);
          if (menu->screen == PauseMenu::Screen::kMultiplayer) {
            netplay_refresh_network_status();
            netplay_update();  // handshake/discovery keep running in the menu
            pause_screen.network_selection = netplay_menu_selection;
            pause_screen.network_lines = {
              std::string(netplay_menu_selection == 0 ? "> " : "  ") + "Host session (LAN / ZeroTier)",
#ifdef __ANDROID__
              std::string(netplay_menu_selection == 1 ? "> " : "  ") + "Auto connect (same Wi-Fi, no code)",
#else
              std::string(netplay_menu_selection == 1 ? "> " : "  ") + "VPN status: " + netplay_vpn_status,
#endif
              std::string(netplay_menu_selection == 2 ? "> " : "  ") + "Join IPv4: " + (netplay_address.empty() ? "(tap/type address)" : netplay_address),
              std::string(netplay_menu_selection == 3 ? "> " : "  ") + "Session code: " + (netplay_code.empty() ? "(enter 16 hex digits)" : netplay_code),
              std::string(netplay_menu_selection == 4 ? "> " : "  ") + "Join session",
#ifdef __ANDROID__
              std::string(netplay_menu_selection == 5 ? "> " : "  ") + "Relay IPv4 (AWS): " + (netplay_relay_address.empty() ? "(tap/type relay IP)" : netplay_relay_address),
              std::string(netplay_menu_selection == 6 ? "> " : "  ") + "Host PUBLIC (via relay)",
              std::string(netplay_menu_selection == 7 ? "> " : "  ") + "Join PUBLIC (via relay)",
              std::string(netplay_menu_selection == 8 ? "> " : "  ") + "Disconnect",
#else
              std::string(netplay_menu_selection == 5 ? "> " : "  ") + "Disconnect",
#endif
              "Status: " + netplay_status,
              "Local address: " + (netplay_local_address.empty() ? "not available" : netplay_local_address) +
                  " (" + netplay_vpn_status + ")",
              "State sync only: no shared collisions, races, or progression."
            };
          }
          pause_screen.rally_champion = app.rally_catalog.loaded && app.rally_catalog.champion_unlocked(app.saved);
          if (menu->screen == PauseMenu::Screen::kSponsorChallenges && app.have_skills_data) {
            pause_sponsors = sponsor_rows();
            pause_screen.sponsors = &pause_sponsors;
          }
          d.pause_screen = &pause_screen;
        }
        carview::RallyStageHud rally_stage_hud;
        carview::RallyHubState rally_hub_state;
        carview::RallyServiceAreaState rally_service_state;
        if (app.demo_rally_service && !app.rally_session.active()) {
          if (!app.rally_catalog.loaded) {
            const auto db_ptr = app.parts_db.valid() ? app.parts_db.get() : std::shared_ptr<cars::PartsDb>{};
            if (!*app.car_names_loaded) carview::car_name("");
            std::string rerr;
            race::load_rally_catalog(app.state_root, db_ptr.get(), app.car_names->strings(), app.rally_catalog, &rerr);
          }
          if (app.rally_catalog.loaded && !app.rally_catalog.championships.empty()) {
            app.rally_session.start_championship(app.rally_catalog, app.rally_catalog.championships.front().event_id,
                                             int(app.race_options.difficulty));
            app.rally_session.record_stage_finish(app.rally_catalog, 134.82);
            app.rally_session.advance_from_service_area();
            app.rally_session.record_stage_finish(app.rally_catalog, 148.19);
            app.rally_service_open = true;
            app.rally_service_selected = 0;
            app.rally_service_repaired = false;
          }
        }
        if (app.demo_rally_final && !app.rally_session.active()) {
          app.demo_rally_final = false;
          if (!app.rally_catalog.loaded) {
            const auto db_ptr = app.parts_db.valid() ? app.parts_db.get() : std::shared_ptr<cars::PartsDb>{};
            if (!*app.car_names_loaded) carview::car_name("");
            std::string rerr;
            race::load_rally_catalog(app.state_root, db_ptr.get(), app.car_names->strings(), app.rally_catalog, &rerr);
          }
          if (app.rally_catalog.loaded && !app.rally_catalog.championships.empty()) {
            // The final (MS_RALLY_02, the champion's sequence), else the first.
            const race::RallyChampionshipDef* chp = &app.rally_catalog.championships.front();
            for (const auto& c : app.rally_catalog.championships)
              if (c.horizon_id == "MS_RALLY_02") chp = &c;
            const auto& ch = *chp;
            if (app.rally_session.start_championship(app.rally_catalog, ch.event_id, int(app.race_options.difficulty))) {
              for (size_t i = 0; i < ch.stages.size(); ++i) {
                app.rally_session.record_stage_finish(app.rally_catalog, 120.0 + 4.0 * double(i));
                if (i + 1 < ch.stages.size()) app.rally_session.advance_from_service_area();
              }
              const auto rew = app.rally_session.finalize(app.rally_catalog, app.saved, 0, 0);
              app.rally_results_state =
                  carview::make_rally_results_state(app.rally_catalog, app.rally_session, rew, app.saved.credits);
              app.career.credits = app.saved.credits;
              app.career.total_winnings = app.saved.total_winnings;
              app.rally_results_state.champion_unlocked = true;
              app.rally_results_open = true;
              rally_post_enter_step();
            }
          }
        }
        if (app.demo_rally_last_stage != 0 && !app.rally_session.active()) {
          if (!app.rally_catalog.loaded) {
            const auto db_ptr = app.parts_db.valid() ? app.parts_db.get() : std::shared_ptr<cars::PartsDb>{};
            if (!*app.car_names_loaded) carview::car_name("");
            std::string rerr;
            race::load_rally_catalog(app.state_root, db_ptr.get(), app.car_names->strings(), app.rally_catalog, &rerr);
          }
          if (!app.rally_catalog.loaded) {
            app.demo_rally_last_stage = 0;
          } else if (app.colorado_world()) {
            // First the Rally world (rally_enter's switch).
            if (app.demo_rally_last_stage == 1) {
              app.demo_rally_last_stage = 2;
              app.saved.has_rally = true;
              if (app.saved.rally_flow < 4) app.saved.rally_flow = 4;
              rally_enter();
            }
          } else {
            app.demo_rally_last_stage = 0;
            const race::RallyChampionshipDef* fin = nullptr;
            for (const auto& c : app.rally_catalog.championships)
              if (c.horizon_id == "MS_RALLY_02") fin = &c;
            if (fin && app.rally_session.start_championship(app.rally_catalog, fin->event_id,
                                                            int(app.race_options.difficulty), app.race_options.seed)) {
              // A lead the last stage cannot lose (a demo's times, not a drive's).
              for (int i = 0; i + 1 < app.rally_session.total_stages(); ++i) {
                app.rally_session.record_stage_finish(app.rally_catalog, 30.0);
                app.rally_session.advance_from_service_area();
              }
              if (const auto* stg = app.rally_session.current_stage()) {
                app.rally_hub_open = false;
                app.rally_hub_extras = false;
                app.race_options.stage_title = stg->name;
                app.next_event = "stage:" + std::to_string(stg->route_id);
                running = false;
              }
            }
          }
        }
        if (app.demo_rally_hub) {
          app.demo_rally_hub = false;
          if (!app.rally_catalog.loaded) {
            const auto db_ptr = app.parts_db.valid() ? app.parts_db.get() : std::shared_ptr<cars::PartsDb>{};
            if (!*app.car_names_loaded) carview::car_name("");
            std::string rerr;
            race::load_rally_catalog(app.state_root, db_ptr.get(), app.car_names->strings(), app.rally_catalog, &rerr);
          }
          if (app.rally_catalog.loaded) {
            app.saved.has_rally = true;
            app.saved.rally_flow = 4;
            app.saved.event_results.emplace_back(app.rally_catalog.heats.event_id, 3);
            for (const auto& ch : app.rally_catalog.championships) app.saved.event_unlocks.push_back(ch.event_id);
            app.rally_hub_open = true;
            app.rally_hub_selected = 1;
          }
        }
        if (app.demo_club && !club_open) {
          club_check();
          if (club_gate.empty() && club_car >= 0 && app.club_data.cars.count(club_car)) {
            const auto& clist = app.club_data.cars.at(club_car);
            drive::SavedClubCar* rec = club_record();
            if (!rec) {
              drive::SavedClubCar nrec;
              nrec.car_id = club_car;
              for (const auto& ch : clist) {
                nrec.challenges.emplace_back(ch.definition_hash, false);
                nrec.progress.emplace_back();
              }
              app.saved.club.push_back(std::move(nrec));
              rec = club_record();
            }
            if (rec && rec->challenges.size() >= 2) {
              rec->challenges[0].second = true;
              rec->challenges[1].second = true;
              club_check();
              club_ensure_meta();
              const fh1::StringTables* stbls = app.car_names->strings();
              const auto ms = club_medal_stats();
              club_ceremony = {};
              club_ceremony.active = true;
              club_ceremony.challenge_title = clist[1].format_title(stbls);
              club_ceremony.challenge_desc = clist[1].format_description(stbls, &club_event_names);
              club_ceremony.car_name = carview::car_name(app.car);
              club_ceremony.car_medals = 2;
              club_ceremony.car_total = int(clist.size());
              club_ceremony.total_medals = ms.total_medals;
              club_ceremony.cars_with_medal = ms.cars_with_medal;
              club_ceremony.age = 1.2;
              club_ceremony_at = vehicle.time() - 1.2;
            }
            club_open = true;
            club_pick = 2 < clist.size() ? 2 : 0;
          }
        }
        {
          static bool s_last_rally_hub_audio = false;
          if (app.rally_hub_open != s_last_rally_hub_audio) {
            s_last_rally_hub_audio = app.rally_hub_open;
            app.audio_host.set_rally_hub_audio(app.rally_hub_open);
          }
        }
        if (app.race && app.race->is_stage() && (race_hud.phase == carview::RaceHud::kRacing || app.demo_rally_stage)) {
          rally_stage_hud.active = true;
          rally_stage_hud.championship_name = app.rally_session.active() ? app.rally_session.title() : "BEAUMONT RALLY";
          rally_stage_hud.stage_name = race_hud.event;
          rally_stage_hud.stage_number = app.rally_session.active() ? (app.rally_session.current_stage_index() + 1) : 1;
          rally_stage_hud.total_stages = app.rally_session.active() ? app.rally_session.total_stages() : 4;
          rally_stage_hud.stage_clock = race_hud.clock;
          rally_stage_hud.progress = race_hud.progress;
          rally_stage_hud.total_splits = std::max(4, int(app.race->stage_track().splits.size()));
          rally_stage_hud.splits_passed = int(app.race->split_times().size());
          rally_stage_hud.last_split_delta = app.race->last_split_delta();
          rally_stage_hud.last_split_age = race_hud.clock - app.race->last_split_at();
          rally_stage_hud.overall_place = app.rally_session.active() ? app.rally_session.player_overall_place() : 0;
          rally_stage_hud.pace = app.race->codriver().hud(race_hud.clock);
          if (!app.rally_session.overall_standings().empty()) {
            for (const auto& row : app.rally_session.overall_standings()) {
              if (row.is_player && !row.name.empty()) {
                rally_stage_hud.player_name = row.name;
                break;
              }
            }
          }
          if (rally_stage_hud.player_name.empty()) rally_stage_hud.player_name = "YOU";

          // Evaluate live Rally split rival comparison via RallyChampionshipSession::evaluate_split.
          static int s_last_split_count = 0;
          static int s_last_split_stage = -1;
          static int64_t s_last_split_event = 0;
          static race::RallySplitComparison s_split_cmp{};
          const int64_t cur_ev = app.rally_session.active() ? app.rally_session.event_id() : 0;
          if (rally_stage_hud.splits_passed <= 0 || rally_stage_hud.stage_number != s_last_split_stage ||
              cur_ev != s_last_split_event) {
            s_last_split_count = 0;
            s_last_split_stage = rally_stage_hud.stage_number;
            s_last_split_event = cur_ev;
            s_split_cmp = {};
          }
          if (app.rally_session.active() && rally_stage_hud.splits_passed > 0 &&
              !app.race->split_times().empty()) {
            if (rally_stage_hud.splits_passed != s_last_split_count) {
              const int split_idx = rally_stage_hud.splits_passed - 1;
              const double player_split_s = app.race->split_times().back();
              const int prev_place = (s_last_split_count > 0 && s_split_cmp.valid)
                                         ? s_split_cmp.cur_place
                                         : rally_stage_hud.overall_place;
              s_split_cmp = app.rally_session.evaluate_split(split_idx, player_split_s, prev_place);
              s_last_split_count = rally_stage_hud.splits_passed;
            }
            if (s_split_cmp.valid) {
              rally_stage_hud.split_prev_place = s_split_cmp.prev_place;
              rally_stage_hud.split_cur_place = s_split_cmp.cur_place;
              rally_stage_hud.split_rival_place = s_split_cmp.rival_place;
              rally_stage_hud.split_rival_name = s_split_cmp.rival_name;
              rally_stage_hud.split_rival_time_s = s_split_cmp.rival_split_s;
              rally_stage_hud.split_player_time_s = app.race->split_times().back();
              rally_stage_hud.last_split_delta = s_split_cmp.delta_to_rival_s;
            }
          }
          if (app.demo_rally_stage && rally_stage_hud.splits_passed == 0) {
            rally_stage_hud.splits_passed = 1;
            rally_stage_hud.last_split_delta = -1.42;
            rally_stage_hud.last_split_age = 0.8;
            rally_stage_hud.split_prev_place = 2;
            rally_stage_hud.split_cur_place = 1;
            rally_stage_hud.split_rival_place = 2;
            rally_stage_hud.split_rival_name = "M. ROSSI";
            rally_stage_hud.split_rival_time_s = 34.85;
            rally_stage_hud.split_player_time_s = 33.43;
          }
          if (app.demo_rally_stage && !rally_stage_hud.pace.active) {
            rally_stage_hud.splits_passed = std::max(1, rally_stage_hud.splits_passed);
            rally_stage_hud.last_split_delta = -1.42;
            rally_stage_hud.last_split_age = 0.8;
            rally_stage_hud.pace.active = true;
            rally_stage_hud.pace.age_s = 0.4;
            rally_stage_hud.pace.icons.push_back({race::PaceIconKind::kHardLeft, 2, -1, "2L", true});
            rally_stage_hud.pace.icons.push_back({race::PaceIconKind::kCrest, 0, 0, "CREST", true});
            rally_stage_hud.pace.icons.push_back({race::PaceIconKind::kMediumRight, 4, 1, "4R", true});
            rally_stage_hud.pace.modifiers = {"DON'T CUT", "50", "GRAVEL"};
            rally_stage_hud.pace.phrase = "2 LEFT  •  OVER CREST  •  INTO 4 RIGHT";
          }
          d.rally_stage = &rally_stage_hud;
        }
        if (app.rally_hub_open && app.rally_catalog.loaded) {
          int64_t cid = 0;
          int clid = 4;
          current_car_info(cid, clid);
          // AI-33: Use discount() so Colorado Discount Sign savings carry into Rally Hub too.
          const int disc = discount();
          app.saved.credits = app.career.credits;
          const auto db_ptr = app.parts_db.valid() ? app.parts_db.get() : std::shared_ptr<cars::PartsDb>{};
          const auto rally_ghosts_dir =
              app.save_path.empty() ? std::filesystem::path{} : (app.save_path.parent_path() / "ghosts");
          rally_hub_state = carview::make_rally_hub_state(app.rally_catalog, app.saved, app.have_garage ? &app.career_garage : nullptr,
                                                          db_ptr.get(), app.class_bands, app.car, clid, d.car_pi, disc,
                                                          app.rally_hub_selected, app.rally_notice, rally_ghosts_dir,
                                                          &hub_phys_settings, &hub_pi_cfg,
                                                          slice12.trainer.effective_any_car());
          rally_hub_state.track_layout = app.rally_hub_track_layout;
          // No ticket yet (the intro heats quit): the EXTRAS, whose first row
          // runs the heats again.
          rally_hub_state.extras_open = app.rally_hub_extras || rally_hub_state.tickets == 0;
          rally_hub_state.extras_selected = app.rally_hub_extra_selected;
          // Copy live Rally Rivals picker overlay state owned by app.rally_hub.
          rally_hub_state.rivals_picker_open = app.rally_hub.rivals_picker_open;
          rally_hub_state.rivals_event_id = app.rally_hub.rivals_event_id;
          rally_hub_state.rivals_event_name = app.rally_hub.rivals_event_name;
          rally_hub_state.rivals_stage_idx = app.rally_hub.rivals_stage_idx;
          rally_hub_state.rivals_tier_idx = app.rally_hub.rivals_tier_idx;
          rally_hub_state.rivals_use_loaner = app.rally_hub.rivals_use_loaner;
          rally_hub_state.rivals_loaner_idx = app.rally_hub.rivals_loaner_idx;
          rally_hub_state.rivals_cursor = app.rally_hub.rivals_cursor;
          rally_hub_state.rivals_stages = app.rally_hub.rivals_stages;
          rally_hub_state.rivals_tiers = app.rally_hub.rivals_tiers;
          rally_hub_state.rivals_pb_time_s = app.rally_hub.rivals_pb_time_s;
          rally_hub_state.rivals_pb_clean = app.rally_hub.rivals_pb_clean;
          if (app.rally_hub_kit_confirm && app.have_garage && db_ptr && db_ptr->is_open()) {
            if (const garage::Car* sc = app.career_garage.selected_car()) {
              carview::populate_rally_kit_confirm(
                  rally_hub_state, app.career_garage, *db_ptr, sc->id, disc, app.rally_hub_kit_aero,
                  app.rally_hub_kit_event, app.rally_hub_kit_max_class,
                  &hub_phys_settings, &hub_pi_cfg, !app.class_bands.empty() ? &app.class_bands : nullptr);
              rally_hub_state.kit_confirm_cursor = app.rally_hub_kit_cursor;
            }
          }
          // The quit popup brings its own A OK / B CANCEL bar.
          rally_hub_state.help_hidden = app.rally_hub_tutorial != 0 || rally_entry != carview::RallyEntryPopup::kNone ||
                                        rally_hub_state.kit_confirm_open || rally_hub_state.rivals_picker_open;
          d.rally_hub = &rally_hub_state;
        }
        if (app.rally_service_open && app.rally_session.active()) {
          const double dmg_pct =
              std::clamp(double(std::max({car_damage.scratch_amount, car_damage.engine_damage,
                                          car_damage.trans_damage, car_damage.brake_damage, car_damage.zone_front,
                                          car_damage.zone_rear, car_damage.zone_left, car_damage.zone_right})) *
                             100.0,
                         0.0, 100.0);
          rally_service_state = carview::make_rally_service_state(app.rally_session, d.car_name, d.car_class, d.car_pi,
                                                                  dmg_pct, app.rally_service_repaired,
                                                                  app.rally_service_selected, app.rally_notice);
          if (const auto* ch = app.rally_catalog.find_championship(app.rally_session.event_id())) {
            rally_service_state.event_logo =
                !ch->event_logo.empty() ? ch->event_logo
                                        : (ch->series_id >= 1 && ch->series_id <= 8
                                               ? ("RLY_S_00" + std::to_string(ch->series_id))
                                               : std::string{});
          }
          rally_service_state.show_table = app.rally_service_table;
          d.rally_service = &rally_service_state;
        }
        if (app.rally_results_open) d.rally_results = &app.rally_results_state;
        d.touch_hud_active = app.touch_controls.visible(touch_clock_s()) && !touch_blocks_driving();
        d.touch_hud_preset = int(app.touch_controls.hud_preset());
        d.metric_units = app.metric_units;
        replay_viewer.set_metric_units(app.metric_units);
        d.subtitle_active = !app.campaign.is_cinematic_camera_active() &&
                            app.campaign.flow().dialogs().active() &&
                            !app.campaign.flow().dialogs().current().subtitle.empty();
        if (d.subtitle_active) {
          const float sf = float(height) / 720.0f;
          const float max_box_w = std::min(float(width) - 460.0f * sf, 720.0f * sf);
          const float max_text_w = std::max(240.0f * sf, max_box_w - 36.0f * sf);
          const auto sub_ts = carview::ui4::style(carview::ui::Font::kA, 15.5f * sf, carview::ui4::kWhite,
                                                  carview::ui::Align::kLeft, true);
          const std::string& raw_sub = app.campaign.flow().dialogs().current().subtitle;
          std::string wrapped;
          std::string cur_line;
          size_t pos = 0;
          int lines = 1;
          while (pos < raw_sub.size()) {
            size_t sp = raw_sub.find(' ', pos);
            const std::string word = (sp == std::string::npos) ? raw_sub.substr(pos) : raw_sub.substr(pos, sp - pos);
            const std::string cand = cur_line.empty() ? word : (cur_line + " " + word);
            if (!cur_line.empty() && carview::ui::List::measure(cand, sub_ts) > max_text_w) {
              if (!wrapped.empty()) wrapped += '\n';
              wrapped += cur_line;
              cur_line = word;
              ++lines;
            } else {
              cur_line = cand;
            }
            if (sp == std::string::npos) break;
            pos = sp + 1;
          }
          if (!cur_line.empty()) {
            if (!wrapped.empty()) wrapped += '\n';
            wrapped += cur_line;
          }
          const float th_px = carview::ui::List::measure_height(wrapped, sub_ts);
          d.subtitle_lines = lines;
          d.subtitle_box_h_canvas = std::max(46.0f, (sf > 1e-4f ? th_px / sf : th_px) + 20.0f);
        } else {
          d.subtitle_lines = 0;
          d.subtitle_box_h_canvas = 0.0f;
        }
        carview::ui::List list;
        if (app.show_title && !settings_page.is_open() && app.title_video.active()) {
          app.title_video.draw(list, float(width), float(height));
        }
        if (app.rally_hub_open && !app.show_title) {
          if (app.rally_bg_video.active()) app.rally_bg_video.draw(list, float(width), float(height));
          else list.fullscreen_backdrop(0.0f, 0.0f, float(width), float(height), carview::ui::rgba(0, 0, 0));
        }
        // Minimap under HUD shapes; hidden in menus, title screen, ceremony, Rally/Club screens, campaign cinematics, and grid menu.
        // prerace_countdown's first cut (the car close up) shows no HUD; it
        // comes with the Follow cut's driving camera (the recomp, frames
        // 2425-2470 of first30d's race).
        drive::CameraView count_cut_cam{};
        const bool count_cut = app.race && race_cut_name == "prerace_countdown" && race_cutscene_camera(count_cut_cam);
        const bool pre_race_swoop_hide_hud = (pre_race_blend_t >= 0.0 && pre_race_blend_t < 0.85) || count_cut;
        const bool campaign_hide_hud = app.campaign.is_blocking_gameplay() || pre_race_swoop_hide_hud;
        const bool career_uses_retail_scene =
            career_page.is_open() &&
            (stats_tab >= 0 ||
             (career_page.active_tab() == carview::CareerTab::kStats && carview::SceneScreen(carview::kStatsScene).ok()) ||
             (career_page.active_tab() == carview::CareerTab::kSponsorChallenges &&
              carview::SceneScreen(carview::kSponsorScene).ok()));
        const bool fullscreen_replace_ui =
            slice12.trainer_overlay.is_open() || slice12.cam_editor_overlay.is_open() || mods_page.is_open() ||
            save_page.is_open() || career_uses_retail_scene || settings_page.is_open() ||
            events_page.is_open() || outpost_hub_open;
        const bool draw_minimap = mm_size > 0 && !fullscreen_replace_ui && !app.show_title && !ceremony.active &&
                                  !campaign_hide_hud && !map_overlay.active && !grid_menu_open && st.menu.empty() &&
                                  !career_page.is_open() && !hub_menu.open() && !app.rally_hub_open &&
                                  !app.rally_service_open && !app.rally_results_open && !club_open && !car_club_open &&
                                  !d.event_summary && !rewind_buf.active();
        if (draw_minimap) {
          list.image(mm_x, mm_y, mm_x + mm_size, mm_y + mm_size, mm_uv);
          d.minimap_visible = true;
          d.minimap_x = mm_x;
          d.minimap_y = mm_y;
          d.minimap_size = mm_size;
        }
        // The 1000 Club's screens and active Rewind hide the driving HUD.
        if ((club_open && club_menu.open()) || rally_entry != carview::RallyEntryPopup::kNone || rewind_buf.active()) {
          d.driving = false;
        }
        if (!campaign_hide_hud && !fullscreen_replace_ui) carview::build_drive_hud(list, d, float(width), float(height));
        // Brief white flash on confirming START RACE (CAMERAS.md:85, UI_LAYOUTS.md:121-125).
        if (pre_race_flash_t >= 0.0 && pre_race_flash_t < 0.12) {
          const float fa = float(std::clamp(1.0 - pre_race_flash_t / 0.12, 0.0, 1.0)) * 0.65f;
          list.fullscreen_backdrop(0.0f, 0.0f, float(width), float(height),
                                   carview::ui::rgba(255, 255, 255, uint8_t(fa * 255.0f)));
        }
        // The intro video ended (or was skipped): the home screen.
        if (rally_enter_after_video && !app.fmv_player.active()) {
          rally_enter_after_video = false;
          rally_enter();
        }
        if (club_open && club_menu.screen == carview::ClubMenu::Screen::kIntro && !app.fmv_player.active())
          club_menu_press(carview::ClubMenu::Button::kAccept);
        // The 1000 Club's v4 HUD (947_HUD's HUDCarChallengePrompt) replaces the
        // hand-drawn strip and medal ceremony when the title update has it.
        bool club_v4_hud = false;
        if (club_open) {
          if (!club_menu.open() ||
              !carview::draw_club_menu(list, club_menu, club_menu_data, float(width), float(height), &d)) {
            const auto club_sc = build_club_screen();
            carview::draw_club_screen(list, width, height, club_sc);
          }
        } else if (car_club_open) {
          carview::CarClubScreenState cc;
          cc.active = true;
          cc.club_name = app.saved.car_club_name;
          cc.club_tag = app.saved.car_club_tag;
          cc.selected = car_club_pick;
          cc.borrowed_garage_id = app.have_garage ? app.career_garage.club_borrowed_garage_id : 0;
          cc.notice = car_club_notice;
          for (size_t ci = 0; ci < app.baked_cars.size(); ++ci) {
            carview::CarClubCarEntry ce;
            ce.media_name = app.baked_cars[ci];
            ce.display_name = carview::car_name(ce.media_name);
            ce.active = (ce.media_name == app.car);
            if (app.have_garage && ci < app.pick_ids.size()) {
              ce.garage_id = app.pick_ids[ci];
              if (const garage::Car* gc = app.career_garage.find(app.pick_ids[ci])) {
                ce.car_id = int(gc->car_id);
                if (!app.class_bands.empty()) {
                  const std::string cls =
                      app.class_bands[size_t(garage::class_of(gc->performance_index, app.class_bands))].name;
                  ce.class_pi = cls + " " + std::to_string(garage::shown_index(gc->performance_index, app.class_bands));
                }
              }
            }
            if (ce.car_id <= 0 && app.have_career_catalog) {
              if (const auto* sp = app.career_catalog.find_car_by_media(ce.media_name)) ce.car_id = int(sp->car_id);
            }
            if (ce.car_id <= 0) ce.car_id = int(ci + 1);
            if (app.have_garage && ce.garage_id > 0) {
              const auto& sg = app.career_garage.club_shared_garage_ids;
              ce.shared = std::find(sg.begin(), sg.end(), ce.garage_id) != sg.end();
              ce.borrowed = (cc.borrowed_garage_id > 0 && ce.garage_id == cc.borrowed_garage_id);
            } else {
              ce.shared = std::find(app.saved.car_club_shared.begin(), app.saved.car_club_shared.end(), ce.car_id) !=
                          app.saved.car_club_shared.end();
            }
            cc.cars.push_back(std::move(ce));
          }
          list.clear();
          carview::draw_car_club_screen(list, width, height, cc);
        } else if (!app.show_title && !ceremony.active && !campaign_hide_hud && !app.rally_hub_open &&
                   !app.rally_service_open && !app.rally_results_open && !fullscreen_replace_ui && st.menu.empty() &&
                   rally_entry == carview::RallyEntryPopup::kNone) {
          club_v4_hud = carview::draw_club_hud(list, build_club_hud(), float(width), float(height));
          if (!club_v4_hud) {
            const auto cstrip = build_club_active_strip();
            if (cstrip.active) carview::draw_club_active_strip(list, width, height, cstrip);
          }
        }
        if (rally_entry != carview::RallyEntryPopup::kNone)
          carview::draw_rally_entry_popup(list, rally_entry, float(width), float(height));
        // No bottom banner under the v4 HUD or the Rally entry popup.
        club_v4_hud_shown = club_v4_hud || rally_entry != carview::RallyEntryPopup::kNone;
        if (club_ceremony.active) {
          club_ceremony.age = app.demo_club ? 1.2 : (vehicle.time() - club_ceremony_at);
          club_ceremony.dock_bottom_right = club_open;
          if (club_ceremony.age > club_ceremony.duration || club_v4_hud) club_ceremony.active = false;
          else carview::draw_club_medal_ceremony(list, width, height, club_ceremony);
        }
        if (!app.show_title && !ceremony.active && !campaign_hide_hud && radio_popup_gpu.alpha > 0.005f)
          carview::draw_radio_popup_gpu(list, radio_popup_gpu, float(width), float(height));
        if (app.story_intro.stage() == carview::StoryStage::kBootSplash)
          app.story_intro.draw_hud(list, float(width), float(height));
        if (app.story_intro.disclaimer_active()) {
          // The legal disclaimer, full screen on black.
          list.fullscreen_backdrop(0.0f, 0.0f, float(width), float(height), carview::ui::rgba(0, 0, 0));
          std::array<float, 4> uv{};
          if (carview::ui_texture(carview::disclaimer_texture(app.language), uv))
            list.image(0, 0, float(width), float(height), uv);
        }
        const bool suppress_campaign_hud =
            map_overlay.active || !st.menu.empty() || settings_page.is_open() || career_page.is_open() || hub_menu.open() ||
            events_page.is_open() || outpost_hub_open || garage_open || shop.is_open() || autoshow.is_open() ||
            paint_open || club_open || car_club_open || app.rally_hub_open || app.rally_service_open ||
            app.rally_results_open || grid_menu_open;
        if (!app.show_title && !ceremony.active && (!suppress_campaign_hud || app.campaign.is_blocking_gameplay())) {
          carview::campaign_ui::DrawContext cctx;
          cctx.screen_w = float(width);
          cctx.screen_h = float(height);
          cctx.wristband_points = app.career.wristband_points;
          cctx.collected_wristband = app.collected_wristband;
          cctx.popularity_rank = app.current_pop_rank();
          cctx.skip_vo_with_a = app.skip_vo_with_a;
          cctx.metric_units = app.metric_units;
          cctx.suppress_subtitle = !app.subtitles_enabled;
          cctx.catalog = app.have_career_catalog ? &app.career_catalog : nullptr;
          cctx.race_screens = race_screens.active() || entry_screens.active();
          // Headless runs do not step the career: its screens and fades would
          // stay frozen over every frame, so they are left out there.
          const bool in_race_or_entry = app.race != nullptr || race_screens.active() || entry_screens.active() ||
                                        event_summary_open() || entry_black || ftc_ticket_at >= 0.0 ||
                                        h2h_screens.active();
          if (app.campaign.ftc_active()) {
            if (!(app.headless && app.campaign.ftc().show_controls_screen()))
              carview::ftc_ui::draw(list, app.campaign.ftc(), float(width), float(height), live_controls.layout_id,
                                    live_controls.switch_handbrake_clutch, in_race_or_entry);
          } else {
            carview::campaign_ui::draw(list, app.campaign.flow(), cctx);
          }
          const bool suppress_hint = race_screens.active() || entry_screens.active() || event_summary_open() ||
                                     entry_black || ftc_ticket_at >= 0.0 || h2h_screens.active() ||
                                     (app.race && app.race->player_finished());
          const race::TutorMessage hint_msg = app.campaign.hint_message();
          const bool ftc_initial_drive =
              app.campaign.ftc_active() && app.campaign.ftc().stage() == race::FtcStage::kInitialDrive;
          const bool allow_hint = !ftc_initial_drive || hint_msg == race::TutorMessage::kAccelerate;
          if (!app.campaign.is_blocking_gameplay() && !suppress_hint && allow_hint)
            carview::ftc_ui::draw_hint(list, hint_msg, float(width), float(height));
        }
        if (app.fmv_player.active()) {
          list.clear();
          app.fmv_player.draw(list, float(width), float(height));
          carview::campaign_ui::draw_transition(list, app.campaign.flow().transition(), float(width), float(height));
        }
        // SKIP bubble (Start glyph) over story movies and in-engine cutscenes after a press.
        if (app.campaign.is_blocking_gameplay() &&
            (app.fmv_player.active() || app.campaign.cutscenes().active() || app.campaign.barn_discovery_active()) &&
            double(SDL_GetTicksNS()) * 1e-9 < fmv_skip_prompt_until) {
          const float s = float(height) / 720.0f;
          const float x0 = 70.0f * s, y0 = 654.0f * s, x1 = 146.0f * s, y1 = 681.0f * s;
          list.rect(x0, y0, x1, y1, carview::ui::rgba(16, 16, 16, 225), 3.0f * s);
          list.rect(x0, y1 - 1.0f * s, x0 + 4.0f * s, y1 + 5.0f * s, carview::ui::rgba(16, 16, 16, 225));
          carview::ui4::button_glyph(list, x0 + 15.0f * s, 0.5f * (y0 + y1), 9.0f * s, "START");
          list.text(x0 + 29.0f * s, 0.5f * (y0 + y1) - 10.0f * s, "SKIP",
                    carview::ui4::style(carview::ui::Font::kE, 20.0f * s, carview::ui4::kWhite));
        }
        // Retail H_BARN_FIND_HUD discovery ribbon triggered by CCutsceneShowBarnFindHUDSceneTrigger
        // at t=2.0 s inside BARNFIND_*_Discover (drawn over the cutscene, under fade overlays).
        {
          const double now_s = double(SDL_GetTicksNS()) * 1e-9;
          if (!app.show_title && !app.headless && !barn_cutscene_car_name.empty() &&
              now_s >= barn_hud_banner_start_s && now_s <= barn_hud_banner_until_s) {
            const float age = float(now_s - barn_hud_banner_start_s);
            const float rem = float(barn_hud_banner_until_s - now_s);
            const float alpha = std::clamp(std::min(age / 0.35f, rem / 0.45f), 0.0f, 1.0f);
            const float s = float(height) / 720.0f;
            const float bw = 540.0f * s, bh = 74.0f * s;
            const float bx = 0.5f * (float(width) - bw);
            const float by = float(height) - bh - 62.0f * s;
            const auto a_u8 = [&](uint8_t base) { return uint8_t(std::lround(float(base) * alpha)); };
            list.rect(bx, by, bx + bw, by + bh, carview::ui::rgba(14, 16, 20, a_u8(224)), 3.0f * s);
            list.rect(bx, by, bx + 5.0f * s, by + bh, carview::ui::rgba(0xF9, 0xA8, 0x25, a_u8(255)));
            list.text(bx + 20.0f * s, by + 11.0f * s,
                      "BARN FIND DISCOVERED  //  " + barn_cutscene_car_name + " IS BEING RESTORED",
                      carview::ui4::style(carview::ui::Font::kE, 17.5f * s,
                                          carview::ui::rgba(255, 255, 255, a_u8(255))));
            list.text(bx + 20.0f * s, by + 40.0f * s, "DAK WILL CALL YOU WHEN IT'S READY",
                      carview::ui4::style(carview::ui::Font::kB, 14.0f * s,
                                          carview::ui::rgba(249, 198, 72, a_u8(245))));
          }
        }
        if (!app.show_title && !app.headless)
          carview::ftc_ui::draw_overlay(list, app.campaign.screen_overlay(), float(width), float(height));
        {
          // The HUD's SAVING notice: shown strictly while a save write is genuinely in flight
          // (zero synthetic hold delay when kSavingMinSeconds == 0).
          const double now_s = double(SDL_GetTicksNS()) * 1e-9;
          const bool save_active =
              async_save_in_flight() ||
              (carview::kSavingMinSeconds > 0.0 && now_s - saving_shown_at < carview::kSavingMinSeconds);
          if (save_active && !app.show_title && !app.headless &&
              !app.fmv_player.active() && !map_open && !app.story_intro.disclaimer_active() &&
              (!app.campaign.ftc_active() || app.campaign.ftc().hud_visible()))
            carview::draw_saving_indicator(list, float(width), float(height), std::max(0.0, now_s - saving_shown_at));
        }
        // The hand-off fade runs on the wall clock: the HUD's clock stops
        // while the map or a paused flow holds the game, and a 1 s fade
        // stepped at most 0.05 s a frame ran ~8 s at capture frame rates
        // (first30i e1). The first frame after a blocking load steps 1/60.
        static double s_loading_fade_last_t = -1.0;
        const double fade_now = double(SDL_GetTicksNS()) * 1e-9;
        constexpr double kHandOffCardHold = 0.0;
        if (std::exchange(app.loading_hand_off, false) && !loading_screen.active()) {
          if (auto card = std::exchange(app.loading_hand_off_card, nullptr)) {
            // Held until the world is in (the render loop stops it), and
            // over the session's first placing.
            loading_screen.resume_from(*card);
            loading_min_until = loading_screen.elapsed() + kHandOffCardHold;
          } else {
            loading_screen.fade_in_from_black();
          }
          s_loading_fade_last_t = -1.0;
        }
        app.loading_hand_off_card.reset();
        if (loading_screen.active()) {
          s_loading_fade_last_t = fade_now;
          list.clear();
          loading_screen.draw(list, float(width), float(height));
        } else if (loading_screen.fading_out()) {
          const double fdt = s_loading_fade_last_t >= 0.0 ? std::clamp(fade_now - s_loading_fade_last_t, 0.0, 0.1)
                                                          : (1.0 / 60.0);
          s_loading_fade_last_t = fade_now;
          loading_screen.update(fdt);
          // Not over an open map: the career's map follows the tip card at
          // full brightness (first30i i3 q028400 card, q028440 map).
          if (loading_screen.visible() && !map_open) loading_screen.draw(list, float(width), float(height));
        } else {
          s_loading_fade_last_t = fade_now;
        }
        if (rewind_buf.active()) {
          const int kf_count = rewind_buf.keyframe_count();
          const double oldest_t = kf_count > 0 ? rewind_buf.keyframe(0).replay_time : 0.0;
          const double latest_t = kf_count > 0 ? std::max(vehicle.time(), rewind_buf.keyframe(kf_count - 1).replay_time) : 0.0;
          const auto rw_sc = carview::compute_rewind_scrubber(
              kf_count, drive::RewindConfig::kMaxKeyframes, rewind_buf.selected_slot(), oldest_t, latest_t,
              rewind_buf.playback_time(), d.time);
          carview::build_rewind_overlay(list, float(width), float(height), rewind_buf.is_rewinding(),
                                        rewind_buf.ui_state() == drive::RewindUiState::kLoopRewind,
                                        rewind_buf.is_paused_at_keyframe(), rewind_buf.at_oldest_slot(),
                                        rewind_buf.is_settling(), &rw_sc);
        }
        // AI-35: Snapshot the player's current car paint/livery when entering Autoshow and
        // restore it cleanly on Autoshow close/cancel so previewing swatches on the same car
        // model never mutates the player's active car.
        if (autoshow.is_open()) {
          if (!g_as_paint_guard.active || g_as_paint_guard.owner != this || g_as_paint_guard.sr != &host.showroom ||
              g_as_paint_guard.car_media != app.car) {
            g_as_paint_guard = AutoshowPaintGuard{this, &host.showroom, app.car, host.showroom.colour_index(), true,
                                                  false};
          }
        } else if (g_as_paint_guard.active) {
          if (g_as_paint_guard.mutated && running && g_as_paint_guard.owner == this &&
              g_as_paint_guard.sr == &host.showroom && g_as_paint_guard.car_media == app.car) {
            host.showroom.reset_paint_spec();
            if (g_as_paint_guard.colour_index < host.showroom.colours().size()) {
              host.showroom.preview_colour(g_as_paint_guard.colour_index);
            }
            if (app.have_garage) {
              if (const garage::Car* gc = app.career_garage.selected_car()) {
                if (app.baked_ids.count(gc->car_id) &&
                    lower_ascii(app.baked_ids.at(gc->car_id)) == lower_ascii(app.car)) {
                  bool applied_livery = false;
                  if (!gc->livery_file.empty()) {
                    std::filesystem::path liv_p(gc->livery_file);
                    if (liv_p.is_relative() && !app.save_path.empty()) liv_p = app.save_path.parent_path() / liv_p;
                    cars::LiveryDocument ldoc;
                    if (cars::load_livery_file(liv_p, ldoc, nullptr)) {
                      garage::apply_car_rim_paint(*gc, ldoc.paint, host.showroom.wheel_is_paintable());
                      host.showroom.set_paint_spec(ldoc.paint);
                      applied_livery = true;
                      if (!ldoc.layers.empty()) {
                        cars::LiveryLibrary llib;
                        const auto gr = app.game_root_of();
                        if (!gr.empty()) {
                          const auto lzip = gr / "media" / "Livery.zip";
                          if (std::filesystem::exists(lzip)) llib.open(lzip, nullptr);
                        }
                        std::vector<uint8_t> liv_rgba;
                        if (cars::composite_livery(
                                ldoc, llib.is_open() ? &llib : nullptr,
                                host.showroom.livery_planes().empty() ? nullptr : &host.showroom.livery_planes(),
                                liv_rgba, 1024)) {
                          std::string lerr;
                          host.showroom.set_custom_livery(liv_rgba.data(), 1024, 1024, lerr);
                        }
                      }
                    }
                  }
                  if (!applied_livery) {
                    cars::CarPaintSpec rim_spec{};
                    if (garage::apply_car_rim_paint(*gc, rim_spec, host.showroom.wheel_is_paintable())) {
                      host.showroom.set_paint_spec(rim_spec);
                    }
                  }
                }
              }
            }
          }
          g_as_paint_guard.active = false;
          g_as_paint_guard.mutated = false;
          g_last_as_sr = nullptr;
          g_last_as_media.clear();
          g_last_as_col = SIZE_MAX;
        }
        if (slice12.trainer_overlay.is_open()) {
          list.clear();
          carview::draw_trainer_ui4(list, float(width), float(height), slice12.trainer_overlay, slice12.trainer,
                                    app.career.credits, std::max(0, app.collected_wristband), slice12.save_tree_label);
        } else if (slice12.cam_editor_overlay.is_open()) {
          list.clear();
          carview::draw_camera_editor_ui4(list, float(width), float(height), slice12.cam_editor_overlay,
                                          slice12.ht_receiver.current_pose());
        } else if (mods_page.is_open()) {
          list.clear();
          carview::draw_mods_page(list, float(width), float(height), mods_page);
        } else if (save_page.is_open()) {
          list.clear();
          carview::draw_save_page(list, float(width), float(height), save_page, app.save_session);
        } else if (career_page.is_open() &&
                   (stats_tab >= 0 ||
                    (career_page.active_tab() == carview::CareerTab::kStats &&
                     carview::SceneScreen(carview::kStatsScene).ok()))) {
          // MY PROFILE > STATS or Career Board STATS tab on retail H_STATISTICS scene.
          list.clear();
          carview::StatsHud sh;
          sh.tab = carview::StatsTab(stats_tab >= 0 ? stats_tab : int(carview::StatsTab::kGeneral));
          if (stats_tab < 0) {
            std::vector<cars::PackInfo> tmp_packs;
            const carview::CareerSummary cs = app.career_summary(tmp_packs);
            stats_data = {};
            stats_data.victories = cs.victories;
            stats_data.podiums = cs.podiums;
            stats_data.races = cs.races;
            stats_data.total_winnings = cs.total_winnings;
            stats_data.cars_in_garage = cs.garage_cars;
            for (const auto& h : app.saved.car_history) stats_data.time_driven_s += h.time_driven;
            for (const auto& c : app.career_garage.cars) stats_data.parts_value += c.parts_value;
            stats_data.popularity_rank = app.current_pop_rank();
            stats_data.max_skills_score = std::max<int64_t>(
                app.saved.max_skills_score, app.skill_tracker ? app.skill_tracker->max_skills_score() : 0);
            stats_data.time_festival_s = app.saved.time_festival;
            stats_data.time_street_s = app.saved.time_street;
            stats_data.time_showcase_s = app.saved.time_exhibition;
          }
          sh.rows = carview::stats_rows(sh.tab, stats_data);
          sh.prompts = {{"B", carview::text_of(carview::stats_text::kBack)}};
          carview::draw_stats_screen(list, d, sh, float(width), float(height));
        } else if (career_page.is_open() &&
                   career_page.active_tab() == carview::CareerTab::kSponsorChallenges &&
                   carview::SceneScreen(carview::kSponsorScene).ok()) {
          // Career Board SPONSOR CHALLENGES tab on retail H_SPONSOR_CHALLENGE_STATUS scene.
          list.clear();
          const auto srows = sponsor_rows();
          carview::PauseScreenHud ps{};
          ps.screen = PauseMenu::Screen::kSponsorChallenges;
          ps.in_race = app.race != nullptr;
          ps.sponsors = &srows;
          ps.sponsor_selected = career_page.sponsor_selected();
          carview::draw_pause_screen(list, d, ps, float(width), float(height));
        } else if (settings_page.is_open()) {
          list.clear();
          bool drawn = false;
          if (options_page != carview::OptionsPage::kNone) {
            carview::OptionsHud oh;
            fill_options(oh);
            if (vehicle.time() < notice_until) oh.notice = notice;
            drawn = carview::draw_options_list(list, oh, float(width), float(height));
          }
          if (!drawn)
            carview::draw_settings_ui4(list, float(width), float(height), settings_page, settings_live_overlay);
        } else if (events_page.is_open()) {
          list.clear();
          static constexpr const char* kEvTabNames[carview::EventsPage::kTabCount] = {
              "ALL EVENTS", "FESTIVAL", "STREET", "SHOWCASE", "SHOWDOWN", "RIVALS"};
          const int ti = std::clamp(int(events_page.active_tab()), 0, int(carview::EventsPage::kTabCount) - 1);
          std::vector<std::string> ev_rows;
          ev_rows.reserve(events_page.entries().size());
          for (const auto& ent : events_page.entries()) {
            std::string row = ent.display_name;
            if (ent.best_place == 1) row += " [1ST]";
            else if (ent.best_place > 1) row += " [" + std::to_string(ent.best_place) + "]";
            else if (!ent.unlocked) row += " [LOCKED]";
            ev_rows.push_back(std::move(row));
          }
          std::string ev_detail;
          if (const auto* sel = events_page.selected_entry()) {
            ev_detail = sel->reason.empty() ? sel->display_name : (sel->display_name + "  -  " + sel->reason);
          }
          const bool ev_scene_drawn = draw_generic_title_scene(
              list, float(width), float(height),
              events_page.hub_filter() > 0 ? "STREET RACE HUB" : ("RACE CENTRAL - " + std::string(kEvTabNames[ti])),
              events_page.hub_filter() > 0 ? "STREET RACES" : "HORIZON EVENTS", ev_rows,
              int(events_page.selected_index()),
              {{"A", "ENTER"}, {"RB", "NEXT TAB"}, {"B", "BACK"}}, ev_detail);
          if (!ev_scene_drawn)
            carview::draw_events_ui4(list, float(width), float(height), events_page, app.class_bands);
        } else if (outpost_hub_open) {
          const freeroam::Outpost* op = app.have_outposts ? app.outposts.find_outpost(outpost_hub_id) : nullptr;
          std::vector<std::string> op_rows;
          op_rows.reserve(outpost_hub_items.size());
          for (const auto& item : outpost_hub_items) op_rows.push_back(item.label);
          std::string op_detail;
          if (!outpost_hub_items.empty() && outpost_hub_pick < outpost_hub_items.size()) {
            const auto& sel = outpost_hub_items[outpost_hub_pick];
            op_detail = sel.detail_lines.empty() ? sel.detail_title : (sel.detail_title + "  -  " + sel.detail_lines[0]);
          }
          list.clear();
          const bool op_scene_drawn = draw_generic_title_scene(
              list, float(width), float(height), "HORIZON OUTPOST",
              op ? op->display_name : std::string("HORIZON OUTPOST"), op_rows, int(outpost_hub_pick),
              {{"A", "SELECT"}, {"B", "BACK"}}, op_detail);
          if (!op_scene_drawn) {
            std::vector<carview::OutpostMissionCard> mcards;
            mcards.reserve(outpost_hub_items.size());
            for (const auto& item : outpost_hub_items) {
              carview::OutpostMissionCard mc;
              mc.title = item.detail_title.empty() ? item.label : item.detail_title;
              mc.detail_lines = item.detail_lines;
              if (item.kind == OutpostHubItem::kPrStunt) {
                mc.is_stunt = true;
                const freeroam::PrStunt* pst = app.have_outposts ? app.outposts.find_stunt(item.ref_id) : nullptr;
                mc.completed = app.outpost_progress.is_stunt_completed(item.ref_id);
                mc.kind_label = pst ? freeroam::pr_stunt_kind_name(pst->kind) : "PR STUNT";
                mc.art_style = (pst && pst->kind == freeroam::PrStuntKind::kPhoto)   ? 12
                               : (pst && pst->kind == freeroam::PrStuntKind::kSkill) ? 11
                                                                                     : 10;
                if (pst) {
                  if (pst->kind == freeroam::PrStuntKind::kSpeed) {
                    const double tgt_mph = pr_stunt_target_mph(*pst, app.race_options.difficulty);
                    mc.target_line = "TARGET: " + carview::format_speed_unit(tgt_mph, app.metric_units, false);
                  } else if (pst->kind == freeroam::PrStuntKind::kSkill) {
                    const int tgt_pts = pr_stunt_target_points(*pst, app.race_options.difficulty);
                    mc.target_line = "TARGET: " + carview::thousands(tgt_pts) + " PTS";
                  } else {
                    mc.target_line = "REACH LANDMARK & SNAP PHOTO";
                  }
                  mc.reward_line = "FAST TRAVEL DISCOUNT";
                }
                mc.status_line = mc.completed ? "COMPLETED (REPLAY)" : "NEW PR STUNT";
              } else {
                mc.is_stunt = false;
                mc.is_garage = item.kind == OutpostHubItem::kGarage;
                mc.kind_label = (item.kind == OutpostHubItem::kGarage)       ? "GARAGE"
                                : (item.kind == OutpostHubItem::kNearbyEvents) ? "EVENTS"
                                                                               : "FAST TRAVEL";
                mc.art_style = (item.kind == OutpostHubItem::kNearbyEvents) ? 2 : 1;
                mc.target_line = item.detail_lines.empty() ? item.label : item.detail_lines[0];
                // The card's price line: the map's fee (the detail lines' third,
                // which the card does not draw).
                if (item.kind == OutpostHubItem::kFastTravelOutpost) {
                  const int64_t fee = outpost_travel_fee(item.ref_id);
                  mc.reward_line = carview::thousands(std::max<int64_t>(0, fee)) + " CR";
                } else if (item.kind == OutpostHubItem::kFastTravelFestival) {
                  mc.reward_line = "0 CR";  // the map's FAST TRAVEL (0 Cr)
                }
                mc.status_line = "SELECT";
              }
              mcards.push_back(std::move(mc));
            }
            carview::draw_outpost_hub_ui4(list, float(width), float(height),
                                          op ? op->display_name : std::string("HORIZON OUTPOST"), mcards,
                                          int(outpost_hub_pick));
          }
        } else if (autoshow.is_open()) {
          // Live 3D showroom car sync (108_C_BUY_CARSELECT / 114_C_BUY_BUYCAR_COLOR):
          // sync the 3D showroom car model & factory paint (preserving factory
          // stripes, race liveries, and ColorShaderSettings<seq>.xml overrides)
          // only when the car, showroom target, swatch, or paint finish changes.
          if (const carview::AutoshowCar* sel_as = autoshow.selected_car()) {
            const std::string& target_media = sel_as->dealer.media_name;
            Showroom* paint_target = nullptr;
            if (!target_media.empty() && target_media != app.car) {
              poll_async_guest_loads();
              auto it = festival_guests.find(target_media);
              if (it == festival_guests.end()) {
                request_guest_load_async(target_media, target_media, ShowroomOptions{}, 36);
              }
              if (it != festival_guests.end() && it->second) {
                paint_target = it->second.get();
                host.showroom.set_draw_car(false);
                Showroom::Instance inst{};
                inst.car = paint_target;
                inst.model[0] = 1.0f;
                inst.model[5] = 1.0f;
                inst.model[10] = 1.0f;
                inst.model[15] = 1.0f;
                host.showroom.set_instances({inst});
              }
            } else {
              host.showroom.set_draw_car(true);
              host.showroom.set_instances({});
              paint_target = &host.showroom;
            }
            if (paint_target) {
              const size_t cur_col = autoshow.selected_colour_index();
              const carview::AutoshowPaintFinish cur_fin = autoshow.paint_finish();
              if (paint_target != g_last_as_sr || target_media != g_last_as_media || cur_col != g_last_as_col ||
                  cur_fin != g_last_as_fin) {
                g_last_as_sr = paint_target;
                g_last_as_media = target_media;
                g_last_as_col = cur_col;
                g_last_as_fin = cur_fin;
                const carview::AutoshowSwatch* sw = autoshow.selected_swatch();
                size_t match_idx = SIZE_MAX;
                if (sw && cur_fin == carview::AutoshowPaintFinish::kFactory) {
                  const auto& cols = paint_target->colours();
                  for (size_t ci = 0; ci < cols.size(); ++ci) {
                    if (int(cols[ci].sequence) == sw->sequence) {
                      match_idx = ci;
                      break;
                    }
                  }
                  if (match_idx == SIZE_MAX && cur_col < cols.size()) match_idx = cur_col;
                }
                if (match_idx != SIZE_MAX) {
                  if (paint_target == &host.showroom) g_as_paint_guard.mutated = true;
                  paint_target->preview_colour(match_idx);
                } else {
                  const cars::CarPaintSpec spec = autoshow.preview_paint_spec();
                  if (spec.body.active || spec.calipers.active) {
                    if (paint_target == &host.showroom) g_as_paint_guard.mutated = true;
                    paint_target->set_paint_spec(spec);
                  }
                }
              }
            }
          }
          list.clear();
          // Keep 108_C_BUY_CARSELECT and 115_C_BUY_MFRSELECT active behind H_MESSAGE_POPUP during buy-confirm.
          car_list_drawn = false;
          make_list_drawn = false;
          if (autoshow.step() != carview::AutoshowStep::kMakeSelect) make_none_affordable = false;
          bool color_screen_drawn = false;
          if (autoshow.step() == carview::AutoshowStep::kCarSelect) {
            carview::CarListHud cl;
            fill_autoshow_list(cl);
            if (vehicle.time() < notice_until) cl.notice = notice;
            car_list_drawn = carview::draw_car_list(list, d, cl, float(width), float(height));
          } else if (autoshow.step() == carview::AutoshowStep::kMakeSelect) {
            // The manufacturer select on the original's 115.
            carview::MakeListHud ml;
            fill_make_list(ml);
            if (vehicle.time() < notice_until) ml.notice = notice;
            make_list_drawn = carview::draw_make_list(list, d, ml, float(width), float(height));
          } else if (autoshow.step() == carview::AutoshowStep::kColorSelect) {
            // Retail 1:1 Select Paint screen on the original's 114_C_BUY_BUYCAR_COLOR.
            color_screen_drawn = carview::draw_buy_car_color(
                list, float(width), float(height), autoshow, app.class_bands, app.career.credits,
                vehicle.time() < notice_until ? notice : std::string());
          }
          if (!car_list_drawn && !make_list_drawn && !color_screen_drawn)
            carview::draw_autoshow_hud(list, float(width), float(height), autoshow, app.class_bands, app.career.credits,
                                       vehicle.time() < notice_until ? notice : std::string(), app.metric_units);
        } else if (shop.is_open()) {
          list.clear();
          shop.set_metric_units(app.metric_units);
          shop.set_rally_installed(app.rally_catalog.loaded || app.saved.has_rally);
          carview::draw_upgrade_shop_hud(list, float(width), float(height), shop, app.class_bands, discount(),
                                         app.career.credits, carview::car_name(app.car),
                                         vehicle.time() < notice_until ? notice : std::string(), app.metric_units);
        } else if (paint_open && livery_editor.is_open()) {
          list.clear();
          carview::draw_livery_editor_hud(list, float(width), float(height), livery_editor, carview::car_name(app.car),
                                          vehicle.time() < notice_until ? notice : std::string());
        } else if (garage_open && garage_barn_finds) {
          // BARN FINDS on 108.
          list.clear();
          carview::CarListHud cl;
          fill_garage_list(cl);
          if (vehicle.time() < notice_until) cl.notice = notice;
          car_list_drawn = carview::draw_car_list(list, d, cl, float(width), float(height));
        } else if (garage_open && app.have_garage && !app.career_garage.cars.empty()) {
          car_list_drawn = false;
          if (garage_browser.visible().empty()) {
            const cars::PartsDb* gdb =
                (app.parts_db.valid() && app.parts_db.wait_for(std::chrono::seconds(0)) == std::future_status::ready)
                    ? app.parts_db.get().get()
                    : nullptr;
            garage_browser.refresh(app.career_garage, gdb, app.class_bands);
          }
          if (!garage_browser.visible().empty()) {
            // MY GARAGE on 108; the engine's page without the scene.
            list.clear();
            carview::CarListHud cl;
            fill_garage_list(cl);
            if (vehicle.time() < notice_until) cl.notice = notice;
            car_list_drawn = carview::draw_car_list(list, d, cl, float(width), float(height));
            if (!car_list_drawn)
              carview::draw_garage_hud(list, float(width), float(height), garage_browser, app.class_bands,
                                       app.career.credits, vehicle.time() < notice_until ? notice : std::string(),
                                       app.metric_units);
          }
        } else if (hub_menu.open() && !career_page.is_open() && !achievements.screen_open() && !paint_open &&
                   !garage_open && !photo_mode.active()) {
          // MY PROFILE, OPTIONS, the workshop, the paint booth, photo mode:
          // H_GENERIC over the world (the HUD hidden).
          carview::HubMenuHud hm;
          carview::fill_hub_menu(hub_menu, hm);
          if (vehicle.time() < notice_until) hm.notice = notice;
          list.clear();
          carview::draw_hub_menu(list, hm, float(width), float(height));
        }
        if (barn_card.visible) {
          carview::draw_barn_find_hud(list, float(width), float(height), barn_card);
        }
        const bool show_track_chip = !app.show_title && !app.fmv_player.active() && !barn_card.visible && !ceremony.active && !map_overlay.active && !grid_menu_open &&
                                     st.menu.empty() && !career_page.is_open() && !hub_menu.open() && !settings_page.is_open() &&
                                     !shop.is_open() && !autoshow.is_open() && !garage_open && !event_summary_open() &&
                                     !events_page.is_open() && !outpost_hub_open && !paint_open && !club_open &&
                                     !car_club_open && !rewind_buf.active();
        // The tracked-achievement card is the engine's own (opt-in HUD row);
        // unlock toasts are suppressed over post-race CASH REWARD and blackout
        // screens so they never collide with reward readouts (Q351/Q352).
        const bool suppress_ach_toasts =
            (race_screens.active() && (race_screens.screen() == race_flow::Screen::kCashReward ||
                                       race_screens.screen() == race_flow::Screen::kBlackOut ||
                                       race_screens.screen() == race_flow::Screen::kDone)) ||
            entry_black || race_quitting || app.fmv_player.active();
        if (!suppress_ach_toasts) {
          achievements.build_hud_overlays(list, float(width), float(height),
                                          show_track_chip && live_hud.tracked_achievement);
        }
        if (!touch_blocks_driving() && !campaign_hide_hud && !barn_card.visible && st.menu.empty()) {
          app.touch_controls.build_overlay(list, float(width), float(height), touch_clock_s(), false, &last_hud_vp,
                                          app.frame_stats.fps());
        }
        auto append_modern_overlays = [&](carview::ui::List& target_list) {
          float perf_right_inset = 0.0f;
          if (host.perf_overlay_open) {
            const auto vram = host.renderer.vram_stats();
            const auto ws = host.showroom.world_draw_stats();
            const auto wt = host.showroom.world_texture_stats();
            const auto up = host.renderer.active_upscaler();
            const auto fg = host.renderer.active_frame_gen();
            carview::PerfInfo pinfo;
            const auto rex = host.renderer.render_width()
                                 ? carview::modern::Extent{host.renderer.render_width(), host.renderer.render_height()}
                                 : host.renderer.expected_render_extent(uint32_t(width), uint32_t(height));
            const uint32_t out_w = host.renderer.target_width() ? host.renderer.target_width() : uint32_t(width);
            const uint32_t out_h = host.renderer.target_height() ? host.renderer.target_height() : uint32_t(height);
            pinfo.fps = app.frame_stats.fps();
            pinfo.fps_1pct_low = app.frame_stats.ms_low_fps(0.01);
            pinfo.fps_01pct_low = app.frame_stats.ms_low_fps(0.001, 5.0, 600);
            const double raw_cpu = host.last_frame_cpu_ms >= 0.0 ? host.last_frame_cpu_ms : app.frame_stats.ms_avg();
            const double dt_s = pinfo.fps > 1.0 ? (1.0 / pinfo.fps) : (1.0 / 60.0);
            host.perf_smoother.update(dt_s, raw_cpu, host.renderer.gpu_frame_ms(), host.renderer.gpu_stages(), pinfo);
            const double hw_now_s = std::chrono::duration<double>(
                std::chrono::steady_clock::now().time_since_epoch()).count();
            const double hw_frame_ms = pinfo.fps > 1.0 ? (1000.0 / pinfo.fps) : (dt_s * 1000.0);
            const auto& hw = host.hw_sampler.sample(hw_now_s, pinfo.gpu_ms, hw_frame_ms, 0.5);
            pinfo.rss_mib = hw.proc_rss_mib;
            pinfo.has_hw_telemetry = hw.valid;
            pinfo.sys_cpu_pct = hw.sys_cpu_pct;
            pinfo.proc_cpu_pct = hw.proc_cpu_pct;
            pinfo.gpu_util_pct = hw.gpu_util_pct;
            pinfo.sys_ram_used_gib = hw.sys_ram_used_gib;
            pinfo.sys_ram_total_gib = hw.sys_ram_total_gib;
            pinfo.swap_used_gib = hw.swap_used_gib;
            pinfo.hw_pressure_badge = hw.pressure_badge;
            if (app.headless && pinfo.fps < 0.5 && pinfo.cpu_ms > 0.1) pinfo.fps = 1000.0 / pinfo.cpu_ms;
            pinfo.generated_fps = app.frame_stats.generated_fps();
            pinfo.show_graph = true;
            pinfo.frame_ms_history = app.frame_stats.recent_frame_ms(96);
            pinfo.target_fps = host.active_graphics.fps_cap > 0 ? host.active_graphics.fps_cap : host.display_hz;
            pinfo.render_w = rex.w;
            pinfo.render_h = rex.h;
            pinfo.output_w = out_w;
            pinfo.output_h = out_h;
            pinfo.pixel_density = host.renderer.pixel_density();
            pinfo.drs_scale = host.renderer.drs_scale();
            pinfo.vram_used = vram.device_local_usage ? vram.device_local_usage : vram.allocation_bytes;
            pinfo.vram_budget = vram.device_local_budget;
            pinfo.world_tex_count = wt.resident_count;
            pinfo.world_tex_bytes = wt.resident_bytes;
            pinfo.upload_queue = uint32_t(host.showroom.deferred_upload_queue_size());
            pinfo.streaming_active = host.streamer && host.streamer->gathering();
            pinfo.resident_draws = host.showroom.gpu_resident_draws();
            pinfo.resident_cells =
                host.streamer ? uint32_t(host.streamer->stats().world_models + host.streamer->stats().far_models) : 0u;
            pinfo.draws_drawn = uint32_t(ws.drawn);
            pinfo.draws_culled = uint32_t(ws.culled);
            pinfo.world_triangles = uint32_t(ws.indices / 3u);
            pinfo.shadow_draws = host.showroom.shadow_draw_count();
            pinfo.hiz_culled = host.showroom.gpu_hiz_culled();
            pinfo.ui_shapes = host.renderer.last_ui_shape_count();
            pinfo.hdr = host.renderer.hdr_active() != carview::modern::HdrMode::kOff;
            const auto active_vsync = host.renderer.vsync_active();
            pinfo.vsync = active_vsync == carview::modern::VSync::kImmediate ? "IMMEDIATE"
                          : active_vsync == carview::modern::VSync::kMailbox ? "MAILBOX"
                                                                             : "FIFO";
            pinfo.upscaler = up.label;
            pinfo.frame_generation = carview::modern::frame_gen_name(fg);
            {
              std::string feat;
              auto add_f = [&](const char* t) {
                if (!feat.empty()) feat += ' ';
                feat += t;
              };
              const uint32_t msaa = host.renderer.samples();
              if (msaa > 1u) {
                char mb[16];
                std::snprintf(mb, sizeof mb, "MSAA%ux", msaa);
                add_f(mb);
              }
              if (host.active_graphics.aa == carview::modern::AaMode::kFxaaWorld ||
                  host.active_graphics.aa == carview::modern::AaMode::kFxaaAll)
                add_f("FXAA");
              if (host.active_graphics.ssao != carview::modern::SsaoQuality::kOff) add_f("GTAO");
              if (host.active_graphics.contact_shadows != carview::modern::ContactShadows::kOff) add_f("SSCS");
              if (host.active_graphics.ssr != carview::modern::SsrQuality::kOff) add_f("SSR");
              if (host.active_graphics.volumetric_fog != carview::modern::VolumetricFog::kOff) add_f("VOL");
              if (host.renderer.active_rt_mode() != carview::rt::RtMode::kOff) add_f("RT");
              if (host.renderer.vrs_active()) add_f("VRS");
              pinfo.render_features = std::move(feat);
            }
            pinfo.backend = host.renderer.active_backend_label();
            pinfo.device = host.renderer.device_name();
            pinfo.build = std::string("shift-engine ") + SHIFT_GIT_COMMIT + " (" + SHIFT_BUILD_CONFIG + ")";
            {
              const auto pos = vehicle.position();
              pinfo.has_world_telemetry = true;
              pinfo.speed_kmh = std::fabs(vehicle.speed()) * 3.6;
              pinfo.metric_units = app.metric_units;
              pinfo.gear = vehicle.gear();
              pinfo.rpm = vehicle.rpm();
              pinfo.world_pos = {float(pos.x), float(pos.y), float(pos.z)};
              pinfo.audio_underruns = app.audio_host.telemetry().underruns;
              const double now_mono_s =
                  std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
              if (!last_hitch_text.empty() && now_mono_s <= last_hitch_until_s) {
                pinfo.last_hitch_text = last_hitch_text;
              }
            }
            carview::build_perf_overlay(target_list, pinfo, float(width), float(height), 1.0f);
            perf_right_inset = carview::perf_overlay_right_inset(pinfo, float(width), float(height), 1.0f);
          }
          if (host.inspector_open) {
            host.renderer.set_hiz_preview_view(host.showroom.hiz_image_view());
            std::vector<uint8_t> insp_rgba;
            uint32_t insp_w = 0, insp_h = 0;
            if (host.renderer.take_inspector_preview(insp_rgba, insp_w, insp_h) && insp_w > 0 && insp_h > 0) {
              host.has_inspector_preview = carview::ui::atlas_update("inspector.preview", insp_w, insp_h, insp_rgba,
                                                                host.inspector_preview_uv);
            }
            const auto vram = host.renderer.vram_stats();
            const auto ws = host.showroom.world_draw_stats();
            const auto up = host.renderer.active_upscaler();
            const auto rex = host.renderer.render_width()
                                 ? carview::modern::Extent{host.renderer.render_width(), host.renderer.render_height()}
                                 : host.renderer.expected_render_extent(uint32_t(width), uint32_t(height));
            carview::FrameInspectorSnapshot snap;
            snap.open = true;
            snap.view = host.inspector_view;
            snap.render_w = rex.w;
            snap.render_h = rex.h;
            snap.output_w = host.renderer.target_width() ? host.renderer.target_width() : uint32_t(width);
            snap.output_h = host.renderer.target_height() ? host.renderer.target_height() : uint32_t(height);
            snap.cpu_ms = host.last_frame_cpu_ms >= 0.0 ? host.last_frame_cpu_ms : app.frame_stats.ms_avg();
            snap.gpu_ms = host.renderer.gpu_frame_ms();
            snap.pass_timings = host.renderer.gpu_stages();
            snap.world_draws = uint32_t(ws.drawn);
            snap.world_culled = uint32_t(ws.culled);
            snap.world_triangles = uint32_t(ws.indices / 3);
            snap.shadow_draws = uint32_t(host.showroom.shadow_draw_count());
            snap.shadow_cars = uint32_t(host.showroom.shadow_car_count());
            snap.resident_draws = host.showroom.gpu_resident_draws();
            snap.resident_cells =
                host.streamer ? uint32_t(host.streamer->stats().world_models + host.streamer->stats().far_models) : 0u;
            snap.vram_used = vram.device_local_usage ? vram.device_local_usage : vram.allocation_bytes;
            snap.vram_budget = vram.device_local_budget;
            snap.vrs_active = host.renderer.vrs_active();
            snap.reverse_z = host.renderer.reverse_z();
            snap.z_prepass = app.z_prepass;
            snap.hdr_mode = host.renderer.hdr_active() == carview::modern::HdrMode::kHdr10
                                ? "HDR10"
                                : host.renderer.hdr_active() == carview::modern::HdrMode::kScRgb ? "scRGB" : "SDR";
            snap.upscaler = carview::modern::upscaler_name(up.active);
            snap.preview_uv = host.inspector_preview_uv;
            snap.has_preview = host.has_inspector_preview;
            carview::build_frame_inspector(target_list, snap, float(width), float(height), perf_right_inset);
          }
          if (app.playtest_recorder.active()) {
            const float u = std::max(0.5f, float(height) / 720.0f);
            const float rx = 14.0f * u, ry = 12.0f * u;
            const uint32_t bugs_n = app.playtest_recorder.bug_count();
#if defined(__APPLE__)
            std::string badge = "REC  Cmd+Shift+B / Back+RB: Mark Bug";
#else
            std::string badge = "REC  F11 / Back+RB: Mark Bug";
#endif
            if (bugs_n > 0) badge += " (" + std::to_string(bugs_n) + ")";
            const carview::ui::TextStyle ts = carview::ui4::style(carview::ui::Font::kB, 11.5f * u, carview::ui::rgba(245, 245, 248, 235));
            const float bw = carview::ui::List::measure(badge, ts) + 26.0f * u;
            const float bh = 22.0f * u;
            target_list.rect(rx, ry, rx + bw, ry + bh, carview::ui::rgba(14, 15, 20, 180));
            target_list.circle(rx + 10.0f * u, ry + 0.5f * bh, 4.0f * u, carview::ui::rgba(240, 56, 72, 255));
            target_list.text(rx + 19.0f * u, ry + 5.0f * u, badge, ts);
          }
        };
        append_modern_overlays(list);
        upload_ui_atlas(host.renderer, !ui_atlas_synced);
        ui_atlas_synced = true;
        last_ui_hits.assign(list.hits().begin(), list.hits().end());
        last_ui_w = width;
        last_ui_h = height;
        host.renderer.set_ui(list.items());
        if (!legacy_hud_cleared) host.renderer.set_overlay({}, 0, 0, 0, 0, 0), legacy_hud_cleared = true;
        hud_height = int(carview::drive_hud_dial_height(float(height)));
}

}  // namespace carview
