#include "drive_session.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "cars/livery.h"
#include "fh1data/archive.h"
#include "cars/sources.h"
#include "settings.h"

namespace carview {

void DriveSession::sync_pick() {
          const size_t synced = carview::sync_picker_index(app.baked_cars, app.pick_ids, app.career_garage.selected, lower_ascii(app.car));
          pick = synced;
          garage_pick = synced;
          if (app.baked_cars.empty()) picking = false;
}

void DriveSession::browse(int by) {
          if (app.baked_cars.empty()) return;
          if (pick >= app.baked_cars.size()) sync_pick();
          pick = (pick + app.baked_cars.size() + size_t(by + int(app.baked_cars.size()))) % app.baked_cars.size();
          picking = true;
          title_at = 0;  // show it now
}

void DriveSession::take_pick() {
          if (!picking || app.baked_cars.empty()) return;
          if (pick >= app.baked_cars.size()) sync_pick();
          if (pick >= app.baked_cars.size()) return;
          // Restart with that car where this one stands.
          const drive::Vec3 at = vehicle.position();
          const drive::Vec3 fwd = drive::rotate(vehicle.orientation(), {0, 0, 1});
          app.spawn[0] = at.x;
          app.spawn[1] = at.y;
          app.spawn[2] = at.z;
          app.spawn[3] = std::atan2(fwd.x, fwd.z);
          app.have_spawn = true;
          app.next_car = app.baked_cars[pick];
          if (pick < app.pick_ids.size()) {
            app.career_garage.selected = app.pick_ids[pick];
            app.write_career_garage();
          }
          running = false;
}

void DriveSession::put_back() {
          // AI-22: During an active race or Rally stage, route manual Reset onto the
          // race's own racing line with post-reset ghosting (avoiding free-roam SafeReset
          // dropping the car off-route or without HandOfGod ghost protection).
          bool placed = false;
          if (app.race) {
            const drive::Vec3 cur = vehicle.position();
            if (host.ground) {
              const double cx = host.streamer ? host.streamer->centre_x() : cur.x;
              const double cz = host.streamer ? host.streamer->centre_z() : cur.z;
              const double rad = host.streamer ? host.streamer->collision_radius() : 200.0;
              app.race->reset_player(vehicle, *host.ground, cx, cz, rad);
              placed = true;
            }
            if (!placed && app.race->racing_line().size() >= 2) {
              const double p = app.race->player_progress();
              double x = 0.0, y = 0.0, z = 0.0, h = 0.0;
              app.race->racing_line().pose(p, 0.0, x, y, z, h);
              double gy = y;
              if (host.ground && world::road_ground_height(*host.ground, x, z, y, gy)) y = gy;
              vehicle.reset({x, y + 0.05, z}, h);
              std::printf("t %.2f s: race manual reset to line at %.0f m\n", vehicle.time(), p);
              placed = true;
            }
            if (placed) {
              reset_ux.ghost_remaining_s = std::max(reset_ux.ghost_remaining_s, reset_timing.post_reset_non_collide);
            }
          }
          if (!placed) {
            world::Spawn where;
            double away = 0;
            if (host.streamer && safe_reset_ok && safe_reset.place(*host.streamer, vehicle, &away))
              std::printf("t %.2f s: put back on the road %.1f m away\n", vehicle.time(), away);
            else if (host.streamer && world::recover(*host.streamer, vehicle, &where))
              std::printf("t %.2f s: put back on the road %.1f m away (nearest road triangle)\n", vehicle.time(),
                          where.distance);
            else
              vehicle.reset(host.start, host.start_heading);
            reset_ux.ghost_remaining_s = std::max(reset_ux.ghost_remaining_s, reset_timing.post_reset_non_collide);
            if (app.speed_tracker) app.speed_tracker->cancel_active();
          }
          camera_pull = CameraPull{};
          rig.restart();
          rig_accel.reset();
          rewind_buf.reset_history(vehicle.time());
          world_rewind_snaps.clear();
}

void DriveSession::open_garage_browser(bool barn_finds) {
          garage_barn_finds = barn_finds;
          sync_pick();
          // A ready barn is collected on the Barn Finds list, with its
          // COLLECT CAR popup (fill_garage_list, garage_popup_accept).
          garage_popup = GaragePopup::kNone;
          garage_show_specs = true;
          if (barn_finds) {
            // The cursor on the first barn ready to collect, else the first.
            barn_pick = 0;
            for (size_t bi = 0; bi < app.collectibles.barns.size() && bi < app.progress.barns.size(); ++bi)
              if (app.progress.barns[bi].status == freeroam::kBarnReady) {
                barn_pick = bi;
                break;
              }
          }
          garage_sell_confirm_id = -1;
          if (app.have_garage && !app.career_garage.cars.empty()) {
            const cars::PartsDb* gdb =
                (app.parts_db.valid() && app.parts_db.wait_for(std::chrono::seconds(0)) == std::future_status::ready)
                    ? app.parts_db.get().get()
                    : nullptr;
            garage_browser.refresh(app.career_garage, gdb, app.class_bands);
            const auto& vis = garage_browser.visible();
            for (size_t gi = 0; gi < vis.size(); ++gi) {
              if (vis[gi].is_current) {
                const int cur_i = int(garage_browser.selected_index());
                if (int(gi) != cur_i) garage_browser.move(int(gi) - cur_i);
                break;
              }
            }
          }
          garage_open = true;
          garage_from = GarageFrom::kNone;  // the caller says where it came from
          app.audio_host.trigger_ui(audio::UiCue::kMenuOpen);
}

void DriveSession::close_garage_browser() {
          garage_open = false;
          garage_barn_finds = false;
          garage_sell_confirm_id = -1;
          app.hub_orbit_dragging = false;
          app.hub_orbit_dragged = false;
          app.audio_host.trigger_ui(audio::UiCue::kCancel);
          // Back one screen, as the original's B: the outpost's hub or the
          // pause menu it was chosen on, not free roam.
          const GarageFrom from = garage_from;
          garage_from = GarageFrom::kNone;
          if (from == GarageFrom::kOutpostHub && !outpost_hub_id.empty()) {
            const size_t pick = outpost_hub_pick;
            open_outpost_hub(outpost_hub_id);
            if (pick < outpost_hub_items.size()) outpost_hub_pick = pick;
          } else if (from == GarageFrom::kPause) {
            menu.open = true;
            menu.screen = garage_pause_screen;  // the EXTRAS list, GARAGE kept
            menu.selected = garage_pause_selected;
            menu.shown_selected = -1;
          }
}

void DriveSession::sync_livery_preview(bool recomposite_vinyls) {
          host.showroom.set_paint_spec(livery_editor.document().paint);
          if (recomposite_vinyls) {
            std::vector<uint8_t> rgba;
            if (livery_editor.composite_1024(host.showroom.livery_planes().empty() ? nullptr : &host.showroom.livery_planes(),
                                             rgba, 1024)) {
              std::string lerr;
              host.showroom.set_custom_livery(rgba.data(), 1024, 1024, lerr);
            }
          }
}

void DriveSession::open_paint() {
          if (!app.pre_loaner_car.empty() || app.pr_stunt_loaner_active) {
            notice = "PAINT SHOP UNAVAILABLE IN LOANER / TEST DRIVE CAR";
            notice_until = vehicle.time() + 3.0;
            app.audio_host.trigger_ui(audio::UiCue::kCancel);
            return;
          }
          paint_before = host.showroom.colour_index();
          const cars::PartsDb* db_ptr =
              (app.parts_db.valid() && app.parts_db.wait_for(std::chrono::seconds(0)) == std::future_status::ready)
                  ? app.parts_db.get().get()
                  : nullptr;
          int64_t cid = info.car_id;
          std::filesystem::path liv_p;
          if (app.have_garage) {
            if (const garage::Car* sel = app.career_garage.selected_car()) {
              cid = sel->car_id;
              if (!sel->livery_file.empty()) {
                liv_p = sel->livery_file;
                if (liv_p.is_relative() && !app.save_path.empty()) liv_p = app.save_path.parent_path() / liv_p;
              } else if (!app.save_path.empty()) {
                liv_p = app.save_path.parent_path() / "liveries" / ("car_" + std::to_string(sel->id) + ".liv");
              }
            }
          }
          if (liv_p.empty()) {
            const auto base_dir = !app.save_path.empty() ? app.save_path.parent_path() : carview::default_user_dir();
            liv_p = (base_dir.empty() ? std::filesystem::path("liveries") : (base_dir / "liveries")) / (app.car + ".liv");
          }
          livery_edit_path = liv_p;
          if ((app.saved.ach.festival_venues & drive::AchievementSignals::kPaintShop) == 0u) {
            app.saved.ach.festival_venues |= drive::AchievementSignals::kPaintShop;
            save_due = true;
          }
          std::string msg;
          if (livery_editor.open(db_ptr, app.game_root_of(), cid, liv_p, msg)) {
            livery_editor.set_manufacturer_colors(host.showroom.colours());
            livery_editor.set_wheel_is_chrome(host.showroom.options().visual.wheel_is_chrome);
            livery_editor.set_wheel_is_stock(host.showroom.options().visual.wheel_is_stock);
            paint_open = true;
            notice = msg;
            notice_until = vehicle.time() + 3.0;
            app.audio_host.trigger_ui(audio::UiCue::kMenuOpen);
            return;
          }
          const auto& rows = host.showroom.colours();
          paint_order.resize(rows.size());
          for (size_t i = 0; i < rows.size(); ++i) paint_order[i] = i;
          std::stable_sort(paint_order.begin(), paint_order.end(),
                           [&](size_t a, size_t b) { return rows[a].sequence < rows[b].sequence; });
          paint_pick = 0;
          for (size_t i = 0; i < paint_order.size(); ++i)
            if (paint_order[i] == paint_before) paint_pick = i;
          paint_open = !paint_order.empty();
          if (!paint_open) notice = "this car has no colour rows", notice_until = vehicle.time() + 3;
}

void DriveSession::open_shop_or_autoshow(bool is_autoshow, bool auto_upgrade) {
          app.autoshow_buy_confirm = false;
          app.hub_orbit_dragging = false;
          app.hub_orbit_dragged = false;
          // Ensure career_garage exists AND career_garage.selected points to the actually
          // driven car (`app.car`) before opening the Upgrade Shop, so upgrades are NEVER
          // applied to a different garage entry behind the scenes while displaying `app.car`.
          if (!is_autoshow) {
            if (!app.pre_loaner_car.empty() || app.pr_stunt_loaner_active) {
              notice = "UPGRADE SHOP UNAVAILABLE IN LOANER / TEST DRIVE CAR";
              notice_until = vehicle.time() + 3.0;
              app.audio_host.trigger_ui(audio::UiCue::kCancel);
              return;
            }
            const std::string want_low = lower_ascii(app.car);
            auto car_id_matches = [&](int64_t cid) -> bool {
              if (auto it = app.baked_ids.find(cid); it != app.baked_ids.end() && lower_ascii(it->second) == want_low)
                return true;
              if (app.have_career_catalog) {
                if (const auto* sp = app.career_catalog.find_car(cid); sp && lower_ascii(sp->media_name) == want_low)
                  return true;
              }
              return false;
            };
            const garage::Car* cur_sel = app.have_garage ? app.career_garage.selected_car() : nullptr;
            if (!cur_sel || !car_id_matches(cur_sel->car_id)) {
              bool synced = false;
              if (app.have_garage) {
                for (const auto& gc : app.career_garage.cars) {
                  if (car_id_matches(gc.car_id)) {
                    app.career_garage.selected = gc.id;
                    synced = true;
                    break;
                  }
                }
              }
              if (!synced && app.have_career_catalog) {
                if (const auto* spec = app.career_catalog.find_car_by_media(app.car)) {
                  app.award_garage_car(spec->car_id, 0, true);
                  app.garage_picker();
                  synced = true;
                }
              }
              if (!synced && !want_low.empty()) {
                for (const auto& [cid, m] : app.baked_ids) {
                  if (lower_ascii(m) == want_low) {
                    app.award_garage_car(cid, 0, true);
                    app.garage_picker();
                    break;
                  }
                }
              }
            }
          } else if (!app.have_garage && app.have_career_catalog && app.pre_loaner_car.empty() &&
                     !app.pr_stunt_loaner_active) {
            if (const auto* spec = app.career_catalog.find_car_by_media(app.car))
              app.award_garage_car(spec->car_id, 0, true), app.garage_picker();
          }
          std::string why = "parts database unavailable";
          bool ready = false;
          if (app.have_garage && app.parts_db.valid()) {
            why = "loading parts database, try again in a second";
            if (app.parts_db.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
              why = "no parts database";
              if (const auto db = app.parts_db.get()) {
                const bool onboarding_handoff = app.campaign.flow().consume_starter_autoshow_onboarding();
                const bool first_starter_visit =
                    !autoshow.only_cars && app.colorado_world() && !app.imported &&
                    app.career_garage.cars.size() <= 1 && app.collected_wristband <= 0 &&
                    app.career.wristband_points <= 50;
                // The first-time career's first Autoshow lists only its two cars.
                const bool ftc_first = app.campaign.consume_ftc_autoshow_restriction();
                const bool tutorial_first = is_autoshow && (onboarding_handoff || first_starter_visit || ftc_first);
                const double price_mult = slice12.trainer.pacing.effective_price_multiplier();
                if (is_autoshow) {
                  make_none_affordable = false;
                  ready = autoshow.open(*db, app.all_baked, why, app.career.credits, tutorial_first,
                                        slice12.trainer.hidden_cars, price_mult, &app.career_garage);
                  if (ready && tutorial_first) {
                    bool any_affordable_tut = false;
                    if (autoshow.tutorial_mode()) {
                      for (const auto& c : autoshow.visible_cars()) {
                        if (c.dealer.base_cost <= app.career.credits) {
                          any_affordable_tut = true;
                          break;
                        }
                      }
                    }
                    // If the 2-car tutorial filter isn't baked or costs more than starting credits,
                    // present a curated "All Affordable" starter car carousel directly in kCarSelect
                    // instead of dumping the player cold onto the raw MANUFACTURERS list.
                    if (!autoshow.tutorial_mode() || !any_affordable_tut) {
                      if (autoshow.tutorial_mode()) {
                        ready = autoshow.open(*db, app.all_baked, why, app.career.credits, false,
                                              slice12.trainer.hidden_cars, price_mult, &app.career_garage);
                      }
                      if (ready && !autoshow.makes().empty()) {
                        autoshow.select_make(0, app.career.credits);  // "All Affordable" curated starter rides
                        autoshow.set_sort(AutoshowSort::kPrice);
                        autoshow.set_step(AutoshowStep::kCarSelect);
                        // Highlight the sportiest affordable starter car (preferring highest PI within credits
                        // rather than the slowest vintage economy car at index 0).
                        const auto& vis = autoshow.visible_cars();
                        size_t best_idx = 0;
                        double best_pi = -1.0;
                        for (size_t vi = 0; vi < vis.size(); ++vi) {
                          if (vis[vi].dealer.base_cost <= app.career.credits &&
                              vis[vi].dealer.performance_index > best_pi) {
                            best_pi = vis[vi].dealer.performance_index;
                            best_idx = vi;
                          }
                        }
                        if (!vis.empty()) autoshow.select_index(best_idx);
                      }
                    }
                  }
                } else {
                  ready = shop.open(*db, app.career_garage,
                                    app.career_garage.selected_car() ? app.career_garage.selected_car()->id : 0, why,
                                    &hub_phys_settings, &hub_pi_cfg, &app.class_bands, price_mult, discount(),
                                    auto_upgrade, app.metric_units);
                }
              }
            }
          }
          if (ready) {
            const uint32_t vbit = is_autoshow ? drive::AchievementSignals::kAutoshow
                                              : drive::AchievementSignals::kWorkshop;
            if ((app.saved.ach.festival_venues & vbit) == 0u) {
              app.saved.ach.festival_venues |= vbit;
              save_due = true;
            }
          }
          if (!ready) notice = why, notice_until = vehicle.time() + 3;
}

bool DriveSession::collect_next_wristband() {
          if (!app.have_career_catalog) return false;
          const int pending = app.career_catalog.pending_wristband(app.career.wristband_points, app.collected_wristband);
          if (pending < 0 || size_t(pending) >= app.career_catalog.wristbands.size()) return false;
          events_page.close();
          menu.open = false;
          outpost_hub_open = false;
          app.collected_wristband = pending;
          const auto& wb = app.career_catalog.wristbands[size_t(pending)];
          int newly_unlocked = 0;
          for (const auto& ev : app.career_catalog.events)
            if (ev.style == 1 && ev.level == pending) ++newly_unlocked;
          std::string cname = wb.colour_key;
          for (char& ch : cname) ch = char(std::toupper(static_cast<unsigned char>(ch)));
          ceremony = carview::CeremonyHud{};
          ceremony.active = true;
          ceremony.headline = "NEW WRISTBAND EARNED!";
          ceremony.band_name = cname + " WRISTBAND";
          ceremony.band_colour = cname;
          ceremony.subtitle = std::to_string(newly_unlocked) + " NEW FESTIVAL EVENTS UNLOCKED!";
          if (wb.reward_car_id > 0) {
            ceremony.bonus_car = app.award_garage_car(wb.reward_car_id, 0, false, /*is_prize=*/true);
            app.garage_picker();
          }
          const auto wb_action =
              app.campaign.on_wristband_collected(pending, ceremony.bonus_car, newly_unlocked, app.fmv_player, &app.audio_host);
          apply_campaign_action(wb_action);
          ceremony.active = false;  // presented through campaign director stage fly-in ceremony
          save_due = true;
          return true;
}

void DriveSession::open_events_browser(int hub_filter) {
          if (!app.have_career_catalog) {
            notice = "career catalog unavailable";
            notice_until = vehicle.time() + 3;
            return;
          }
          int64_t cid = 0;
          int clid = 2;
          current_car_info(cid, clid);
          events_page.set_wristband_tables(&app.wristbands);
          events_page.set_rally_catalog(app.rally_catalog.loaded ? &app.rally_catalog : nullptr);
          events_page.set_any_car_override(slice12.trainer.effective_any_car());
          events_page.open(app.career_catalog, app.career, app.collected_wristband, app.current_pop_rank(), cid, clid, app.class_bands,
                           hub_filter);
          if (events_page.is_open() && hub_filter == 0 &&
              (app.saved.ach.festival_venues & drive::AchievementSignals::kRaceCentral) == 0u) {
            app.saved.ach.festival_venues |= drive::AchievementSignals::kRaceCentral;
            save_due = true;
          }
}

bool DriveSession::try_enter_event(const race::CareerEvent& ev, const std::string& chosen_car_media) {
          // R3-CAM-13: Enforce progressive 3-hub tier unlocking for Street Races.
          if (ev.style == 2) {
            if (const race::StreetHub* hub = app.career_catalog.find_hub(ev.hub_id)) {
              if (!app.career_catalog.is_hub_unlocked(*hub, app.career, app.collected_wristband)) {
                const int req_prev = app.career_catalog.hub_unlock_requirement(hub->id);
                const int done_prev =
                    hub->id > 1 ? app.career_catalog.hub_events_completed(hub->id - 1, app.career) : 0;
                if (hub->id > 1 && done_prev < req_prev) {
                  notice = "STREET RACE HUB " + std::to_string(hub->id) + " LOCKED — COMPLETE " +
                           std::to_string(req_prev - done_prev) + " MORE HUB " + std::to_string(hub->id - 1) +
                           " STREET RACE(S)";
                } else {
                  notice = "STREET RACE HUB " + std::to_string(hub->id) + " LOCKED — NEEDS " +
                           carview::thousands(hub->unlock_points_req) + " WRISTBAND PTS";
                }
                notice_until = vehicle.time() + 4.5;
                app.audio_host.trigger_ui(audio::UiCue::kCancel);
                return false;
              }
            }
          }
          int64_t cid = 0;
          int clid = 2;
          current_car_info(cid, clid);
          const auto elig = app.career_catalog.check_eligibility(ev, cid, clid, app.class_name_list(),
                                                             slice12.trainer.effective_any_car());
          // A car chosen on car select (ShowRegisterEventCarScreen) races instead.
          if (!elig.eligible && chosen_car_media.empty()) {
            // Check if another car in the player's garage qualifies.
            std::string hint;
            if (app.have_garage) {
              for (const auto& gc : app.career_garage.cars) {
                const int gcls = app.class_bands.empty() ? gc.class_id : garage::class_of(gc.performance_index, app.class_bands);
                if (app.career_catalog.check_eligibility(ev, gc.car_id, gcls, app.class_name_list(),
                                                         slice12.trainer.effective_any_car()).eligible) {
                  if (auto it = app.baked_ids.find(gc.car_id); it != app.baked_ids.end()) {
                    hint = "  (TRY " + carview::car_name(it->second) + " IN GARAGE)";
                    break;
                  }
                }
              }
            }
            notice = elig.reason + hint;
            notice_until = vehicle.time() + 4.5;
            return false;
          }
          // RACE-18: the original charges no street-race buy-in.
          std::string event_loaner_media;
          app.event_car_name.clear();
          if (!chosen_car_media.empty()) {
            event_loaner_media = chosen_car_media;
            app.event_car_name = carview::car_name(chosen_car_media);
          }
          if (event_loaner_media.empty() && elig.uses_loaner && elig.loaner_car_id > 0) {
            if (auto it = app.baked_ids.find(elig.loaner_car_id); it != app.baked_ids.end()) {
              event_loaner_media = it->second;
            }
          }
          // Preserve the player's manually chosen difficulty tier (never silently revert Hard/Pro/Easy to Med).
          // Keep dynamic_ai_skill aligned inside the selected difficulty tier band.
          {
            const auto want_tier = app.race_options.difficulty == race::Difficulty::kHardPlus
                                       ? race::Difficulty::kPro
                                       : app.race_options.difficulty;
            if (race::difficulty_from_dynamic_skill(app.dynamic_ai_skill) != want_tier) {
              app.dynamic_ai_skill = DriveApp::dynamic_skill_for_difficulty(app.race_options.difficulty);
            }
          }
          // AI-55: Cancel any active Outpost PR Stunt cleanly when entering an event so
          // stale stunt timers, targets, or loaner cars never carry into races.
          if (app.pr_stunt_session.active() || app.pr_stunt_loaner_active) {
            app.pr_stunt_session.cancel();
            pr_stunt_has_prev = false;
            pr_stunt_photo_pressed = false;
            if (app.pr_stunt_loaner_active) {
              app.pr_stunt_loaner_active = false;
              if (!app.pre_loaner_car.empty() && event_loaner_media.empty()) {
                app.next_car = app.pre_loaner_car;
                if (app.pre_loaner_garage_id > 0) app.career_garage.selected = app.pre_loaner_garage_id;
                app.pre_loaner_car.clear();
                app.pre_loaner_garage_id = 0;
              }
            }
          }
          events_page.close();
          app.gps_nav.clear();
          race::set_campaign_text_resolver([](std::string_view ref) { return carview::game_text(std::string(ref)); });
          const auto enter_action = app.campaign.on_enter_event(ev, app.fmv_player, &app.audio_host);
          apply_campaign_action(enter_action);
          // Defer applying the loaner car until DriveApp::start_race() so Showcase intros never
          // mutate app.car out from under the currently loaded free-roam vehicle mesh.
          app.pending_event_loaner_car = event_loaner_media;
          if (app.campaign.is_blocking_gameplay() && !app.headless) {
            pending_event_launch = ev.horizon_id;
          } else if (running && app.next_event.empty()) {
            app.next_event = ev.horizon_id;
            running = false;
          }
          return true;
}

void DriveSession::start_new_career() {
          race::set_campaign_text_resolver([](std::string_view ref) { return carview::game_text(std::string(ref)); });
          app.career = race::CareerRecord{};
          // A new profile's credits (ForzaProfile.sch Credits; the original's
          // player bar shows 500 Cr on the workshop's locked map, Q280).
          app.career.credits = race::FirstTimeCareer::kNewProfileCredits;
          app.career.wristband_points = 0;
          // Retail FH1 starts pre-wristband (-1, matching FESTIVAL_SECOND Level = -1);
          // Yellow Wristband (0) and the starter Corrado VR6 are awarded upon Festival registration.
          app.collected_wristband = -1;
          app.notified_wristband = -2;
          host.free_roam.reset();
          app.progress = freeroam::Progress{};
          app.progress_loaded = false;
          app.outpost_progress = freeroam::OutpostProgress{};
          app.pr_stunt_session.cancel();
          app.pr_stunt_loaner_active = false;
          if (app.speed_tracker) {
            app.speed_tracker->load_records({}, {});
            app.speed_tracker->reset_session_clock();
          }
          app.road_discovery.reset();
          app.h2h_races = 0;
          app.h2h_wins = 0;
          promo_tracker.load({}, promo_tracker.total_cars());
          const bool keep_video_seen = app.saved.video_seen;
          const int keep_brightness = app.saved.brightness;
          const bool keep_has_subtitles = app.saved.has_subtitles;
          const bool keep_subtitles = app.saved.subtitles;
          app.saved = drive::DriveSave{};
          app.saved.video_seen = keep_video_seen;
          app.saved.brightness = keep_brightness;
          app.saved.has_subtitles = keep_has_subtitles;
          app.saved.subtitles = keep_subtitles;
          app.saved.career_started = true;
          app.saved.intro_completed = false;
          app.saved.owned_garage = false;
          app.saved.collected_wristband = -1;
          app.saved.difficulty = int(app.race_options.difficulty);
          app.have_saved = true;
          app.gps_nav.clear();
          app.active_rivals = {};
          app.street_hub_radio_unlocked.clear();
          app.street_hub_radio_check_at = -1e9;
          app.sponsor_banner_title.clear();
          app.sponsor_banner_detail.clear();
          app.sponsor_banner_at = -1e9;
          app.rally_session.retire();
          app.rally_hub.rivals_picker_open = false;
          app.rally_hub_open = false;
          app.rally_hub_selected = 0;
          app.rally_hub_track_layout = false;
          app.rally_hub_extras = false;
          app.rally_hub_extra_selected = 0;
          app.rally_hub_tutorial = 0;
          app.rally_hub_tutorial_t = 0.0;
          app.rally_hub_tutorial_vo_seen = false;
          app.rally_service_open = false;
          app.rally_service_return = false;
          app.rally_service_resume_after_reload = false;
          app.rally_service_repaired = false;
          app.rally_service_table = false;
          app.rally_results_open = false;
          app.rally_results_state = {};
          app.rally_world_switch = 0;
          app.rally_notice.clear();
          app.rally_first_autoshow_pending = false;
          app.rally_first_autoshow_open = false;
          app.rally_post_heats_vo_pending = false;
          app.active_loaner_car_id = 0;
          app.rally_stage_signals = {};
          app.has_colorado_return = false;
          app.audio_host.radio_reset_flow();
          app.audio_host.set_radio_rally_mode(false);
          if (app.have_skills_data) {
            app.skill_tracker = std::make_unique<freeroam::SkillTracker>(app.skills_data, 0.0, 0, 0);
            app.skill_tracker->reset_session_clock();
          }
          if (app.freeroam_challenges) app.freeroam_challenges->load({});  // a new career starts them afresh
          app.max_skills_car = 0;
          app.career_garage = garage::Garage{};
          app.have_garage = true;
          app.write_career_garage();
          app.have_garage = false;
          app.pick_ids.clear();
          // AI-60: Spawn Start New Career directly at the verified FirstTimeCareer Viper start
          // (matching Opening_Cutscene handoff instead of 3.5 km away) and force synchronous
          // world-streamer regather on hot-reload before frame 1 renders.
          constexpr double kDegToRad = 3.14159265358979323846 / 180.0;
          app.spawn[0] = race::FirstTimeCareer::kViperStart[0];
          app.spawn[1] = race::FirstTimeCareer::kViperStart[1];
          app.spawn[2] = race::FirstTimeCareer::kViperStart[2];
          app.spawn[3] = race::FirstTimeCareer::kViperHeading * kDegToRad;
          app.have_spawn = true;
          app.fast_travel = true;
          app.saved.has_spawn = false;
          app.show_title = false;
          app.title.reset();
          if (app.race) app.race->release_models();
          app.race.reset();
          race_models.disarm();
          app.race_event.clear();
          app.pre_loaner_car.clear();
          app.pre_loaner_garage_id = 0;
          app.pending_event_loaner_car.clear();
          app.story_intro.reset();
          app.pending_handoff = {};
          app.pending_barn_restorations.clear();
          app.barn_restorations_reconciled = false;
          app.pending_autoshow_open = false;
          std::string start_car;
          if (auto vit = app.baked_ids.find(race::CampaignFlow::kViperCarId); vit != app.baked_ids.end()) {
            start_car = vit->second;
          } else if (auto sit = app.baked_ids.find(race::kStarterCarId); sit != app.baked_ids.end()) {
            start_car = sit->second;
          } else if (!app.baked_cars.empty()) {
            start_car = app.baked_cars[0];
          } else {
            start_car = race::CampaignFlow::kViperMedia;
          }
          if (!app.colorado_world() && !app.colorado_world_dir.empty()) {
            app.car = start_car;
            app.next_car.clear();
            app.rally_world_switch = -1;
          } else {
            app.next_car = start_car;
          }
          skip_end_save = true;
          app.new_career_save_pending = true;
          app.campaign_new_career_pending = true;
          running = false;
}

bool DriveSession::map_marker_visible(const MapMarker& m) {
          return map_marker_matches_filter(m, map_filter);
}

void DriveSession::update_map_selection() {
          map_selected_marker = -1;
          map_hover_on = false;
          map_overlay = carview::MapOverlayHud{};
          if (!map_open) return;
          if (map_w > 64 && map_h > 64) {
            map_cam.set_viewport(map_w, map_h, &app.map_view);
            map_zoom = std::max(map_zoom, app.map_view.min_zoom(map_w, map_h));
            app.map_view.clamp_camera(map_w, map_h, map_zoom, map_cx, map_cz);
          }
          map_overlay.active = true;
          map_cursor_world();
          map_overlay.roads_discovered = app.road_discovery.ready() ? app.road_discovery.discovered_count() : 0;
          map_overlay.roads_total = app.road_discovery.ready() ? app.road_discovery.total_roads() : 216;
          map_overlay.zoom = map_zoom;
          map_overlay.treasure_map = app.reveal || app.treasure_map_setting || slice12.trainer.effective_reveal_collectibles();
          slice12.trainer.note_map_road({map_cx, 0.0, map_cz});
          // The lock-on radius: about 30 canvas px (map_popup_event_orig.png).
          const double snap_r = map_w > 64 && map_h > 64
                                    ? 30.0 * double(SceneScreen::frame(float(map_w), float(map_h)).s) *
                                          app.map_view.map_scale(map_w, map_h, map_zoom)
                                    : 280.0 / std::max(0.5, map_zoom);
          double best_d = snap_r;
          for (size_t i = 0; i < cached_map_markers.size(); ++i) {
            if (!map_marker_visible(cached_map_markers[i])) continue;
            const double d = std::hypot(cached_map_markers[i].x - map_px, cached_map_markers[i].z - map_pz);
            if (d < best_d) best_d = d, map_selected_marker = int(i);
          }
          const drive::Vec3 at = vehicle.position();
          const bool ft_anywhere = slice12.trainer.effective_fast_travel_anywhere();
          double target_x = map_px, target_z = map_pz;
          if (map_selected_marker >= 0 && size_t(map_selected_marker) < cached_map_markers.size()) {
            const auto& m = cached_map_markers[size_t(map_selected_marker)];
            target_x = m.x;
            target_z = m.z;
            map_overlay.title = m.title;
            map_overlay.subtitle = m.subtitle;
            map_overlay.distance_m = std::hypot(m.x - at.x, m.z - at.z);
          } else {
            bool matched_collectible = false;
            const bool show_barns = map_filter.shows(MapCategory::kBarnFind);
            const bool show_signs = map_filter.shows(MapCategory::kDiscountSign);
            if ((show_barns || show_signs) && app.progress_loaded) {
              double best_cd = snap_r;
              if (show_barns) {
                for (size_t bi = 0; bi < app.collectibles.barns.size(); ++bi) {
                  const auto& b = app.collectibles.barns[bi];
                  const int st = bi < app.progress.barns.size() ? app.progress.barns[bi].status : freeroam::kBarnNotSpawned;
                  const bool visible =
                      (freeroam::barn_discovered(st) || st == freeroam::kBarnRumour || map_overlay.treasure_map);
                  if (!visible) continue;
                  const double d = std::hypot(b.at.x - map_px, b.at.z - map_pz);
                  if (d < best_cd) {
                    best_cd = d;
                    matched_collectible = true;
                    target_x = b.at.x;
                    target_z = b.at.z;
                    map_overlay.title = freeroam::barn_discovered(st) ? "BARN FIND (FOUND)" : "BARN FIND";
                    map_overlay.subtitle = b.name;
                    map_overlay.distance_m = std::hypot(b.at.x - at.x, b.at.z - at.z);
                  }
                }
              }
              if (show_signs) {
                for (const auto& sign : app.collectibles.signs) {
                  const bool found = app.progress.signs_found.count(sign.id) > 0;
                  if (!found && !map_overlay.treasure_map) continue;
                  const double d = std::hypot(sign.at.x - map_px, sign.at.z - map_pz);
                  if (d < best_cd) {
                    best_cd = d;
                    matched_collectible = true;
                    target_x = sign.at.x;
                    target_z = sign.at.z;
                    map_overlay.title = found ? "DISCOUNT SIGN (SMASHED)" : "DISCOUNT SIGN";
                    map_overlay.subtitle = "UPGRADE DISCOUNT COLLECTIBLE";
                    map_overlay.distance_m = std::hypot(sign.at.x - at.x, sign.at.z - at.z);
                  }
                }
              }
            }
            if (!matched_collectible) {
              map_overlay.title = "COLORADO MAP";
              map_overlay.subtitle = "PAN TO ANY ROAD, EVENT OR FESTIVAL SITE";
              map_overlay.distance_m = std::hypot(map_px - at.x, map_pz - at.z);
            }
            map_hover_on = matched_collectible;
          }
          // The icon under the cursor plays its hover animation (map_anim_fill).
          if (map_selected_marker >= 0) map_hover_on = true;
          map_hover_x = target_x, map_hover_z = target_z;

          // Retail FH1 1:1 button bar prompts with ZERO duplication between A and X:
          // A / Enter / Left-Click: Set / Toggle GPS route (keeps map open!).
          // X / F: Fast Travel (on eligible Outpost/Festival/trainer target), Enter if in range,
          //        or Clear GPS / Center on Car cleanly.
          map_overlay.gps_active = app.gps_nav.active();
          const bool hovering_gps_dest =
              app.gps_nav.active() &&
              std::hypot(target_x - app.gps_nav.route().dest_x, target_z - app.gps_nav.route().dest_z) < 120.0;
          if (app.race != nullptr) {
            map_overlay.action_hint = "RACE ACTIVE";
          } else {
            map_overlay.action_hint = hovering_gps_dest ? "CLEAR GPS ROUTE" : "SET GPS ROUTE";
          }

          if (map_selected_marker >= 0 && size_t(map_selected_marker) < cached_map_markers.size()) {
            const auto& m = cached_map_markers[size_t(map_selected_marker)];
            const double player_dist = std::hypot(m.x - at.x, m.z - at.z);
            if (m.kind == MapMarker::kOutpost) {
              double disc_rad = 180.0;
              if (app.have_outposts) {
                if (const auto* op = app.outposts.find_outpost(m.id)) disc_rad = std::max(180.0, op->discovery_radius);
              }
              if (player_dist <= disc_rad) {
                map_overlay.gps_hint = "ENTER OUTPOST";
              } else if (m.discovered || ft_anywhere) {
                const int64_t ft_fee = ft_anywhere ? 0 : outpost_travel_fee(m.id);  // the map's fee
                map_overlay.gps_hint =
                    ft_fee > 0 ? ("FAST TRAVEL (" + carview::thousands(ft_fee) + " CR)") : "FAST TRAVEL (FREE)";
              } else {
                map_overlay.gps_hint = (app.gps_nav.active() && !hovering_gps_dest) ? "CLEAR GPS ROUTE" : "OUTPOST LOCKED";
              }
            } else if (m.kind == MapMarker::kFestivalSite) {
              map_overlay.gps_hint = player_dist <= 180.0 ? "ENTER SITE" : "FAST TRAVEL (FREE)";
            } else if (m.kind == MapMarker::kEvent && player_dist <= 180.0) {
              map_overlay.gps_hint = "ENTER EVENT";
            } else if (m.kind == MapMarker::kStreetHub && player_dist <= 180.0) {
              map_overlay.gps_hint = "ENTER HUB";
            } else if (m.kind == MapMarker::kPrStunt && player_dist <= 180.0) {
              map_overlay.gps_hint = "START PR STUNT";
            } else if (ft_anywhere) {
              map_overlay.gps_hint = "FAST TRAVEL HERE";
            } else if (app.gps_nav.active() && !hovering_gps_dest) {
              map_overlay.gps_hint = "CLEAR GPS ROUTE";
            } else {
              map_overlay.gps_hint = "CENTER ON CAR";
            }
          } else if (ft_anywhere) {
            map_overlay.gps_hint = "FAST TRAVEL HERE";
          } else if (app.gps_nav.active() && !hovering_gps_dest) {
            map_overlay.gps_hint = "CLEAR GPS ROUTE";
          } else {
            map_overlay.gps_hint = "CENTER ON CAR";
          }
}

void DriveSession::open_map() {
          if (!app.map_view.ready()) {
            notice = "no map (see the console)";
            notice_until = vehicle.time() + 3;
            return;
          }
          map_open = map_dirty = true;
          picking = false;
          if (hub_menu.open()) hub_menu.close();
          outpost_hub_open = false;
          int win_w = int(app.width), win_h = int(app.height);
#ifdef __EMSCRIPTEN__
          {
            uint32_t cw = 0, ch = 0;
            shift_wgpu_get_canvas_size(&cw, &ch);
            if (cw > 0 && ch > 0) {
              win_w = int(cw);
              win_h = int(ch);
            }
          }
#else
          if (app.window) SDL_GetWindowSizeInPixels(app.window, &win_w, &win_h);
#endif
          if (win_w > 64 && win_h > 64) {
            map_w = win_w;
            map_h = win_h;
            map_cam.set_viewport(win_w, win_h, &app.map_view);
          }
          const double base_zoom = std::max(2.0, map_cam.min_zoom());
          double target_zoom = std::max(3.0, base_zoom * 1.5);
          map_cx = vehicle.position().x;
          map_cz = vehicle.position().z;
          if (app.campaign.ftc_active() && app.campaign.ftc().map_locked()) {
            const FtcMapTarget mt = ftc_map_target();
            if (mt.have_pos) {
              const double d_m = std::hypot(mt.pos[0] - map_cx, mt.pos[2] - map_cz);
              if (d_m < 650.0) {
                // Festival locked maps (Horizon Heats, First Autoshow): zoom close onto
                // the festival/target area (~2.3x base zoom, Q275).
                target_zoom = std::max(4.6, base_zoom * 2.3);
                map_cx = 0.5 * (map_cx + mt.pos[0]);
                map_cz = 0.5 * (map_cz + mt.pos[2]);
              } else {
                // Showcase locked map: frame both player and target event closer in.
                target_zoom = std::max(3.2, base_zoom * 1.6);
                map_cx = 0.55 * map_cx + 0.45 * mt.pos[0];
                map_cz = 0.55 * map_cz + 0.45 * mt.pos[2];
              }
            }
          }
          // Start at base_zoom and animate smoothly in to target_zoom via map_cam.
          map_zoom = base_zoom;
          map_cam.reset(map_cx, map_cz, base_zoom);
          if (target_zoom > base_zoom * 1.01) map_cam.nudge_target_zoom(target_zoom / base_zoom);
          map_cx = map_cam.cx();
          map_cz = map_cam.cz();
          map_zoom = map_cam.zoom();
          for (int layer : {0, 1, 3}) host.renderer.set_overlay({}, 0, 0, 0, 0, layer);
          mm_size = 0;
          radio_popup_gpu = {};
          cached_map_markers = map_scene().markers;
          map_screen_open();
          update_map_selection();
          save_now("map");
}

void DriveSession::close_map() {
          map_open = false;
          map_heats_close_left = -1.0;
          // A rumour reveal's forced Barn Finds filter ends with the map.
          map_reveal_anim = nullptr;
          map_reveal_locked = false;
          if (map_reveal_restore_filter) map_filter = map_reveal_saved_filter, map_reveal_restore_filter = false;
          map_overlay.active = false;
          host.renderer.set_overlay({}, 0, 0, 0, 0, 2);
          minimap_at = -1;
}

void DriveSession::sync_pause_labels() {
          const int pending =
              app.have_career_catalog ? app.career_catalog.pending_wristband(app.career.wristband_points, app.collected_wristband) : -1;
          if (pending >= 0 && size_t(pending) < app.career_catalog.wristbands.size()) {
            std::string cn = app.career_catalog.wristbands[size_t(pending)].colour_key;
            for (char& ch : cn) ch = char(std::toupper(static_cast<unsigned char>(ch)));
            menu.events_label = "COLLECT " + cn + " WRISTBAND!";
          } else {
            menu.events_label = "EVENTS";
          }
          char db[64];
          std::snprintf(db, sizeof db, "< DIFFICULTY: %s (+%d%%) >", difficulty_name(app.race_options.difficulty),
                        race::difficulty_bonus_percent(int(app.race_options.difficulty)));
          menu.difficulty_label = db;
          menu.in_rally_world = !app.colorado_world();
          menu.can_restart_championship = app.rally_session.active() && !app.rally_session.is_heats();
          // The packages' rows (SPEC-V4-CONTENT: Rally is offer 1600, the
          // 1000 Club 2700), read once per drive.
          if (!pause_packs_read) {
            pause_packs_read = true;
            for (const auto& p : cars::list_packs(app.state_root)) {
              if (!p.owned()) continue;
              pause_has_rally = pause_has_rally || p.puboffer == 1600;
              pause_has_club = pause_has_club || p.puboffer == 2700;
            }
          }
          menu.has_rally = pause_has_rally;
          menu.has_club = pause_has_club;
}

void DriveSession::cycle_difficulty(int by) {
          const int d = ((int(app.race_options.difficulty) + by) % 5 + 5) % 5;
          app.race_options.difficulty = race::Difficulty(d);
          app.dynamic_ai_skill = DriveApp::dynamic_skill_for_difficulty(app.race_options.difficulty);
          if (app.race) app.race->set_difficulty(app.race_options.difficulty);
          app.audio_host.trigger_ui(audio::UiCue::kMove);
          sync_pause_labels();
          const auto sfile = settings_path();
          if (!sfile.empty()) {
            static constexpr const char* kDiffTokens[5] = {"easy", "med", "hard", "pro", "hard+"};
            std::vector<std::string> toks = read_settings(sfile, nullptr);
            toks.push_back("--difficulty");
            toks.push_back(kDiffTokens[d]);
            write_settings(sfile, toks, nullptr);
          }
}

std::vector<SponsorChallengeRow> DriveSession::sponsor_rows() {
          if (!app.have_skills_data) return {};
          if (!*app.car_names_loaded) carview::car_name("");  // loads the string tables
          return sponsor_challenge_rows(app.skills_data, app.skill_tracker ? &app.skill_tracker->sponsor_progress() : nullptr,
                                        app.current_pop_rank(),
                                        app.skill_tracker ? app.skill_tracker->fame_rewards_claimed() : 0);
}

bool DriveSession::pause_back() {
          if (netplay_text_input && app.window) SDL_StopTextInput(app.window);
          netplay_text_input = false;
          const bool stays = menu.back();
          app.audio_host.trigger_ui(stays ? audio::UiCue::kCancel : audio::UiCue::kUnPause);
          return stays;
}

void DriveSession::open_settings(int tab) {
          settings_page.load(read_settings(settings_path(), nullptr));
          LiveSettings snap = settings_page.live_settings();
          snap.difficulty = int(app.race_options.difficulty);
          snap.ai_mode = int(app.race_options.ai_mode);
          snap.rubberband = app.race_options.rubberband;
          snap.rubberband_tuning = app.race_options.rubberband_tuning;
          snap.damage_mode = int(car_damage.mode);
          snap.camera_mode = have_rig ? int(rig.mode()) : app.camera_mode;
          snap.sound = live_sound_enabled;
          snap.radio = live_radio_enabled;
          snap.satnav = app.audio_cfg.satnav_on;
          snap.treasure_map = app.treasure_map_setting;
          snap.motion_blur = live_motion_blur;
          snap.dof = live_dof;
          snap.skip_intro_movies = app.skip_intro_movies;
          snap.show_copyright_screen = app.show_copyright_screen;
          snap.timed_autosave = app.timed_autosave;
          snap.start_in_single_player = app.start_in_single_player;
          snap.skip_vo_with_a = app.skip_vo_with_a;
          snap.brightness = app.display_brightness;
          snap.subtitles = app.subtitles_enabled;
          snap.metric_units = app.metric_units;
          snap.hud_speedo_mode = live_hud_speedo_mode;
          snap.minimap_mode = live_minimap_mode;
          snap.hud = live_hud;
          if (!app.language.empty()) snap.language = app.language;
          snap.photo_through_walls = live_photo_through_walls;
          snap.photo_wider_limits = live_photo_wider_limits;
          snap.day_length_scale = app.tod_clock.speed_scale;
          snap.controls = live_controls;
          snap.controls.assists.driving_line = static_cast<int>(driving_line_mode);
          snap.touch_controls_mode = int(app.touch_controls.visibility());
          snap.touch_steer_mode = int(app.touch_controls.steer_mode());
          snap.touch_auto_accel = app.touch_controls.auto_accelerate();
          snap.touch_scale_pct = int(std::lround(app.touch_controls.scale() * 100.0f));
          snap.touch_opacity_pct = int(std::lround(app.touch_controls.opacity() * 100.0f));
          snap.touch_tilt_sens_pct = int(std::lround(app.touch_controls.tilt_sensitivity() * 100.0f));
          snap.touch_haptics = app.touch_controls.haptics();
          snap.wheel_shaping = slice12.wheel_shaping;
          snap.wheel_ffb = slice12.ffb_cfg;
          snap.dualsense = slice12.ds_cfg;
          snap.head_tracking = slice12.ht_cfg;
          snap.camera_editor = slice12.cam_editor_cfg;
          snap.immersive_camera = slice12.imm_cam_cfg;
          snap.telemetry_udp = slice12.tel_cfg;
          snap.trainer_cheats = slice12.trainer.config.cheats_enabled;
          snap.trainer_popularity_mult = slice12.trainer.config.popularity_multiplier;
          snap.trainer_saved_road = slice12.trainer.config.saved_map_road;
          snap.trainer_any_car_in_any_event = slice12.trainer.config.any_car_in_any_event;
          snap.trainer_reveal_collectibles = slice12.trainer.config.reveal_collectibles;
          snap.trainer_fast_travel_anywhere = slice12.trainer.config.fast_travel_anywhere;
          snap.trainer_game_speed = slice12.trainer.config.game_speed;
          snap.trainer_tod_hour = slice12.trainer.config.time_of_day_hour;
          snap.trainer_day_length_min = slice12.trainer.config.day_length_minutes;
          snap.festival_pacing = slice12.trainer.pacing;
          snap.hidden_cars = slice12.trainer.hidden_cars;
          if (!app.preset_name.empty()) snap.preset = app.preset_name;
          if (!app.shadows_flag.empty()) snap.shadows = app.shadows_flag;
          if (app.bloom_flag >= 0) snap.bloom_mode = app.bloom_flag;
          if (!app.graphics_backend.empty()) snap.graphics_backend = app.graphics_backend;
          snap.fullscreen = app.window ? ((SDL_GetWindowFlags(app.window) & SDL_WINDOW_FULLSCREEN) != 0) : app.fullscreen;
          snap.graphics = host.active_graphics;
          settings_page.sync_from_live(snap);
          settings_page.open();
          if (tab >= 0) settings_page.select_tab(tab);
          options_page = carview::OptionsPage::kNone;
}

void DriveSession::open_options_page(carview::OptionsPage p) {
          // The engine's page for the same rows when the scene is missing.
          using T = SettingsPage::Tab;
          open_settings(int(p == carview::OptionsPage::kAudio      ? T::kAudio
                            : p == carview::OptionsPage::kControls ? T::kControls
                            : p == carview::OptionsPage::kVideo    ? T::kDisplay
                                                                   : T::kGameplay));
          options_page = p;
          options_row = 0;
          // CANCEL puts these back.
          options_snapshot = settings_page.tokens();
          const auto& rows = carview::options_rows(p);
          if (!rows.empty() && *rows[0].id) settings_page.select_id(rows[0].id);
}

const carview::CarCameraPreset* DriveSession::hub_preset(std::string_view name) {
          if (name.empty()) return nullptr;
          if (!hub_cam_presets_read) {
            hub_cam_presets_read = true;
            std::ifstream in(app.game_root_of() / "media" / "UICarTargetCameraPresets.xml", std::ios::binary);
            if (in) {
              const std::string xml((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
              hub_cam_presets = carview::parse_car_camera_presets(xml);
            }
          }
          return carview::find_car_camera_preset(hub_cam_presets, name);
}

const cutscene::Cutscene* DriveSession::hub_sequence(std::string_view member, std::string_view name) {
  auto it = hub_cam_sequences.find(std::string(member));
  if (it == hub_cam_sequences.end()) {
    std::unique_ptr<cutscene::Library> lib;
    std::string why;
    if (auto zip = fh1::Archive::open(app.game_root_of() / "media" / "camera.zip", &why)) {
      auto r = zip->read(std::string(member));
      if (r.ok()) {
        lib = std::make_unique<cutscene::Library>();
        const std::string xml(reinterpret_cast<const char*>(r.data.data()), r.data.size());
        if (!cutscene::parse_camera_sequences(xml, *lib, &why)) lib.reset();
      } else {
        why = "no " + std::string(member);
      }
    }
    if (!lib) std::fprintf(stderr, "carview: camera.zip %s: %s (the engine's camera)\n", std::string(member).c_str(), why.c_str());
    it = hub_cam_sequences.emplace(std::string(member), std::move(lib)).first;
  }
  return it->second ? it->second->find(name) : nullptr;
}

bool DriveSession::page_backdrop() const {
  const bool option_page = options_page != carview::OptionsPage::kNone && settings_page.is_open();
  const bool stats_page = career_page.is_open() && career_page.active_tab() == carview::CareerTab::kStats;
  return option_page || stats_page || club_open;
}

void DriveSession::open_stats() {
          std::vector<cars::PackInfo> packs;
          const carview::CareerSummary cs = app.career_summary(packs);
          career_page.open(cs, std::move(packs));
          career_page.set_tab(carview::CareerTab::kStats);
          // The scene's page; the engine's when the scene is missing.
          stats_tab = carview::SceneScreen(carview::kStatsScene).ok() ? int(carview::StatsTab::kGeneral) : -1;
          carview::StatsData& d = stats_data;
          d = {};
          d.victories = cs.victories, d.podiums = cs.podiums, d.races = cs.races;
          d.total_winnings = cs.total_winnings, d.cars_in_garage = cs.garage_cars;
          for (const auto& h : app.saved.car_history) d.time_driven_s += h.time_driven;
          // The garage's worth as MY GARAGE prices it (the car and its parts).
          if (app.have_garage && !app.career_garage.cars.empty()) {
            const cars::PartsDb* gdb =
                (app.parts_db.valid() && app.parts_db.wait_for(std::chrono::seconds(0)) == std::future_status::ready)
                    ? app.parts_db.get().get()
                    : nullptr;
            carview::GarageBrowser all;
            all.refresh(app.career_garage, gdb, app.class_bands);
            for (const auto& e : all.visible()) d.garage_value += e.value_cr;
          }
          for (const auto& c : app.career_garage.cars) d.parts_value += c.parts_value;
          d.popularity_rank = app.current_pop_rank();
          d.max_skills_score =
              std::max<int64_t>(app.saved.max_skills_score, app.skill_tracker ? app.skill_tracker->max_skills_score() : 0);
          d.time_festival_s = app.saved.time_festival, d.time_street_s = app.saved.time_street;
          d.time_showcase_s = app.saved.time_exhibition;
          // GAME PROGRESS: the engine's reading (Q134), the share of free
          // roam's finds and activities done.
          int64_t done = cs.signs_found + cs.barns_found, total = cs.signs_total + cs.barns;
          if (app.road_discovery.ready())
            done += app.road_discovery.discovered_count(), total += app.road_discovery.total_roads();
          if (app.have_outposts) {
            done += app.outpost_progress.discovered_count(app.outposts) +
                    app.outpost_progress.completed_stunt_count(app.outposts);
            total += int64_t(app.outposts.outposts.size() + app.outposts.stunts.size());
          }
          if (app.speed_tracker) {
            done += int64_t(app.speed_tracker->traps_completed() + app.speed_tracker->zones_completed());
            total += int64_t(app.speed_data.traps.size() + app.speed_data.zones.size());
          }
          d.game_progress = total > 0 ? double(done) / double(total) : 0.0;
}

void DriveSession::fill_options(carview::OptionsHud& out) {
          namespace t = carview::options_text;
          out = {};
          out.page = options_page;
          out.title = carview::options_title(options_page);
          const auto& rows = carview::options_rows(options_page);
          for (const auto& r : rows) {
            std::string v;
            if (!*r.id) {
              v = carview::options_value_text("", "off");  // no engine row (Q135)
            } else if (std::string_view(r.id) == "radio" && settings_page.value(r.id) != "off") {
              // RADIO STATION: the station playing.
              drive::DriveSave now;
              app.audio_host.save_radio_state(now);
              v = now.radio_station.empty() ? carview::options_value_text(r.id, "on")
                                            : carview::options_station_text(now.radio_station);
            } else {
              v = carview::options_value_text(r.id, settings_page.value(r.id));
            }
            out.rows.push_back({carview::text_of(r.label), v});
          }
          out.selected = std::clamp(options_row, 0, std::max(0, int(rows.size()) - 1));
          if (!rows.empty()) {
            out.description = carview::text_of(rows[size_t(out.selected)].description);
            if (!out.description.empty()) out.description_title = carview::text_of(t::kDescription);
          }
          if (options_page == carview::OptionsPage::kDifficulty)
            out.bonus = "+" + std::to_string(settings_page.difficulty_credit_bonus_pct()) + "%";
          if (options_page == carview::OptionsPage::kControls) {
            const auto ls = settings_page.live_settings();
            out.pad = carview::controls_pad_labels(ls.controls.layout_id, ls.controls.switch_handbrake_clutch,
                                                   ls.controls.assists.shifting);
            // 23_options_controls_orig.png: X ADVANCED opens the engine's
            // CONTROLS page (deadzones, rebinds).
            out.prompts = {{"A", carview::text_of(t::kSave)},
                           {"B", carview::text_of(t::kBack)},
                           {"X", carview::text_of(t::kAdvanced)},
                           {"Y", carview::text_of(t::kResetDefault)}};
            return;
          }
          if (options_page == carview::OptionsPage::kVideo) {
            out.prompts = {{"A", carview::text_of(t::kSave)},
                           {"B", carview::text_of(t::kBack)},
                           {"X", carview::text_of(t::kAdvanced)},
                           {"Y", carview::text_of(t::kResetDefault)}};
            return;
          }
          out.prompts = {{"A", carview::text_of(t::kSave)},
                         {"B", carview::text_of(t::kBack)},
                         {"Y", carview::text_of(t::kResetDefault)}};
}

void DriveSession::enter_photo_mode() {
          const drive::Vec3 pat = vehicle.position();
          const drive::Vec3 pf = drive::rotate(vehicle.orientation(), {0, 0, 1});
          photo_mode.enter({pat.x, pat.y, pat.z}, std::atan2(pf.x, pf.z),
                           carview::PhotoLimits::from_settings(live_photo_through_walls, live_photo_wider_limits));
}

void DriveSession::open_hub_menu(carview::HubMenu m) {
          hub_menu.show(m);
          hub_menu_from_pause = false;
          if (m == carview::HubMenu::kPaintBooth) {
            if ((app.saved.ach.festival_venues & drive::AchievementSignals::kPaintShop) == 0u) {
              app.saved.ach.festival_venues |= drive::AchievementSignals::kPaintShop;
              save_due = true;
            }
          } else if (m == carview::HubMenu::kWorkshop) {
            if ((app.saved.ach.festival_venues & drive::AchievementSignals::kWorkshop) == 0u) {
              app.saved.ach.festival_venues |= drive::AchievementSignals::kWorkshop;
              save_due = true;
            }
          }
          app.audio_host.trigger_ui(audio::UiCue::kMenuOpen);
}

void DriveSession::hub_menu_choose(bool /*extra*/) {
          using A = carview::HubMenuAction;
          using T = SettingsPage::Tab;
          A act{};
          if (!hub_menu.action(act)) return;
          app.audio_host.trigger_ui(audio::UiCue::kAccept);
          // The rows that open another list stay in the stack (B returns).
          if (act == A::kOptions) return hub_menu.push(carview::HubMenu::kOptions);
          if (act == A::kUpgradeCar) return hub_menu.push(carview::HubMenu::kUpgradeChoice);
          // The rest open the engine's screen for the row; B there closes it
          // and the list it came from is still open underneath.
          auto later = [&](const char* what) {
            notice = std::string(what) + " \u2014 NOT AVAILABLE YET";
            notice_until = vehicle.time() + 3.0;
          };
          switch (act) {
            case A::kStats: open_stats(); break;
            case A::kAchievements:
              eval_achievements(false);
              achievements.open_screen();
              break;
            case A::kTeamCredits: later("TEAM CREDITS"); break;  // interim (SPEC_QUESTIONS Q134)
            case A::kControls: open_options_page(carview::OptionsPage::kControls); break;
            case A::kDifficulty: open_options_page(carview::OptionsPage::kDifficulty); break;
            case A::kHud: open_options_page(carview::OptionsPage::kHud); break;
            case A::kAudio: open_options_page(carview::OptionsPage::kAudio); break;
            case A::kVideo: open_options_page(carview::OptionsPage::kVideo); break;
            case A::kEngineSettings: open_settings(int(T::kPinyon)); break;
            case A::kPaintCar:
              open_paint();
              livery_editor.set_tab(carview::EditorTab::kPaint);
              break;
            // The vinyl rows open the layer stack (interim: SPEC_QUESTIONS
            // Q132; the original's group browsers are not ported). CLEAR
            // DESIGN opens it too: the layers are deleted there.
            case A::kAddDecals:
            case A::kCreateVinylGroup:
            case A::kMyVinylGroups:
            case A::kFm4VinylGroups:
            case A::kClearDesign:
              open_paint();
              livery_editor.set_tab(carview::EditorTab::kVinylLayers);
              break;
            case A::kChangeCar: open_garage_browser(false); break;
            case A::kBarnFinds: open_garage_browser(true); break;
            case A::kAutoUpgrade: open_shop_or_autoshow(false, true); break;
            case A::kCustomUpgrade: open_shop_or_autoshow(false, false); break;
            case A::kTakePhoto:
              hub_menu.close();
              enter_photo_mode();
              break;
            case A::kViewPhoto:
              enter_photo_mode();
              photo_mode.open_gallery(photos_dir);
              break;
            case A::kPhotoShare: later("PHOTO SHARE"); break;
            default: break;
          }
}

void DriveSession::choose() {
          const PauseMenu::Action act = menu.selected_action();
          // The screens the menu opens inside itself (B returns to the rows).
          // MESSAGE CENTER offline: the NO NETWORK ACCESS popup over the
          // rows (29_message_center_offline_orig.png); the engine is offline.
          if (act == PauseMenu::kMessageCentre) {
            if ((app.saved.ach.festival_venues & drive::AchievementSignals::kMarketplace) == 0u) {
              app.saved.ach.festival_venues |= drive::AchievementSignals::kMarketplace;
              save_due = true;
            }
            menu.open_screen(PauseMenu::Screen::kOffline);
            return;
          }
          // QUIT and QUIT RACE ask first (28_quit_prompt_orig.png;
          // PauseMenu IDS_QuitRace_Desc_SinglePlayer / _Career).
          if (act == PauseMenu::kQuitToTitle || (act == PauseMenu::kQuitRace && app.race)) {
            menu.open_confirm(act);
            return;
          }
          if (act == PauseMenu::kMultiplayer) {
            menu.open_screen(PauseMenu::Screen::kMultiplayer);
            return;
          }
          if (act == PauseMenu::kSponsorChallenges) {
            menu.open_screen(PauseMenu::Screen::kSponsorChallenges);
            return;
          }
          // Difficulty (an extra while racing) steps with left and right.
          if (act == PauseMenu::kDifficulty) {
            cycle_difficulty(+1);
            return;
          }
          const PauseMenu::Screen chosen_on = menu.screen;
          const int chosen_row = menu.selected;
          garage_pause_screen = chosen_on;
          garage_pause_selected = chosen_row;
          menu.open = false;
          menu.screen = PauseMenu::Screen::kList;
          if (act == PauseMenu::kMap) open_map();
          if (act == PauseMenu::kEvents) {
            open_events_browser(0);
            if (events_page.is_open()) hub_menu_from_pause = true;
          }
          if (act == PauseMenu::kGarage) {
            open_garage_browser(false);
            garage_from = GarageFrom::kPause;
            garage_pause_screen = chosen_on;
            garage_pause_selected = chosen_row;
          }
          if (act == PauseMenu::kUpgrades) {
            open_shop_or_autoshow(false);
            if (shop.is_open()) hub_menu_from_pause = true;
          }
          if (act == PauseMenu::kAutoshow) {
            open_shop_or_autoshow(true);
            if (autoshow.is_open()) hub_menu_from_pause = true;
          }
          if (act == PauseMenu::kPaint) {
            open_paint();
            if (paint_open) hub_menu_from_pause = true;
          }
          if (act == PauseMenu::kRally) {
            if (!app.rally_catalog_tried && !app.state_root.empty()) {
              app.rally_catalog_tried = true;
              const auto db_ptr = app.parts_db.valid() ? app.parts_db.get() : std::shared_ptr<cars::PartsDb>{};
              // The championship, stage and route names are string-table refs:
              // load the tables (base, v4, packages) before the catalog.
              if (!*app.car_names_loaded) carview::car_name("");
              std::string rerr;
              if (race::load_rally_catalog(app.state_root, db_ptr.get(), app.car_names->strings(), app.rally_catalog,
                                           &rerr)) {
                const auto cd_cache = app.save_path.empty() ? (std::filesystem::path("out") / "audio_cache")
                                                        : (app.save_path.parent_path() / "audio_cache");
                app.audio_host.init_codriver(app.rally_catalog.package_dir, cd_cache, app.language);
              } else {
                std::fprintf(stderr, "rally: catalog load failed: %s\n", rerr.c_str());
              }
            }
            if (!app.rally_catalog.loaded || app.rally_catalog.package_dir.empty()) {
              notice = "Horizon Rally expansion package not installed";
              notice_until = vehicle.time() + 4;
            } else if (app.colorado_world()) {
              // game_start_rally.xml: the yellow wristband's gate, else the
              // quit-to-Rally confirmation (rally_entry_press goes on).
              rally_entry = app.collected_wristband < 0 ? RallyEntryPopup::kGate : RallyEntryPopup::kConfirm;
              app.audio_host.trigger_ui(audio::UiCue::kMenuOpen);
            } else {
              app.rally_hub_open = true;
              app.rally_hub_selected = 0;
              app.rally_notice.clear();
            }
          }
          if (act == PauseMenu::kClub) {
            club_open_menu();
          }
          if (act == PauseMenu::kCarClub) {
            if ((app.saved.ach.festival_venues & drive::AchievementSignals::kCarClub) == 0u) {
              app.saved.ach.festival_venues |= drive::AchievementSignals::kCarClub;
              save_due = true;
            }
            if (app.saved.car_club_name.empty()) app.saved.car_club_name = "HORIZON DRIVERS";
            if (app.saved.car_club_tag.empty()) app.saved.car_club_tag = "HRZN";
            car_club_open = true;
            car_club_pick = 0;
            car_club_notice.clear();
            hub_menu_from_pause = true;
          }
          if (act == PauseMenu::kAchievements) {
            eval_achievements(false);
            achievements.open_screen();
            hub_menu_from_pause = true;
          }
          // PHOTO MODE opens TAKE PHOTO / VIEW PHOTO / PHOTO SHARE
          // (31_photo_mode_menu_orig.png).
          if (act == PauseMenu::kPhotoMode) open_hub_menu(carview::HubMenu::kPhotoSelect), hub_menu_from_pause = true;
          if (act == PauseMenu::kReplay) {
            open_replay_viewer(true);
            if (replay_viewer.active() || replay_viewer.browser_open()) hub_menu_from_pause = true;
          }
          // SETTINGS opens the original OPTIONS list (H_GENERIC): CONTROLS,
          // DIFFICULTY, HUD, AUDIO, VIDEO, ENGINE SETTINGS; each row opens its page.
          if (act == PauseMenu::kSettings) open_hub_menu(carview::HubMenu::kOptions), hub_menu_from_pause = true;
          // CHEATS opens the F10 Trainer overlay directly from the pause menu.
          if (act == PauseMenu::kCheats) {
            slice12.trainer_overlay.open();
            hub_menu_from_pause = true;
          }
          // MY PROFILE: OPTIONS / STATS / ACHIEVEMENTS / TEAM CREDITS
          // (21_my_profile_menu_orig.png); the engine's career board is an
          // EXTRAS row.
          if (act == PauseMenu::kCareer) open_hub_menu(carview::HubMenu::kProfile), hub_menu_from_pause = true;
          if (act == PauseMenu::kCareerPage) {
            std::vector<cars::PackInfo> packs;
            const carview::CareerSummary cs = app.career_summary(packs);
            career_page.open(cs, std::move(packs));
            hub_menu_from_pause = true;
          }
          if (act == PauseMenu::kReset) put_back();
          if (act == PauseMenu::kRestartRace && app.race) {
            app.race->drop_award();  // a restart forfeits a finished race's award (RACE-05)
            club_pending.event_restarted = true;
            club_step();
            results_page = 0;
            race_screens.stop();
            app.race_restart = true;  // RACE-27: the restart shows the menu only
            app.next_event = app.race_event;
            running = false;
          }
          run_pause_action(act);
}

void DriveSession::confirm_pause_popup() {
          const PauseMenu::Action act = menu.confirm_action;
          menu.open = false;
          menu.screen = PauseMenu::Screen::kList;
          run_pause_action(act);
}

void DriveSession::run_pause_action(PauseMenu::Action act) {
          if (act == PauseMenu::kRestartChampionship && app.race && app.rally_session.active() &&
              !app.rally_session.is_heats()) {
            app.race->drop_award();
            club_pending.event_restarted = true;
            club_step();
            results_page = 0;
            race_screens.stop();
            car_damage.reset();
            host.showroom.set_damage_state(car_damage);
            host.showroom.clear_detached_part_transforms();
            const int64_t ch_id = app.rally_session.event_id();
            if (app.rally_session.start_championship(app.rally_catalog, ch_id, int(app.race_options.difficulty),
                                                     app.race_options.seed)) {
              app.rally_service_open = false;
              app.rally_service_table = false;
              app.rally_service_return = false;
              app.rally_results_open = false;
              app.rally_notice.clear();
              if (const auto* stg = app.rally_session.current_stage()) {
                app.race_options.stage_title = stg->name;
                app.race_restart = true;
                app.next_event = "stage:" + std::to_string(stg->route_id);
                running = false;
              }
            }
          }
          if (act == PauseMenu::kQuitRace && app.race) {
            app.race->drop_award();
            results_page = 0;
            // A quit Rally stage ends the event and goes back to the Rally
            // world (game_rally_race_flow: CIsRaceQuit, then free roam); with
            // no service menu, this is the retirement.
            if (app.race->is_stage() && app.rally_session.active()) {
              app.rally_session.retire();
              app.active_loaner_car_id = 0;
              app.rally_service_open = false;
              app.rally_hub_open = true;
            }
            if (app.active_rivals.return_to_rally_hub) {
              app.active_rivals.return_to_rally_hub = false;
              app.active_loaner_car_id = 0;
              app.rally_hub_open = true;
            }
            begin_race_quit();
          }
          if (act == PauseMenu::kQuitToTitle) {
            // AI-27 & AI-73: Cleanly tear down active PR stunts (restoring pre-loaner car),
            // active races/Rally sessions, cutscenes, barn/race/crowd audio, traffic suppression,
            // and title FMV state so returning to title never leaks audio/VFX or skips PressStart.wmv.
            app.pending_event_loaner_car.clear();
            app.active_loaner_car_id = 0;
            app.rally_post_heats_vo_pending = false;
            app.rally_hub.rivals_picker_open = false;
            if (app.pr_stunt_session.active() || app.pr_stunt_loaner_active) {
              app.pr_stunt_session.cancel();
              pr_stunt_has_prev = false;
              pr_stunt_photo_pressed = false;
              app.pr_stunt_loaner_active = false;
            }
            // Save while app.pre_loaner_car is still populated so save_now("title") records the
            // player's real car instead of a loaner/test-drive car, then restore pre-loaner state.
            save_now("title");
            if (!app.pre_loaner_car.empty()) {
              if (lower_ascii(app.pre_loaner_car) != lower_ascii(app.car)) app.next_car = app.pre_loaner_car;
              if (app.pre_loaner_garage_id > 0) app.career_garage.selected = app.pre_loaner_garage_id;
              app.pre_loaner_car.clear();
              app.pre_loaner_garage_id = 0;
            }
            if (app.race) {
              app.race->drop_award();
              app.race->release_models();
              app.race.reset();
              race_models.disarm();
              app.race_event.clear();
              app.leave_race = false;
              app.race_restart = false;
            }
            if (app.rally_session.active()) app.rally_session.retire();
            app.rally_service_open = false;
            app.rally_hub_open = false;
            grid_menu_open = false;
            race_quitting = false;
            results_page = 0;
            results_table = false;
            race_screens.stop();
            entry_screens.stop();
            h2h_screens.stop();
            app.campaign.cutscenes().stop();
            race_cuts.stop();
            race_celebration.reset();
            if (app.speed_tracker) app.speed_tracker->cancel_active();
            if (festival_mgr) festival_mgr->cancel_head_to_head();
            if (host.free_roam) host.free_roam->set_barn_cutscene_reveal(-1);
            if (barn_traffic_suppressed) {
              barn_traffic_suppressed = false;
              if (traffic) traffic->set_civilian(true);
            }
            app.gps_nav.clear();
            app.fmv_player.close();
            app.audio_host.set_fmv_audio(nullptr, nullptr);
            app.audio_host.set_barnfind_active(false);
            app.audio_host.set_car_audio_muted(false);
            app.audio_host.set_race_encounter_active(false);
            app.audio_host.set_pre_event(false);
            app.audio_host.set_speed_zone_active(false);
            app.audio_host.set_crowd_excitement(0.0f);
            app.audio_host.set_pre_race_ambience(0.0f);
            app.audio_host.clear_codriver();
            app.audio_host.skip_vo();
            app.audio_host.radio_reset_flow();
            app.title_video.close();
            app.title_video_tried = false;
            app.show_title = true;
            app.title.show_menu();
            if (!app.colorado_world() && !app.colorado_world_dir.empty()) {
              app.rally_world_switch = -1;
              running = false;
            }
            if (!app.next_car.empty()) running = false;
          }
          if (act == PauseMenu::kQuit) running = false;
}

void DriveSession::race_restart() {
          if (results_table) return;
          // Y restarts from the finish banner only.
          if (race_screens.active() && race_screens.screen() != race_flow::Screen::kFinishBanner) return;
          race_screens.stop();
          app.race_restart = true;
          car_damage.reset();
          host.showroom.set_damage_state(car_damage);
          host.showroom.clear_detached_part_transforms();
          if (app.race) app.race->drop_award();  // finishing then restarting pays nothing (RACE-05)
          // AI-57: Notify the 1000 Club tracker that the event is restarting so restart-sensitive
          // medal accumulators reset cleanly.
          club_pending.event_restarted = true;
          club_step();
          results_page = 0;
          app.next_event = app.race_event;
          running = false;
}

void DriveSession::open_menu() {
          sync_pause_labels();
          menu.show(app.race != nullptr);
          app.audio_host.trigger_ui(audio::UiCue::kPause);
          picking = false;
          save_now("pause");
}

bool DriveSession::activate_world_trigger() {
          if (app.race) return false;
          // The first-time career's events (the heats final, the showcase):
          // X in their sign-up sphere signs up (SIGN ME UP!).
          // Its ticket shows with PLEASE WAIT, and the race launches under
          // it (feed_first_time_career).
          if (const int64_t fe = app.campaign.ftc_sign_up_event(); fe > 0) {
            if (ftc_ticket_at < 0.0) {
              ftc_ticket_hud = EventSummaryHud{};
              for (const auto& ev : app.career_catalog.events)
                if (ev.event_id == fe) ftc_ticket_hud = event_ticket(ev, nullptr);
              ftc_ticket_hud.please_wait = true;
              ftc_ticket_at = vehicle.time();
              ftc_ticket_signed = false;
              app.audio_host.trigger_ui(audio::UiCue::kAccept);
            }
            return true;
          }
          // During the first-time career (or while a loading screen / career map
          // handoff is pending), festival sites, street hubs and H2H encounters
          // stay suppressed so Confirm never opens Dak's Workshop over the map.
          if (app.campaign.ftc_active() || loading_screen.active() || ftc_open_map_pending) return false;
          // ColoradoDirt free roam: drive into Rally Championship world trigger markers
          // (MS_RALLY_01..07 parsed from rally_event_activations.xml).
          if (!app.colorado_world() && app.rally_catalog.loaded) {
            const drive::Vec3 at = vehicle.position();
            int best_idx = -1;
            double best_dist = 65.0;
            for (size_t i = 0; i < app.rally_catalog.championships.size(); ++i) {
              const auto& ch = app.rally_catalog.championships[i];
              if (std::fabs(ch.trigger_x) < 1e-3 && std::fabs(ch.trigger_z) < 1e-3) continue;
              const double d = std::hypot(ch.trigger_x - at.x, ch.trigger_z - at.z);
              if (d <= best_dist) {
                best_dist = d;
                best_idx = int(i);
              }
            }
            if (best_idx >= 0) {
              // The hub focuses that championship's ticket (an engine extra:
              // the original has no ColoradoDirt free roam).
              app.rally_hub_open = true;
              app.rally_hub_selected = carview::rally_hub_ticket_index(
                  app.rally_catalog, app.saved, app.rally_catalog.championships[size_t(best_idx)].event_id);
              app.rally_notice = app.rally_catalog.championships[size_t(best_idx)].name;
              app.audio_host.trigger_ui(audio::UiCue::kAccept);
              return true;
            }
          }
          if (!active_trigger.in_range) {
            if (festival_mgr && festival_mgr->hud(vehicle.time()).prompt_visible) {
              const drive::Vec3 fp = vehicle.position();
              const drive::Vec3 ff = drive::rotate(vehicle.orientation(), {0, 0, 1});
              if (festival_mgr->start_head_to_head({fp.x, fp.y, fp.z}, std::atan2(ff.x, ff.z), vehicle.time())) {
                club_pending.encounter_started = true;
                notice = "HEAD-TO-HEAD RACE STARTED!";
                notice_until = vehicle.time() + 2.5;
                minimap_at = -1;
                return true;
              }
            }
            return false;
          }
          if (active_trigger.kind == carview::WorldTrigger::kFestivalSite && active_trigger.site) {
            switch (active_trigger.site->kind) {
              case race::FestivalSite::kRaceCentral:
                if (!collect_next_wristband()) open_events_browser(0);
                return true;
              case race::FestivalSite::kAutoshow: open_shop_or_autoshow(true); return true;
              // The workshop and the paint shop open their H_GENERIC lists.
              case race::FestivalSite::kWorkshop: open_hub_menu(carview::HubMenu::kWorkshop); return true;
              case race::FestivalSite::kPaintShop: open_hub_menu(carview::HubMenu::kPaintBooth); return true;
            }
          } else if (active_trigger.kind == carview::WorldTrigger::kStreetHub && active_trigger.hub) {
            if (!app.career_catalog.is_hub_unlocked(*active_trigger.hub, app.career, app.collected_wristband)) {
              const int hid = active_trigger.hub->id;
              const int req_prev = app.career_catalog.hub_unlock_requirement(hid);
              const int done_prev =
                  hid > 1 ? app.career_catalog.hub_events_completed(hid - 1, app.career) : 0;
              if (hid > 1 && done_prev < req_prev) {
                notice = "STREET RACE HUB " + std::to_string(hid) + " LOCKED — COMPLETE " +
                         std::to_string(req_prev - done_prev) + " MORE HUB " + std::to_string(hid - 1) +
                         " STREET RACE(S)";
              } else {
                notice = "STREET RACE HUB " + std::to_string(hid) + " LOCKED — NEEDS " +
                         carview::thousands(active_trigger.hub->unlock_points_req) + " WRISTBAND PTS";
              }
              notice_until = vehicle.time() + 4.5;
              app.audio_host.trigger_ui(audio::UiCue::kCancel);
              return true;
            }
            open_events_browser(active_trigger.hub->id);
            return true;
          } else if (active_trigger.kind == carview::WorldTrigger::kEvent && active_trigger.event) {
            open_event_summary(*active_trigger.event);
            return true;
          } else if (active_trigger.kind == carview::WorldTrigger::kOutpost && active_trigger.outpost) {
            open_outpost_hub(active_trigger.outpost->id);
            return true;
          }
          return false;
}

}  // namespace carview
