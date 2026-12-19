#include "drive_session.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

#include "display_hdr_win.h"
#include "fh1data/cjk_font.h"
#include "overlay_input.h"
#include "settings.h"

namespace carview {
namespace {

bool hit_test_osk_key_overlay(uint32_t fb_w, uint32_t fb_h, float ux, float uy, bool symbols_mode,
                              int& out_row, int& out_col) {
  const float sw = float(fb_w), sh = float(fb_h);
  if (sw < 64.0f || sh < 64.0f) return false;
  const float s = sh / 720.0f;
  const float pw = 760.0f * s, ph = 428.0f * s;
  const float px0 = 0.5f * (sw - pw), py0 = 0.5f * (sh - ph) - 10.0f * s;
  const float cx = px0 + 0.5f * pw, cy = py0 + 0.5f * ph;
  const float ang = -carview::ui4::kTiltRad;
  const float cs = std::cos(ang), sn = std::sin(ang);
  const float dx = ux - cx, dy = uy - cy;
  const float lx = cx + cs * dx - sn * dy;
  const float ly = cy + sn * dx + cs * dy;

  const float gx0 = px0 + 24.0f * s, gw = pw - 48.0f * s;
  const float gy0 = py0 + 114.0f * s;
  const float gap = 6.0f * s;
  const float key_h = 46.0f * s;
  static constexpr int kSymCols[4] = {10, 10, 10, 5};
  static constexpr int kAlphaCols[5] = {10, 10, 10, 10, 5};
  const int* col_counts = symbols_mode ? kSymCols : kAlphaCols;
  const int num_rows = symbols_mode ? 4 : 5;
  for (int r = 0; r < num_rows; ++r) {
    const float ky0 = gy0 + float(r) * (key_h + gap);
    if (ly < ky0 || ly > ky0 + key_h) continue;
    const int ncols = col_counts[r];
    const float kw = (gw - gap * float(ncols - 1)) / float(ncols);
    for (int c = 0; c < ncols; ++c) {
      const float kx0 = gx0 + float(c) * (kw + gap);
      if (lx >= kx0 && lx <= kx0 + kw) {
        out_row = r;
        out_col = c;
        return true;
      }
    }
  }
  return false;
}

}  // namespace

void DriveSession::persist_slice12_settings() {
              const auto sfile = settings_path();
              if (sfile.empty()) return;
              std::vector<std::string> toks = read_settings(sfile, nullptr);
              auto fmt_num = [](double v) {
                char b[32];
                std::snprintf(b, sizeof b, "%.2f", v);
                return std::string(b);
              };
              const auto& ce = slice12.cam_editor_cfg;
              toks.push_back("--chase-height");
              toks.push_back(fmt_num(ce.chase_height_m));
              toks.push_back("--chase-distance");
              toks.push_back(fmt_num(ce.chase_distance_m));
              toks.push_back("--chase-fov");
              toks.push_back(fmt_num(ce.chase_fov_scale));
              toks.push_back("--chase-stiffness");
              toks.push_back(fmt_num(ce.chase_stiffness));
              toks.push_back("--driving-view");
              toks.push_back(ce.driving_view == drive::DrivingView::kWheel
                                 ? "wheel"
                                 : (ce.driving_view == drive::DrivingView::kReplay ? "replay" : "normal"));
              const auto& im = slice12.imm_cam_cfg;
              toks.push_back("--immersive-gforce");
              toks.push_back(fmt_num(im.gforce));
              toks.push_back("--immersive-lean");
              toks.push_back(fmt_num(im.lean));
              toks.push_back("--immersive-shake");
              toks.push_back(fmt_num(im.shake));
              toks.push_back("--immersive-head");
              toks.push_back(fmt_num(im.head));
              const auto& ht = slice12.ht_cfg;
              toks.push_back(ht.enabled ? "--head-tracking" : "--no-head-tracking");
              toks.push_back("--head-tracking-port");
              toks.push_back(std::to_string(ht.port));
              toks.push_back("--head-tracking-invert");
              toks.push_back(std::string(ht.invert[0] ? "1" : "0") + (ht.invert[1] ? "1" : "0") +
                             (ht.invert[2] ? "1" : "0"));
              if (slice12.trainer.config.saved_map_road.has_value()) {
                toks.push_back("--trainer-saved-road");
                toks.push_back(drive::format_road_point(*slice12.trainer.config.saved_map_road));
              }
              toks.push_back("--trainer-popularity-mult");
              toks.push_back(fmt_num(slice12.trainer.config.popularity_multiplier));
              toks.push_back(slice12.trainer.config.any_car_in_any_event ? "--trainer-any-car" : "--no-trainer-any-car");
              toks.push_back(slice12.trainer.config.reveal_collectibles ? "--trainer-reveal-collectibles"
                                                                        : "--no-trainer-reveal-collectibles");
              toks.push_back(slice12.trainer.config.fast_travel_anywhere ? "--trainer-fast-travel"
                                                                         : "--no-trainer-fast-travel");
              toks.push_back("--trainer-game-speed");
              toks.push_back(fmt_num(slice12.trainer.config.game_speed));
              toks.push_back("--trainer-tod-hour");
              toks.push_back(fmt_num(slice12.trainer.config.time_of_day_hour));
              toks.push_back("--trainer-day-length");
              toks.push_back(fmt_num(slice12.trainer.config.day_length_minutes));
              toks.push_back(slice12.trainer.pacing.enabled ? "--festival-pacing" : "--no-festival-pacing");
              toks.push_back("--pacing-prices");
              toks.push_back(fmt_num(slice12.trainer.pacing.price_multiplier));
              toks.push_back("--pacing-rewards");
              toks.push_back(fmt_num(slice12.trainer.pacing.reward_multiplier));
              toks.push_back(slice12.trainer.hidden_cars ? "--hidden-cars" : "--no-hidden-cars");
              write_settings(sfile, toks, nullptr);
}

bool DriveSession::handle_dev_overlays_event(const SDL_Event& e) {
            if (slice12.trainer_overlay.is_open()) {
              bool handled = false;
              auto trainer_step = [&](int by) {
                const bool prev_ft = slice12.trainer.config.fast_travel_anywhere;
                slice12.trainer_overlay.step(by, slice12.trainer);
                app.trainer_any_car_in_any_event = slice12.trainer.config.any_car_in_any_event;
                if (slice12.trainer.config.fast_travel_anywhere != prev_ft) save_due = true;
                persist_slice12_settings();
                app.audio_host.trigger_ui(audio::UiCue::kMove);
                handled = true;
              };
              auto trainer_activate = [&]() {
                const bool prev_ft = slice12.trainer.config.fast_travel_anywhere;
                const auto res = slice12.trainer_overlay.activate(
                    slice12.trainer, app.career.credits, app.career.wristband_points, app.collected_wristband,
                    double(SDL_GetTicksNS()) * 1e-9, bool(app.race));
                app.trainer_any_car_in_any_event = slice12.trainer.config.any_car_in_any_event;
                if (res.credits_changed || res.wristband_changed ||
                    slice12.trainer.config.fast_travel_anywhere != prev_ft) {
                  save_due = true;
                }
                persist_slice12_settings();
                if (!res.message.empty()) notice = res.message, notice_until = vehicle.time() + 3.0;
                if (res.close_overlay) slice12.trainer_overlay.close();
                app.audio_host.trigger_ui(audio::UiCue::kAccept);
                handled = true;
              };
              const carview::Nav nv = carview::nav_from_sdl(e);
              const bool close_k = (e.type == SDL_EVENT_KEY_DOWN && !e.key.repeat && e.key.key == SDLK_F10);
              const bool tab_l = (e.type == SDL_EVENT_KEY_DOWN && e.key.key == SDLK_Q) ||
                                 (e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN &&
                                  e.gbutton.button == SDL_GAMEPAD_BUTTON_LEFT_SHOULDER);
              const bool tab_r = (e.type == SDL_EVENT_KEY_DOWN && (e.key.key == SDLK_E || e.key.key == SDLK_TAB)) ||
                                 (e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN &&
                                  e.gbutton.button == SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER);
              if (close_k || nv == carview::Nav::kBack) {
                slice12.trainer_overlay.close();
                app.audio_host.trigger_ui(audio::UiCue::kCancel);
                handled = true;
              } else if (tab_l) {
                slice12.trainer_overlay.switch_tab(-1);
                app.audio_host.trigger_ui(audio::UiCue::kMove);
                handled = true;
              } else if (tab_r) {
                slice12.trainer_overlay.switch_tab(1);
                app.audio_host.trigger_ui(audio::UiCue::kMove);
                handled = true;
              } else if (nv == carview::Nav::kUp) {
                slice12.trainer_overlay.move(-1);
                app.audio_host.trigger_ui(audio::UiCue::kMove);
                handled = true;
              } else if (nv == carview::Nav::kDown) {
                slice12.trainer_overlay.move(1);
                app.audio_host.trigger_ui(audio::UiCue::kMove);
                handled = true;
              } else if (nv == carview::Nav::kLeft || nv == carview::Nav::kRight) {
                trainer_step(nv == carview::Nav::kLeft ? -1 : 1);
              } else if (nv == carview::Nav::kAccept) {
                trainer_activate();
              }
#ifdef __ANDROID__
              // Touch arrives here as synthesized mouse events (drive_input_loop).
              // The blade UI already registers tab/row/step hit zones; wire them up.
              if (!handled && e.type == SDL_EVENT_MOUSE_MOTION) {
                carview::ui::HitZone hz{};
                if (ui_mouse_hit(e.motion.x, e.motion.y, hz) && hz.index >= 0 &&
                    (hz.group == carview::ui::kHitRow || hz.group == carview::ui::kHitStepLeft ||
                     hz.group == carview::ui::kHitStepRight) &&
                    slice12.trainer_overlay.selected_row() != hz.index) {
                  slice12.trainer_overlay.select_row(hz.index);
                  app.audio_host.trigger_ui(audio::UiCue::kMove);
                  handled = true;
                }
              } else if (!handled && e.type == SDL_EVENT_MOUSE_WHEEL) {
                slice12.trainer_overlay.move(e.wheel.y > 0 ? -1 : 1);
                app.audio_host.trigger_ui(audio::UiCue::kMove);
                handled = true;
              } else if (!handled && e.type == SDL_EVENT_MOUSE_BUTTON_DOWN) {
                if (e.button.button == SDL_BUTTON_RIGHT) {
                  slice12.trainer_overlay.close();
                  app.audio_host.trigger_ui(audio::UiCue::kCancel);
                  handled = true;
                } else if (e.button.button == SDL_BUTTON_LEFT) {
                  carview::ui::HitZone hz{};
                  if (ui_mouse_hit(e.button.x, e.button.y, hz)) {
                    if (hz.group == carview::ui::kHitCancel) {
                      slice12.trainer_overlay.close();
                      app.audio_host.trigger_ui(audio::UiCue::kCancel);
                      handled = true;
                    } else if (hz.group == carview::ui::kHitTab && hz.index >= 0 &&
                               hz.index < int(carview::TrainerOverlay::Tab::kCount)) {
                      slice12.trainer_overlay.set_tab(carview::TrainerOverlay::Tab(hz.index));
                      app.audio_host.trigger_ui(audio::UiCue::kMove);
                      handled = true;
                    } else if ((hz.group == carview::ui::kHitStepLeft ||
                                hz.group == carview::ui::kHitStepRight) && hz.index >= 0) {
                      slice12.trainer_overlay.select_row(hz.index);
                      trainer_step(hz.group == carview::ui::kHitStepLeft ? -1 : 1);
                    } else if (hz.group == carview::ui::kHitRow && hz.index >= 0) {
                      const bool was_selected = slice12.trainer_overlay.selected_row() == hz.index;
                      slice12.trainer_overlay.select_row(hz.index);
                      const auto rows = slice12.trainer_overlay.rows(slice12.trainer);
                      const bool is_action =
                          hz.index < int(rows.size()) && rows[size_t(hz.index)].is_action;
                      // Action rows apply on first tap; value rows select first,
                      // then a second tap applies/steps (tap < value > to change).
                      if (was_selected || is_action) trainer_activate();
                      else {
                        app.audio_host.trigger_ui(audio::UiCue::kMove);
                        handled = true;
                      }
                    }
                  }
                }
              }
#endif
              if (handled) {
                // Keep FFB trace / telemetry probe synced live when toggled in Trainer Debug tab.
                const auto log_dir = settings_path().parent_path();
                if (slice12.trainer.config.debug_ffb_trace && !slice12.ffb_trace.is_recording())
                  slice12.ffb_trace.start(log_dir);
                else if (!slice12.trainer.config.debug_ffb_trace && slice12.ffb_trace.is_recording())
                  slice12.ffb_trace.stop();
                if (slice12.trainer.config.debug_telemetry_probe && !slice12.tel_probe.is_recording())
                  slice12.tel_probe.start(log_dir / "telemetry-probe.csv");
                else if (!slice12.trainer.config.debug_telemetry_probe && slice12.tel_probe.is_recording())
                  slice12.tel_probe.stop();
              }
              if (e.type != SDL_EVENT_GAMEPAD_ADDED && e.type != SDL_EVENT_GAMEPAD_REMOVED &&
                  e.type != SDL_EVENT_JOYSTICK_ADDED && e.type != SDL_EVENT_JOYSTICK_REMOVED)
                return true;
            }
            if (slice12.cam_editor_overlay.is_open()) {
              bool changed = false;
              const carview::Nav nv = carview::nav_from_sdl(e);
              const bool close_k = (e.type == SDL_EVENT_KEY_DOWN && !e.key.repeat && e.key.key == SDLK_F6);
              const bool tab_l = (e.type == SDL_EVENT_KEY_DOWN && e.key.key == SDLK_Q) ||
                                 (e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN &&
                                  e.gbutton.button == SDL_GAMEPAD_BUTTON_LEFT_SHOULDER);
              const bool tab_r = (e.type == SDL_EVENT_KEY_DOWN && (e.key.key == SDLK_E || e.key.key == SDLK_TAB)) ||
                                 (e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN &&
                                  e.gbutton.button == SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER);
              if (close_k || nv == carview::Nav::kBack) {
                slice12.cam_editor_overlay.close();
                persist_slice12_settings();
                app.audio_host.trigger_ui(audio::UiCue::kCancel);
              } else if (tab_l) {
                slice12.cam_editor_overlay.switch_tab(-1);
                app.audio_host.trigger_ui(audio::UiCue::kMove);
              } else if (tab_r) {
                slice12.cam_editor_overlay.switch_tab(1);
                app.audio_host.trigger_ui(audio::UiCue::kMove);
              } else if (nv == carview::Nav::kUp) {
                slice12.cam_editor_overlay.move(-1);
                app.audio_host.trigger_ui(audio::UiCue::kMove);
              } else if (nv == carview::Nav::kDown) {
                slice12.cam_editor_overlay.move(1);
                app.audio_host.trigger_ui(audio::UiCue::kMove);
              } else if (nv == carview::Nav::kLeft) {
                slice12.cam_editor_overlay.step(-1);
                app.audio_host.trigger_ui(audio::UiCue::kMove);
                changed = true;
              } else if (nv == carview::Nav::kRight) {
                slice12.cam_editor_overlay.step(1);
                app.audio_host.trigger_ui(audio::UiCue::kMove);
                changed = true;
              } else if (nv == carview::Nav::kAccept) {
                slice12.cam_editor_overlay.activate();
                app.audio_host.trigger_ui(audio::UiCue::kAccept);
                changed = true;
              }
              if (changed) {
                slice12.cam_editor_cfg = slice12.cam_editor_overlay.editor_config();
                slice12.imm_cam_cfg = slice12.cam_editor_overlay.immersive_config();
                slice12.ht_cfg = slice12.cam_editor_overlay.head_tracking_config();
                rig.set_camera_editor(slice12.cam_editor_cfg);
                rig.set_immersive_camera(slice12.imm_cam_cfg);
                slice12.ht_receiver.configure(slice12.ht_cfg);
              }
              if (e.type != SDL_EVENT_GAMEPAD_ADDED && e.type != SDL_EVENT_GAMEPAD_REMOVED &&
                  e.type != SDL_EVENT_JOYSTICK_ADDED && e.type != SDL_EVENT_JOYSTICK_REMOVED)
                return true;
            }
            // F6 > MODS (mods_page.h): the overlay owns the input while open.
            if (mods_page.is_open()) {
              const carview::Nav nv = carview::nav_from_sdl(e);
              if (nv != carview::Nav::kNone) {
                app.audio_host.trigger_ui(nv == carview::Nav::kBack ? audio::UiCue::kCancel : audio::UiCue::kMove);
                if (mods_page.nav(nv)) reload_mod_textures();
              } else if (e.type == SDL_EVENT_MOUSE_MOTION) {
                carview::ui::HitZone hz{};
                if (ui_mouse_hit(e.motion.x, e.motion.y, hz) && hz.group == carview::ui::kHitRow && hz.index >= 0 &&
                    mods_page.selected() != hz.index) {
                  mods_page.select_row(hz.index);
                  app.audio_host.trigger_ui(audio::UiCue::kMove);
                }
              } else if (e.type == SDL_EVENT_MOUSE_BUTTON_DOWN) {
                if (e.button.button == SDL_BUTTON_RIGHT) {
                  app.audio_host.trigger_ui(audio::UiCue::kCancel);
                  mods_page.nav(carview::Nav::kBack);
                } else if (e.button.button == SDL_BUTTON_LEFT) {
                  carview::ui::HitZone hz{};
                  if (ui_mouse_hit(e.button.x, e.button.y, hz)) {
                    if (hz.group == carview::ui::kHitRow && hz.index >= 0) {
                      mods_page.select_row(hz.index);
                      app.audio_host.trigger_ui(audio::UiCue::kAccept);
                      if (mods_page.nav(carview::Nav::kAccept)) reload_mod_textures();
                    } else if (hz.group == carview::ui4::kHitButton) {
                      carview::Nav bn = carview::Nav::kNone;
                      if (hz.index == 0) bn = carview::Nav::kAccept;
                      else if (hz.index == 1) bn = carview::Nav::kTabPrev;
                      else if (hz.index == 2) bn = carview::Nav::kTabNext;
                      else if (hz.index == 3) bn = carview::Nav::kRight;
                      else if (hz.index == 4) bn = carview::Nav::kX;
                      else if (hz.index == 5) bn = carview::Nav::kY;
                      else if (hz.index == 6) bn = carview::Nav::kBack;
                      if (bn != carview::Nav::kNone) {
                        app.audio_host.trigger_ui(bn == carview::Nav::kBack ? audio::UiCue::kCancel : audio::UiCue::kAccept);
                        if (mods_page.nav(bn)) reload_mod_textures();
                      }
                    }
                  }
                }
              } else if (e.type == SDL_EVENT_MOUSE_WHEEL) {
                app.audio_host.trigger_ui(audio::UiCue::kMove);
                mods_page.nav(e.wheel.y > 0 ? carview::Nav::kUp : carview::Nav::kDown);
              }
              return (e.type != SDL_EVENT_GAMEPAD_ADDED && e.type != SDL_EVENT_GAMEPAD_REMOVED && e.type != SDL_EVENT_JOYSTICK_ADDED && e.type != SDL_EVENT_JOYSTICK_REMOVED);
            }
            // Profile > Save Backups & Save Sync (save_sync_ui.h).
            if (save_page.is_open()) {
              if (save_page.osk_open() && e.type == SDL_EVENT_KEY_DOWN && e.key.key == SDLK_BACKSPACE) {
                save_page.backspace();
              } else if (save_page.osk_open() && e.type == SDL_EVENT_TEXT_INPUT && e.text.text && e.text.text[0]) {
                for (const char* p = e.text.text; *p; ++p) save_page.type_char(*p);
              } else if (save_page.osk_open() && e.type == SDL_EVENT_MOUSE_MOTION) {
                int tr = -1, tc = -1;
                const auto ui_pt = window_to_ui_coords(e.motion.x, e.motion.y);
                if (hit_test_osk_key_overlay(last_ui_w, last_ui_h, ui_pt.x, ui_pt.y, save_page.osk().symbols(), tr, tc)) {
                  if (tr != save_page.osk().cursor_row() || tc != save_page.osk().cursor_col()) {
                    for (int s_i = 0; s_i < 12 && save_page.osk().cursor_row() != tr; ++s_i) {
                      save_page.nav(tr > save_page.osk().cursor_row() ? carview::Nav::kDown : carview::Nav::kUp,
                                    app.save_session);
                    }
                    for (int s_i = 0; s_i < 12 && save_page.osk().cursor_col() != tc; ++s_i) {
                      save_page.nav(tc > save_page.osk().cursor_col() ? carview::Nav::kRight : carview::Nav::kLeft,
                                    app.save_session);
                    }
                    app.audio_host.trigger_ui(audio::UiCue::kMove);
                  }
                }
              } else if (save_page.osk_open() && e.type == SDL_EVENT_MOUSE_BUTTON_DOWN) {
                if (e.button.button == SDL_BUTTON_RIGHT) {
                  app.audio_host.trigger_ui(audio::UiCue::kCancel);
                  save_page.nav(carview::Nav::kBack, app.save_session);
                } else if (e.button.button == SDL_BUTTON_LEFT) {
                  int tr = -1, tc = -1;
                  carview::ui::HitZone hz{};
                  const auto ui_pt = window_to_ui_coords(e.button.x, e.button.y);
                  if (hit_test_osk_key_overlay(last_ui_w, last_ui_h, ui_pt.x, ui_pt.y, save_page.osk().symbols(), tr, tc)) {
                    for (int s_i = 0; s_i < 12 && save_page.osk().cursor_row() != tr; ++s_i) {
                      save_page.nav(tr > save_page.osk().cursor_row() ? carview::Nav::kDown : carview::Nav::kUp,
                                    app.save_session);
                    }
                    for (int s_i = 0; s_i < 12 && save_page.osk().cursor_col() != tc; ++s_i) {
                      save_page.nav(tc > save_page.osk().cursor_col() ? carview::Nav::kRight : carview::Nav::kLeft,
                                    app.save_session);
                    }
                    app.audio_host.trigger_ui(audio::UiCue::kAccept);
                    save_page.nav(carview::Nav::kAccept, app.save_session);
                  } else if (ui_mouse_hit(e.button.x, e.button.y, hz) && hz.group == carview::ui4::kHitButton) {
                    if (hz.index == 0) {
                      app.audio_host.trigger_ui(audio::UiCue::kAccept);
                      save_page.nav(carview::Nav::kAccept, app.save_session);
                    } else if (hz.index == 1) {
                      app.audio_host.trigger_ui(audio::UiCue::kMove);
                      save_page.nav(carview::Nav::kX, app.save_session);
                    } else if (hz.index == 2) {
                      // Move to DONE key (bottom row, last col) and accept.
                      const int done_row = save_page.osk().symbols() ? 3 : 4;
                      for (int s_i = 0; s_i < 12 && save_page.osk().cursor_row() != done_row; ++s_i) {
                        save_page.nav(done_row > save_page.osk().cursor_row() ? carview::Nav::kDown : carview::Nav::kUp,
                                      app.save_session);
                      }
                      for (int s_i = 0; s_i < 12 && save_page.osk().cursor_col() != 4; ++s_i) {
                        save_page.nav(4 > save_page.osk().cursor_col() ? carview::Nav::kRight : carview::Nav::kLeft,
                                      app.save_session);
                      }
                      app.audio_host.trigger_ui(audio::UiCue::kAccept);
                      save_page.nav(carview::Nav::kAccept, app.save_session);
                    } else if (hz.index == 3) {
                      app.audio_host.trigger_ui(audio::UiCue::kCancel);
                      save_page.nav(carview::Nav::kBack, app.save_session);
                    }
                  }
                }
              } else {
                const carview::Nav nv = carview::nav_from_sdl(e);
                if (nv != carview::Nav::kNone) {
                  app.audio_host.trigger_ui(nv == carview::Nav::kBack ? audio::UiCue::kCancel : audio::UiCue::kMove);
                  save_page.nav(nv, app.save_session);
                } else if (!save_page.osk_open() && e.type == SDL_EVENT_MOUSE_MOTION) {
                  carview::ui::HitZone hz{};
                  if (ui_mouse_hit(e.motion.x, e.motion.y, hz) && hz.group == carview::ui::kHitRow && hz.index >= 0 &&
                      save_page.selected() != hz.index) {
                    save_page.select_row(hz.index, app.save_session);
                    app.audio_host.trigger_ui(audio::UiCue::kMove);
                  }
                } else if (!save_page.osk_open() && e.type == SDL_EVENT_MOUSE_BUTTON_DOWN) {
                  if (e.button.button == SDL_BUTTON_RIGHT) {
                    app.audio_host.trigger_ui(audio::UiCue::kCancel);
                    save_page.nav(carview::Nav::kBack, app.save_session);
                  } else if (e.button.button == SDL_BUTTON_LEFT) {
                    carview::ui::HitZone hz{};
                    if (ui_mouse_hit(e.button.x, e.button.y, hz)) {
                      if (hz.group == carview::ui::kHitTab && hz.index >= 0 &&
                          hz.index < int(carview::SaveProfilePage::Tab::kCount)) {
                        save_page.set_tab(carview::SaveProfilePage::Tab(hz.index));
                        app.audio_host.trigger_ui(audio::UiCue::kMove);
                      } else if (hz.group == carview::ui::kHitRow && hz.index >= 0) {
                        save_page.select_row(hz.index, app.save_session);
                        app.audio_host.trigger_ui(audio::UiCue::kAccept);
                        save_page.nav(carview::Nav::kAccept, app.save_session);
                      } else if (hz.group == carview::ui4::kHitButton) {
                        const auto t = save_page.tab();
                        carview::Nav bn = carview::Nav::kNone;
                        if (t == carview::SaveProfilePage::Tab::kBackups) {
                          if (hz.index == 0) bn = carview::Nav::kAccept;
                          else if (hz.index == 1) bn = carview::Nav::kY;
                          else if (hz.index == 2) bn = carview::Nav::kTabPrev;
                          else if (hz.index == 3) bn = carview::Nav::kTabNext;
                          else if (hz.index == 4) bn = carview::Nav::kBack;
                        } else if (t == carview::SaveProfilePage::Tab::kSync ||
                                   t == carview::SaveProfilePage::Tab::kProfiles) {
                          if (hz.index == 0) bn = carview::Nav::kAccept;
                          else if (hz.index == 1) bn = carview::Nav::kX;
                          else if (hz.index == 2) bn = carview::Nav::kY;
                          else if (hz.index == 3) bn = carview::Nav::kTabPrev;
                          else if (hz.index == 4) bn = carview::Nav::kTabNext;
                          else if (hz.index == 5) bn = carview::Nav::kBack;
                        } else {
                          if (hz.index == 0) bn = carview::Nav::kAccept;
                          else if (hz.index == 1) bn = carview::Nav::kX;
                          else if (hz.index == 2) bn = carview::Nav::kTabPrev;
                          else if (hz.index == 3) bn = carview::Nav::kTabNext;
                          else if (hz.index == 4) bn = carview::Nav::kBack;
                        }
                        if (bn != carview::Nav::kNone) {
                          app.audio_host.trigger_ui(bn == carview::Nav::kBack ? audio::UiCue::kCancel
                                                                          : audio::UiCue::kAccept);
                          save_page.nav(bn, app.save_session);
                        }
                      }
                    }
                  }
                } else if (!save_page.osk_open() && e.type == SDL_EVENT_MOUSE_WHEEL) {
                  app.audio_host.trigger_ui(audio::UiCue::kMove);
                  save_page.nav(e.wheel.y > 0 ? carview::Nav::kUp : carview::Nav::kDown, app.save_session);
                }
              }
              return (e.type != SDL_EVENT_GAMEPAD_ADDED && e.type != SDL_EVENT_GAMEPAD_REMOVED && e.type != SDL_EVENT_JOYSTICK_ADDED && e.type != SDL_EVENT_JOYSTICK_REMOVED);
            }
            // The settings page: up and down pick a row, left and right
            // change it (applied live), enter rebinds a key or saves.
  return false;
}

}  // namespace carview
