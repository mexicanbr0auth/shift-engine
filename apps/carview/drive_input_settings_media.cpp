#include "drive_session.h"
#include "pause_screen.h"

#include <algorithm>
#include <chrono>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

#include "display_hdr_win.h"
#include "fh1data/cjk_font.h"
#include "overlay_input.h"
#include "scene_screen.h"
#include "settings.h"

namespace carview {

bool DriveSession::handle_settings_and_media_event(const SDL_Event& e) {
            if (settings_page.is_open()) {
              const LiveSettings ls_before = settings_page.live_settings();
              double prev_tod_preset_hour = ls_before.tod_preset_hour;
              const int prev_cam_mode_setting = ls_before.camera_mode;
              auto persist_settings_file = [&](std::string* why_out) -> bool {
                std::string why;
                const auto file = settings_path();
                if (file.empty()) {
                  why = "no user folder";
                } else if (!write_settings(file, settings_page.tokens(), &why)) {
                  if (why.empty()) why = "not written";
                }
                if (why_out) *why_out = why;
                return why.empty();
              };
              auto apply_live = [&]() {
                const LiveSettings ls = settings_page.live_settings();
                live_controls = ls.controls;
                rumble_enabled = ls.controls.rumble_enabled;
                rumble_scale = ls.controls.rumble_scale;
                if (!rumble_enabled || rumble_scale <= 0.0) {
                  gamepad_rumble.reset();
                  for (SDL_Gamepad* pad : pads) {
                    SDL_RumbleGamepad(pad, 0, 0, 0);
#ifndef __EMSCRIPTEN__
                    SDL_RumbleGamepadTriggers(pad, 0, 0, 0);
#endif
                  }
                  slice12.release_all(pads);
                }
                if (ls.camera_mode != prev_cam_mode_setting) {
                  app.camera_mode = (ls.camera_mode >= 0) ? std::clamp(ls.camera_mode, 0, drive::kCameraModes - 1) : 0;
                  if (have_rig) rig.set_mode(drive::CameraMode(app.camera_mode));
                }
                if (have_rig && ls.controls.camera_effects != loaded_camera_effects) {
                  const drive::CameraMode cur_mode = rig.mode();
                  std::string cam_note;
                  if (load_camera_rig(app.game_root_of(), app.bake_dir, info, vehicle, rig, cam_note,
                                      ls.controls.camera_effects)) {
                    rig.set_mode(cur_mode);
                    loaded_camera_effects = ls.controls.camera_effects;
                  }
                }
                app.traffic_flag = ls.traffic ? -1 : 0;
                const bool race_forbids_traffic = (app.race && !app.race->uses_traffic());
                if (traffic) traffic->set_civilian(ls.traffic && !barn_traffic_suppressed && !race_forbids_traffic);
                app.collectibles_on = ls.collectibles;
                if (ls.difficulty >= 0 && ls.difficulty <= 4) {
                  app.race_options.difficulty = race::Difficulty(ls.difficulty);
                  sync_pause_labels();
                }
                app.race_options.ai_mode = race::AiMode(std::clamp(ls.ai_mode, 0, 2));
                app.race_options.rubberband = ls.rubberband;
                app.race_options.rubberband_tuning = ls.rubberband_tuning;
                if (app.race) {
                  app.race->set_difficulty(app.race_options.difficulty);
                  app.race->set_ai_mode(app.race_options.ai_mode);
                  app.race->set_rubberband_tuning(app.race_options.rubberband_tuning);
                }
                car_damage.mode = drive::DamageMode(std::clamp(ls.damage_mode, 0, 3));
                if (!car_damage.mechanical()) {
                  car_damage.part_damage.fill(0.0f);
                  car_damage.engine_damage = 0.0f;
                  car_damage.trans_damage = 0.0f;
                  car_damage.clutch_damage = 0.0f;
                  car_damage.brake_damage = 0.0f;
                  car_damage.aero_damage = 0.0f;
                  car_damage.suspension_damage.fill(0.0f);
                  car_damage.tyre_wear.fill(0.0f);
                }
                const std::string prev_shadows = app.shadows_flag;
                const int prev_bloom = app.bloom_flag;
                const bool prev_low_preset = app.low_preset;
                const auto prev_pcss = host.active_graphics.shadow_pcss;
                const bool prev_hex = host.active_graphics.hex_tiling;
                const bool prev_car_detail = host.active_graphics.car_detail;
                const auto prev_ssr = host.active_graphics.ssr;
                const auto prev_draw_dist = host.active_graphics.draw_distance;
                const std::string prev_preset = app.preset_name;
                carview::GraphicsPresetSpec active_pspec{};
                bool have_pspec = false;
                if (!ls.preset.empty()) {
                  app.preset_name = ls.preset;
                  have_pspec = carview::resolve_graphics_preset(ls.preset, active_pspec);
                  app.low_preset = have_pspec ? active_pspec.low_preset
                                              : (ls.preset == "low" || ls.preset == "low-power" || ls.preset == "smooth-60");
                  if (have_pspec) app.preset_reflection_rate = active_pspec.env_map_rate;
                  host.showroom.set_low_memory_mode(app.low_preset);
                }
                int eff_fps_cap = ls.graphics.fps_cap;
                if (have_pspec && eff_fps_cap == 0 && active_pspec.target_fps > 0 && ls.preset != prev_preset) {
                  eff_fps_cap = active_pspec.target_fps;
                }
                const bool fps_cap_changed = (eff_fps_cap != host.active_graphics.fps_cap);
                host.frame_pacer.set_interval(carview::modern::fps_cap_interval(eff_fps_cap, host.display_hz));
                app.shadows_flag = ls.shadows;
                app.bloom_flag = ls.bloom_mode;
                if (app.bloom_flag != prev_bloom || app.low_preset != prev_low_preset) {
                  auto ps = host.renderer.post_settings();
                  ps.bloom = app.bloom_flag >= 0 ? (app.bloom_flag == 1) : !app.low_preset;
                  host.renderer.set_post_settings(ps);
                }
                const bool preset_changed = (app.preset_name != prev_preset) || (app.low_preset != prev_low_preset);
                if (app.shadows_flag != prev_shadows || ls.graphics.shadow_pcss != prev_pcss ||
                    ls.graphics.draw_distance != prev_draw_dist || preset_changed) {
                  const std::string level = !app.shadows_flag.empty() ? app.shadows_flag : (app.low_preset ? "low" : "high");
                  ShadowSettings sh{};
                  const float dist_mul =
                      ls.graphics.draw_distance == carview::modern::LodQuality::kLow ? 0.75f
                      : ls.graphics.draw_distance == carview::modern::LodQuality::kMedium ? 0.90f
                      : ls.graphics.draw_distance == carview::modern::LodQuality::kUltra ? 1.25f
                                                                                         : 1.0f;
                  if (level == "low") {
#ifdef __ANDROID__
                    sh.size = 1024;
                    sh.radius = 22.0f * dist_mul;
                    sh.taps = 4;
#else
                    sh.size = 1024;
                    sh.radius = 40.0f * dist_mul;
                    sh.taps = 1;
#endif
                    sh.cascades = 2;
                  } else if (level == "high") {
#ifdef __ANDROID__
                    sh.size = 2048;
                    sh.radius = 24.0f * dist_mul;
#else
                    sh.size = 2048;
                    sh.radius = 60.0f * dist_mul;
#endif
                    sh.taps = 4;
                    sh.cascades = uint32_t(carview::modern::shadow_cascade_count(ls.graphics.shadow_pcss));
                  }
                  std::string sh_err;
                  if (host.renderer.reconfigure_shadows(sh, sh_err)) {
                    host.showroom.refresh_shadow_descriptors();
                  } else if (!sh_err.empty()) {
                    std::fprintf(stderr, "carview: live shadow rebuild failed: %s\n", sh_err.c_str());
                  }
                }
                const bool need_shader_pipe_rebuild =
                    (ls.graphics.shadow_pcss != prev_pcss) || (ls.graphics.hex_tiling != prev_hex) ||
                    (ls.graphics.car_detail != prev_car_detail) || (ls.graphics.ssr != prev_ssr) ||
                    (app.shadows_flag != prev_shadows) || (app.low_preset != prev_low_preset);
                if (!ls.graphics_backend.empty()) app.graphics_backend = ls.graphics_backend;
                app.fullscreen = ls.fullscreen;
                if (ls.window_size.empty()) app.size_given = false;
#if !defined(__ANDROID__) && !defined(__EMSCRIPTEN__)
                // Only toggle fullscreen when window mode actually changes. "Resolution" controls
                // internal 3D render height (ls.graphics.render_height) without jerking or shrinking
                // the OS desktop window on unrelated setting edits or Retina displays.
                if (app.window) {
                  const bool cur_fs = (SDL_GetWindowFlags(app.window) & SDL_WINDOW_FULLSCREEN) != 0;
                  if (cur_fs != ls.fullscreen) {
                    SDL_SetWindowFullscreen(app.window, ls.fullscreen);
                  }
                }
#endif
                live_sound_enabled = ls.sound;
                live_radio_enabled = ls.radio;
                live_hud_speedo_mode = ls.hud_speedo_mode;
                live_hud = ls.hud;
                if (live_minimap_mode != ls.minimap_mode) {
                  live_minimap_mode = ls.minimap_mode;
                  minimap_at = -1;
                  if (live_minimap_mode == 2) mm_size = 0;
                }
                app.treasure_map_setting = ls.treasure_map;
                live_motion_blur = ls.motion_blur;
                live_dof = ls.dof;
                app.skip_intro_movies = ls.skip_intro_movies;
                app.show_copyright_screen = ls.show_copyright_screen;
                app.timed_autosave = ls.timed_autosave;
                app.start_in_single_player = ls.start_in_single_player;
                app.skip_vo_with_a = ls.skip_vo_with_a;
                app.display_brightness = carview::TitleMenu::snap_brightness(ls.brightness);
                app.subtitles_enabled = ls.subtitles;
                app.title.brightness = app.display_brightness;
                app.title.subtitles = app.subtitles_enabled;
                app.fmv_player.set_subtitles_enabled(app.subtitles_enabled);
                host.renderer.set_display_brightness_offset(
                    carview::Renderer::brightness_offset_for(app.display_brightness));
                const bool prev_metric = app.metric_units;
                const std::string prev_lang = app.language;
                app.metric_units = ls.metric_units;
                shop.set_metric_units(app.metric_units);
                replay_viewer.set_metric_units(app.metric_units);
                photo_mode.set_metric_units(app.metric_units);
                app.story_intro.set_metric_units(app.metric_units);
                const bool lang_changed = !ls.language.empty() && ls.language != app.language;
                if (lang_changed) {
                  app.language = ls.language;
                  app.race_options.language = app.language;
                  const auto game_root = app.game_root_of();
                  const cars::PartsDb* db =
                      app.shared_db
                          ? app.shared_db
                          : ((app.parts_db.valid() &&
                              app.parts_db.wait_for(std::chrono::seconds(0)) == std::future_status::ready)
                                 ? app.parts_db.get().get()
                                 : nullptr);
                  // 1. Reload .str string tables (also updates FMV Subtitles.str resolver live).
                  std::string le;
                  if (app.car_names) {
                    *app.car_names_loaded = true;
                    app.car_names->load(game_root, app.state_root, &le, app.language, db);
                  }
                  // 2. Reload CJK bitmap font (or clear for Latin/Cyrillic) & mark UI atlas dirty.
                  if (fh1::CjkFont::language_needs_cjk(app.language)) {
                    auto cf = std::make_shared<fh1::CjkFont>();
                    if (cf->load_for_language(game_root, app.language, nullptr)) carview::ui::set_cjk_font(cf);
                  } else {
                    carview::ui::set_cjk_font(nullptr);
                  }
                  // 3. Reload World Map labels & clear cached markers.
                  if (app.map_view.ready()) {
                    app.map_view.open(game_root, nullptr, app.language);
                    minimap_at = -1;
                  }
                  cached_map_markers.clear();
                  map_dirty = true;
                  // 4. Reload SPA achievement strings in the new language while preserving unlock state.
                  {
                    fh1::SpaDatabase reloaded_spa;
                    std::string spa_note;
                    if (fh1::load_spa_packages(game_root, app.state_root, reloaded_spa, app.language, &spa_note)) {
                      if (app.demo_achievements_png.empty() && !achievements_path.empty()) {
                        achievements.save_state(achievements_path);
                      }
                      spa_db = std::move(reloaded_spa);
                      achievements.init(spa_db);
                      if (app.demo_achievements_png.empty() && !achievements_path.empty()) {
                        achievements.load_state(achievements_path);
                      }
                      eval_achievements(false);
                    }
                  }
                  // 5. Reload localized LoadingDefs.xml tips in the new language.
                  loading_screen.load_definitions(game_root, loading_screen.group(), app.state_root);
                  // 6. Update Campaign / FMV subtitle & audio language configuration.
                  app.campaign.configure(game_root, app.language, app.skip_intro_movies);
                  // 7. Refresh cached localized menus, 1000 Club metadata, and Outpost hub strings.
                  club_meta_built = false;
                  sync_pause_labels();
                  if (outpost_hub_open) rebuild_outpost_hub();
                  // 8. Refresh VO & radio language bindings live (bypassing one-shot init guards).
                  if (!app.audio_host.reload_vo(app.language)) {
                    app.audio_host.init_vo(game_root, app.language);
                  }
                  if (app.radio_on) {
                    const std::string saved_st = app.have_saved ? app.saved.radio_station : std::string{};
                    if (!app.audio_host.reload_radio(app.language, saved_st)) {
                      app.audio_host.init_radio(game_root, app.language, saved_st, !app.headless || app.bench);
                    }
                  }
                  ui_atlas_synced = false;
                } else {
                  app.campaign.configure(app.game_root_of(), app.language, app.skip_intro_movies);
                }
                if (app.metric_units != prev_metric || app.language != prev_lang) {
                  if (!app.audio_host.reload_satnav(app.language, app.metric_units)) {
                    const auto sfx_cache =
                        !app.sound_dir.empty() ? app.sound_dir : (app.state_root / "sound-cache");
                    app.audio_host.init_satnav(app.game_root_of(), sfx_cache, app.language, app.metric_units);
                  }
                }
                live_photo_through_walls = ls.photo_through_walls;
                live_photo_wider_limits = ls.photo_wider_limits;
                photo_mode.set_limits(
                    carview::PhotoLimits::from_settings(live_photo_through_walls, live_photo_wider_limits));
                app.audio_cfg = carview::AudioConfig::from_tokens(settings_page.tokens());
                app.audio_host.apply_config(app.audio_cfg, app.user_music_dir);
                apply_vehicle_assists(vehicle, live_controls.assists);
                rewind_buf.set_enabled(live_controls.assists.rewind);
                app.touch_controls.set_visibility(carview::TouchVisibility(std::clamp(ls.touch_controls_mode, 0, 2)));
                app.touch_controls.set_steer_mode(carview::TouchSteerMode(std::clamp(ls.touch_steer_mode, 0, 2)));
                app.touch_controls.set_auto_accelerate(ls.touch_auto_accel);
                app.touch_controls.set_scale(float(ls.touch_scale_pct) * 0.01f);
                app.touch_controls.set_opacity(float(ls.touch_opacity_pct) * 0.01f);
                #ifdef __ANDROID__
                carview::TouchHudPreset hud_preset = carview::TouchHudPreset::kMinimal;
#else
                carview::TouchHudPreset hud_preset = carview::TouchHudPreset::kNeon;
#endif
                if (carview::parse_touch_hud_preset(ls.touch_hud_preset, hud_preset))
                  app.touch_controls.set_hud_preset(hud_preset);
                app.touch_controls.set_show_fps(ls.touch_hud_fps);
                app.touch_controls.set_glow_enabled(ls.touch_hud_glow);
                uint32_t hud_color = 0;
                if (carview::parse_touch_hud_color(ls.touch_hud_primary, hud_color))
                  app.touch_controls.set_hud_primary(hud_color);
                else app.touch_controls.set_hud_primary(0);
                if (carview::parse_touch_hud_color(ls.touch_hud_secondary, hud_color))
                  app.touch_controls.set_hud_secondary(hud_color);
                else app.touch_controls.set_hud_secondary(0);
                app.touch_controls.set_tilt_sensitivity(float(ls.touch_tilt_sens_pct) * 0.01f);
                app.touch_controls.set_haptics(ls.touch_haptics);
                minimap_at = -1;
                driving_line_mode =
                    static_cast<drive::DrivingLineMode>(std::clamp(live_controls.assists.driving_line, 0, 2));
                app.race_options.assists = to_difficulty_assists(live_controls.assists, int(car_damage.mode));
                if (app.race) app.race->set_assists(app.race_options.assists);
                app.tod_clock.speed_scale = ls.day_length_scale;
                if (ls.tod_preset_hour >= 0.0 && std::fabs(ls.tod_preset_hour - prev_tod_preset_hour) > 1e-6) {
                  app.tod_clock.set_hour(ls.tod_preset_hour);
                  if (traffic) traffic->set_hour(app.tod_clock.hour());
                  host.renderer.reset_auto_exposure();
                }
                prev_tod_preset_hour = ls.tod_preset_hour;
                boot_live_settings.tod_preset_hour = ls.tod_preset_hour;
                slice12.apply_live_settings(ls, rig, settings_path().parent_path());
                slice12.load_separate_wheel_tokens(settings_page.tokens());
                slice12.sync_pad_capabilities(pads);
                // INP-04: trigger a brief FFB direction test pull when adjusting wheel FFB rows while FFB is enabled.
                if (ls.wheel_ffb.mode != drive::WheelFfbMode::kOff) {
                  for (const auto& dr : settings_page.display_rows()) {
                    if (dr.selected &&
                        (dr.id == "wheel force feedback" || dr.id == "wheel ffb strength" ||
                         dr.id == "wheel ffb invert")) {
                      slice12.ensure_ffb_open();
                      slice12.ffb_solver.start_test_pull();
                      break;
                    }
                  }
                }
                if (ls.graphics != host.active_graphics || fps_cap_changed || preset_changed || need_shader_pipe_rebuild) {
                  const bool max_lod_changed = ls.graphics.max_lod != host.active_graphics.max_lod;
                  const bool msaa_changed = ls.graphics.msaa != host.active_graphics.msaa;
                  const bool filt_changed =
                      max_lod_changed ||
                      std::fabs(ls.graphics.anisotropy - host.active_graphics.anisotropy) > 0.05f ||
                      std::fabs(ls.graphics.mip_bias - host.active_graphics.mip_bias) > 1e-3f;
                  const bool texcap_changed =
                      max_lod_changed || ls.graphics.texture_cap != host.active_graphics.texture_cap;
                  const bool lod_changed = max_lod_changed || preset_changed ||
                                           ls.graphics.model_lod != host.active_graphics.model_lod ||
                                           ls.graphics.draw_distance != host.active_graphics.draw_distance;
                  const bool lut_changed = ls.graphics.lut != host.active_graphics.lut;
                  const bool ahdr_changed = ls.graphics.auto_hdr != host.active_graphics.auto_hdr;
                  host.active_graphics = ls.graphics;
                  host.active_graphics.fps_cap = eff_fps_cap;
                  host.renderer.set_graphics_settings(host.active_graphics);
                  bool msaa_rebuilt = false;
                  if (msaa_changed) {
                    std::string msaa_err;
                    if (host.renderer.set_msaa(host.active_graphics.msaa, msaa_err)) {
                      if (!host.showroom.rebuild_msaa_pipelines(msaa_err) && !msaa_err.empty()) {
                        std::fprintf(stderr, "carview: live MSAA pipeline rebuild failed: %s\n", msaa_err.c_str());
                      }
                      msaa_rebuilt = true;
                      app.msaa = host.renderer.sample_count();
                      host.active_graphics.msaa = app.msaa;
                    } else if (!msaa_err.empty()) {
                      std::fprintf(stderr, "carview: live MSAA switch failed: %s\n", msaa_err.c_str());
                    }
                  }
                  if (need_shader_pipe_rebuild && !msaa_rebuilt) {
                    std::string pipe_err;
                    host.showroom.rebuild_msaa_pipelines(pipe_err);
                  }
                  if (filt_changed) {
                    const bool samp_changed = host.renderer.set_sampler_filtering(
                        host.active_graphics.anisotropy, host.active_graphics.mip_bias);
                    if (samp_changed || max_lod_changed) {
                      std::string samp_err;
                      if (!host.showroom.rebuild_sampler(samp_err) && !samp_err.empty()) {
                        std::fprintf(stderr, "carview: live sampler rebuild failed: %s\n", samp_err.c_str());
                      }
                      app.preset_anisotropy = host.renderer.sampler_anisotropy();
                    }
                  }
                  host.showroom.set_texture_cap(
                      host.active_graphics.max_lod ? carview::modern::TextureCap::kFull : host.active_graphics.texture_cap);
                  if (texcap_changed) {
                    host.showroom.flush_world_textures_for_cap();
                  }
                  if (lod_changed) {
                    host.apply_lod_and_draw_distance(host.active_graphics, true);
                  }
                  host.frame_pacer.set_interval(carview::modern::fps_cap_interval(host.active_graphics.fps_cap, host.display_hz));
                  if (lut_changed) {
                    if (host.active_graphics.lut.empty()) {
                      host.user_lut_active = false;
                      last_lut_zone = -2;
                    } else {
                      std::string lut_err;
                      if (apply_user_cube_lut(host.active_graphics.lut, carview::settings_path().parent_path(), host.renderer,
                                              lut_err)) {
                        host.user_lut_active = true;
                      } else {
                        host.user_lut_active = false;
                        last_lut_zone = -2;
                        notice = lut_err;
                        notice_until = vehicle.time() + 3.0;
                      }
                    }
                  }
                  if (ahdr_changed && app.window) {
                    if (host.active_graphics.auto_hdr) {
                      const auto st_dir = carview::settings_path().parent_path();
                      if (!st_dir.empty()) carview::set_display_hdr_restore_file(st_dir / "hdr_restore.bin");
                      carview::turn_on_display_hdr();
                    } else {
                      carview::restore_display_hdr();
                    }
                  }
                }
                // Persist live changes immediately so closing via Back/Esc/B/F6 or reopening
                // Settings always reloads the exact applied values instead of defaults.
                std::string pwhy;
                if (!persist_settings_file(&pwhy) && !pwhy.empty()) {
                  notice = "settings: " + pwhy;
                  notice_until = vehicle.time() + 4;
                }
              };
              auto close_settings = [&]() {
                if (settings_page.dirty()) {
                  persist_settings_file(nullptr);
                  if (!app.show_title) save_now("settings");
                  settings_page.mark_clean();
                }
                settings_page.close();
                settings_live_overlay = false;
                if (!app.show_title && !hub_menu.open() && hub_menu_from_pause) {
                  menu.open = true;
                  menu.screen = garage_pause_screen;
                  menu.selected = garage_pause_selected;
                  menu.shown_selected = -1;
                  hub_menu_from_pause = false;
                }
              };
              auto confirm = [&]() {
                if (settings_page.on_rebind_row()) {
                  settings_page.begin_rebind();
                  return;
                }
                if (!settings_page.on_save_line()) {
                  settings_page.step(1);
                  apply_live();
                  return;
                }
                apply_live();
                std::string why;
                persist_settings_file(&why);
                if (!app.show_title) save_now("settings");
                settings_page.mark_clean();
                notice = why.empty() ? "settings saved and applied" : "settings: " + why;
                notice_until = vehicle.time() + 4;
                if (why.empty()) {
                  settings_page.close();
                  settings_live_overlay = false;
                }
              };
              // OPTIONS's DIFFICULTY, HUD, AUDIO and CONTROLS on the original's
              // pages: up and down its rows, left and right their values, A
              // SAVE, B CANCEL (the rows as they were), Y RESET TO DEFAULT;
              // CONTROLS's X ADVANCED opens the engine's CONTROLS page.
              if (options_page != carview::OptionsPage::kNone && !settings_page.capturing_key()) {
                const auto& orows = carview::options_rows(options_page);
                const int on = int(orows.size());
                const bool controls = options_page == carview::OptionsPage::kControls;
                const bool video = options_page == carview::OptionsPage::kVideo;
                const bool has_advanced = controls || video;
                auto pick = [&](int r) {
                  options_row = std::clamp(r, 0, std::max(0, on - 1));
                  if (on > 0 && *orows[size_t(options_row)].id) settings_page.select_id(orows[size_t(options_row)].id);
                };
                auto move_row = [&](int by) {
                  if (on <= 0) return;
                  pick(((options_row + by) % on + on) % on);
                  app.audio_host.trigger_ui(audio::UiCue::kMove);
                };
                auto step_row = [&](int by) {
                  pick(options_row);
                  if (on <= 0) return;
                  const carview::OptionsRowSpec& spec = orows[size_t(options_row)];
                  if (!*spec.id) return;  // SWITCH GEAR UP/DOWN: no engine row (Q135)
                  if (spec.slider) {
                    // A slider stops at 0% and 100%; the row's choices are
                    // not in value order, so step to the next value's choice.
                    const std::string now = settings_page.value(spec.id);
                    const std::string to =
                        carview::options_slider_step(settings_page.choice_labels(spec.id), now, by);
                    if (to == now) return;
                    for (int i = 0; i < 16 && settings_page.value(spec.id) != to; ++i) settings_page.step(1);
                  } else {
                    settings_page.step(by);
                  }
                  apply_live();
                  app.audio_host.trigger_ui(audio::UiCue::kMove);
                };
                auto leave = [&]() {
                  settings_page.close();
                  settings_live_overlay = false;
                  options_page = carview::OptionsPage::kNone;
                };
                auto save = [&]() {
                  if (settings_page.dirty() || settings_page.tokens() != options_snapshot) {
                    apply_live();
                    persist_settings_file(nullptr);
                    if (!app.show_title) save_now("settings");
                    settings_page.mark_clean();
                  }
                  leave();
                  app.audio_host.trigger_ui(audio::UiCue::kAccept);
                };
                auto back = [&]() {
                  if (settings_page.dirty() || settings_page.tokens() != options_snapshot) {
                    apply_live();
                    persist_settings_file(nullptr);
                    if (!app.show_title) save_now("settings");
                    settings_page.mark_clean();
                  }
                  leave();
                  app.audio_host.trigger_ui(audio::UiCue::kCancel);
                };
                auto advanced = [&]() {
                  if (!has_advanced) return;
                  options_page = carview::OptionsPage::kNone;
                  settings_page.select_tab(int(video ? SettingsPage::Tab::kDisplay : SettingsPage::Tab::kControls));
                  app.audio_host.trigger_ui(audio::UiCue::kAccept);
                };
                auto reset = [&]() {
                  std::vector<std::string> ids;
                  for (const auto& r : orows)
                    if (*r.id) ids.emplace_back(r.id);
                  settings_page.reset_rows(ids);
                  apply_live();
                  app.audio_host.trigger_ui(audio::UiCue::kAccept);
                };
                if (e.type == SDL_EVENT_KEY_DOWN) {
                  const SDL_Keycode k = e.key.key;
                  if (k == SDLK_UP || k == SDLK_W) move_row(-1);
                  else if (k == SDLK_DOWN || k == SDLK_S) move_row(1);
                  else if (k == SDLK_LEFT || k == SDLK_A) step_row(-1);
                  else if (k == SDLK_RIGHT || k == SDLK_D) step_row(1);
                  else if (e.key.repeat) {
                  } else if (k == SDLK_RETURN || k == SDLK_KP_ENTER || k == SDLK_SPACE) save();
                  else if (k == SDLK_ESCAPE || k == SDLK_BACKSPACE || k == SDLK_F6) back();
                  else if (k == SDLK_Y) reset();
                  else if (k == SDLK_X) advanced();
                }
                if (e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN) {
                  const auto b = e.gbutton.button;
                  if (b == SDL_GAMEPAD_BUTTON_DPAD_UP) move_row(-1);
                  else if (b == SDL_GAMEPAD_BUTTON_DPAD_DOWN) move_row(1);
                  else if (b == SDL_GAMEPAD_BUTTON_DPAD_LEFT) step_row(-1);
                  else if (b == SDL_GAMEPAD_BUTTON_DPAD_RIGHT) step_row(1);
                  else if (b == SDL_GAMEPAD_BUTTON_SOUTH) save();
                  else if (b == SDL_GAMEPAD_BUTTON_EAST || b == SDL_GAMEPAD_BUTTON_START) back();
                  else if (b == SDL_GAMEPAD_BUTTON_NORTH) reset();
                  else if (b == SDL_GAMEPAD_BUTTON_WEST) advanced();
                }
                if (e.type == SDL_EVENT_MOUSE_MOTION) {
                  carview::ui::HitZone hz{};
                  if (ui_mouse_hit(e.motion.x, e.motion.y, hz) && hz.group == carview::ui::kHitRow && hz.index >= 0 &&
                      hz.index < on && hz.index != options_row) {
                    pick(hz.index);
                    app.audio_host.trigger_ui(audio::UiCue::kMove);
                  }
                }
                if (e.type == SDL_EVENT_MOUSE_BUTTON_DOWN) {
                  carview::ui::HitZone hz{};
                  const bool hit = ui_mouse_hit(e.button.x, e.button.y, hz);
                  if (e.button.button == SDL_BUTTON_RIGHT) {
                    back();
                  } else if (e.button.button == SDL_BUTTON_LEFT && hit && hz.group == carview::ui::kHitRow &&
                             hz.index >= 0 && hz.index < on) {
                    const auto ui_pt = window_to_ui_coords(e.button.x, e.button.y);
                    const int dir = (ui_pt.x < hz.x0 + 0.55f * (hz.x1 - hz.x0)) ? -1 : +1;
                    pick(hz.index);
                    step_row(dir);
                  } else if (e.button.button == SDL_BUTTON_LEFT && hit && hz.group == carview::ui4::kHitButton) {
                    // A SAVE, B BACK, (X ADVANCED,) Y RESET TO DEFAULT.
                    if (hz.index == 0) save();
                    else if (hz.index == 1) back();
                    else if (hz.index == 2 && has_advanced) advanced();
                    else if (hz.index == (has_advanced ? 3 : 2)) reset();
                  }
                }
                if (e.type == SDL_EVENT_MOUSE_WHEEL) move_row(e.wheel.y > 0 ? -1 : 1);
                return (e.type != SDL_EVENT_GAMEPAD_ADDED && e.type != SDL_EVENT_GAMEPAD_REMOVED &&
                        e.type != SDL_EVENT_JOYSTICK_ADDED && e.type != SDL_EVENT_JOYSTICK_REMOVED);
              }
              if (e.type == SDL_EVENT_KEY_DOWN) {
                const SDL_Keycode k = e.key.key;
                if (settings_page.capturing_key()) {
                  if (!e.key.repeat) {
                    if (k == SDLK_ESCAPE) {
                      settings_page.cancel_rebind();
                    } else {
                      const std::string kn = sdl_key_name(k);
                      if (!kn.empty() && settings_page.commit_rebind(kn)) apply_live();
                    }
                  }
                } else {
                  if ((k == SDLK_ESCAPE || k == SDLK_F6) && !e.key.repeat) {
                    close_settings();
                    app.audio_host.trigger_ui(audio::UiCue::kCancel);
                  } else if ((k == SDLK_RETURN || k == SDLK_KP_ENTER || k == SDLK_SPACE) && !e.key.repeat) {
                    app.audio_host.trigger_ui(audio::UiCue::kAccept);
                    confirm();
                  } else if (k == SDLK_UP || k == SDLK_W) {
                    settings_page.move(-1);
                    app.audio_host.trigger_ui(audio::UiCue::kMove);
                  } else if (k == SDLK_DOWN || k == SDLK_S) {
                    settings_page.move(1);
                    app.audio_host.trigger_ui(audio::UiCue::kMove);
                  } else if (k == SDLK_Q) {
                    settings_page.switch_tab(-1);
                    app.audio_host.trigger_ui(audio::UiCue::kMove);
                  } else if (k == SDLK_M && !e.key.repeat) {
                    mods_page.open(app.mods_session);  // F6 > MODS
                    app.audio_host.trigger_ui(audio::UiCue::kAccept);
                  } else if (k == SDLK_P && !e.key.repeat) {
                    flush_async_saves();
                    save_page.open(app.save_session, app.save_session.sync_report().conflict
                                                     ? carview::SaveProfilePage::Tab::kSync
                                                     : carview::SaveProfilePage::Tab::kBackups);
                    app.audio_host.trigger_ui(audio::UiCue::kAccept);
                  } else if (k == SDLK_E || k == SDLK_TAB) {
                    settings_page.switch_tab((e.key.mod & SDL_KMOD_SHIFT) ? -1 : +1);
                    app.audio_host.trigger_ui(audio::UiCue::kMove);
                  } else if (k == SDLK_LEFT || k == SDLK_A) {
                    settings_page.step(-1);
                    apply_live();
                    app.audio_host.trigger_ui(audio::UiCue::kMove);
                  } else if (k == SDLK_RIGHT || k == SDLK_D) {
                    settings_page.step(1);
                    apply_live();
                    app.audio_host.trigger_ui(audio::UiCue::kMove);
                  }
                }
              }
              if (e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN && settings_page.capturing_key()) {
                const auto b = e.gbutton.button;
                if (b == SDL_GAMEPAD_BUTTON_EAST || b == SDL_GAMEPAD_BUTTON_START) {
                  settings_page.cancel_rebind();
                  app.audio_host.trigger_ui(audio::UiCue::kCancel);
                }
              } else if (e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN && !settings_page.capturing_key()) {
                const auto b = e.gbutton.button;
                if (b == SDL_GAMEPAD_BUTTON_START || b == SDL_GAMEPAD_BUTTON_EAST) {
                  close_settings();
                  app.audio_host.trigger_ui(audio::UiCue::kCancel);
                } else if (b == SDL_GAMEPAD_BUTTON_SOUTH) {
                  app.audio_host.trigger_ui(audio::UiCue::kAccept);
                  confirm();
                } else if (b == SDL_GAMEPAD_BUTTON_DPAD_UP) {
                  settings_page.move(-1);
                  app.audio_host.trigger_ui(audio::UiCue::kMove);
                } else if (b == SDL_GAMEPAD_BUTTON_DPAD_DOWN) {
                  settings_page.move(1);
                  app.audio_host.trigger_ui(audio::UiCue::kMove);
                } else if (b == SDL_GAMEPAD_BUTTON_LEFT_SHOULDER) {
                  settings_page.switch_tab(-1);
                  app.audio_host.trigger_ui(audio::UiCue::kMove);
                } else if (b == SDL_GAMEPAD_BUTTON_WEST) {
                  mods_page.open(app.mods_session);  // F6 > MODS
                  app.audio_host.trigger_ui(audio::UiCue::kAccept);
                } else if (b == SDL_GAMEPAD_BUTTON_NORTH) {
                  flush_async_saves();
                  save_page.open(app.save_session, app.save_session.sync_report().conflict
                                                   ? carview::SaveProfilePage::Tab::kSync
                                                   : carview::SaveProfilePage::Tab::kBackups);
                  app.audio_host.trigger_ui(audio::UiCue::kAccept);
                } else if (b == SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER) {
                  settings_page.switch_tab(1);
                  app.audio_host.trigger_ui(audio::UiCue::kMove);
                } else if (b == SDL_GAMEPAD_BUTTON_DPAD_LEFT) {
                  settings_page.step(-1);
                  apply_live();
                  app.audio_host.trigger_ui(audio::UiCue::kMove);
                } else if (b == SDL_GAMEPAD_BUTTON_DPAD_RIGHT) {
                  settings_page.step(1);
                  apply_live();
                  app.audio_host.trigger_ui(audio::UiCue::kMove);
                }
              }
              if (!settings_page.capturing_key()) {
                if (e.type == SDL_EVENT_MOUSE_MOTION) {
                  carview::ui::HitZone hz{};
                  if (ui_mouse_hit(e.motion.x, e.motion.y, hz) &&
                      (hz.group == carview::ui::kHitRow || hz.group == carview::ui::kHitStepLeft ||
                       hz.group == carview::ui::kHitStepRight) &&
                      hz.index >= 0 && settings_page.selected() != hz.index) {
                    settings_page.select_row(hz.index);
                    app.audio_host.trigger_ui(audio::UiCue::kMove);
                  }
                }
                if (e.type == SDL_EVENT_MOUSE_BUTTON_DOWN) {
                  if (e.button.button == SDL_BUTTON_RIGHT) {
                    close_settings();
                    app.audio_host.trigger_ui(audio::UiCue::kCancel);
                  } else if (e.button.button == SDL_BUTTON_LEFT) {
                    carview::ui::HitZone hz{};
                    if (ui_mouse_hit(e.button.x, e.button.y, hz)) {
                      if (hz.group == carview::ui::kHitTab) {
                        settings_page.select_tab(hz.index);
                        app.audio_host.trigger_ui(audio::UiCue::kMove);
                      } else if (hz.group == carview::ui::kHitStepLeft) {
                        settings_page.select_row(hz.index);
                        settings_page.step(-1);
                        apply_live();
                        app.audio_host.trigger_ui(audio::UiCue::kMove);
                      } else if (hz.group == carview::ui::kHitStepRight) {
                        settings_page.select_row(hz.index);
                        settings_page.step(1);
                        apply_live();
                        app.audio_host.trigger_ui(audio::UiCue::kMove);
                      } else if (hz.group == carview::ui::kHitRow) {
                        settings_page.select_row(hz.index);
                        if (settings_page.on_rebind_row() || settings_page.on_save_line()) {
                          app.audio_host.trigger_ui(audio::UiCue::kAccept);
                          confirm();
                        } else {
                          const auto ui_pt = window_to_ui_coords(e.button.x, e.button.y);
                          const int dir = (ui_pt.x < hz.x0 + 0.55f * (hz.x1 - hz.x0)) ? -1 : +1;
                          settings_page.step(dir);
                          apply_live();
                          app.audio_host.trigger_ui(audio::UiCue::kMove);
                        }
                      } else if (hz.group == carview::ui4::kHitButton) {
                        // Matches draw_settings_ui4() bar: 0=DPAD_LR CHANGE, 1=LB CATEGORY,
                        // 2=A CONFIRM, 3=X MODS, 4=Y SAVES/SYNC, 5=B BACK.
                        if (hz.index == 0) {
                          settings_page.step(1);
                          apply_live();
                          app.audio_host.trigger_ui(audio::UiCue::kMove);
                        } else if (hz.index == 1) {
                          settings_page.switch_tab(1);
                          app.audio_host.trigger_ui(audio::UiCue::kMove);
                        } else if (hz.index == 2) {
                          app.audio_host.trigger_ui(audio::UiCue::kAccept);
                          confirm();
                        } else if (hz.index == 3) {
                          mods_page.open(app.mods_session);
                          app.audio_host.trigger_ui(audio::UiCue::kAccept);
                        } else if (hz.index == 4) {
                          flush_async_saves();
                          save_page.open(app.save_session, app.save_session.sync_report().conflict
                                                           ? carview::SaveProfilePage::Tab::kSync
                                                           : carview::SaveProfilePage::Tab::kBackups);
                          app.audio_host.trigger_ui(audio::UiCue::kAccept);
                        } else if (hz.index == 5) {
                          close_settings();
                          app.audio_host.trigger_ui(audio::UiCue::kCancel);
                        }
                      }
                    }
                  }
                }
                if (e.type == SDL_EVENT_MOUSE_WHEEL) {
                  if (e.wheel.y > 0) settings_page.move(-1);
                  else if (e.wheel.y < 0) settings_page.move(1);
                  app.audio_host.trigger_ui(audio::UiCue::kMove);
                }
              }
              return (e.type != SDL_EVENT_GAMEPAD_ADDED && e.type != SDL_EVENT_GAMEPAD_REMOVED && e.type != SDL_EVENT_JOYSTICK_ADDED && e.type != SDL_EVENT_JOYSTICK_REMOVED);
            }
            // The career page & sponsor challenges board: supports keyboard, gamepad, and full mouse UX.
            // MY PROFILE > STATS on H_STATISTICS: LB and RB the tabs, B back.
            if (career_page.is_open() && stats_tab >= 0) {
              auto tab = [&](int by) {
                stats_tab = (stats_tab + by + carview::kStatsTabCount) % carview::kStatsTabCount;
                app.audio_host.trigger_ui(audio::UiCue::kMove);
              };
              auto back = [&]() {
                career_page.close();
                stats_tab = -1;
                app.audio_host.trigger_ui(audio::UiCue::kCancel);
              };
              if (e.type == SDL_EVENT_KEY_DOWN && !e.key.repeat) {
                const SDL_Keycode k = e.key.key;
                if (k == SDLK_ESCAPE || k == SDLK_BACKSPACE) back();
                else if (k == SDLK_Q || k == SDLK_LEFT || k == SDLK_A || k == SDLK_PAGEUP) tab(-1);
                else if (k == SDLK_E || k == SDLK_RIGHT || k == SDLK_D || k == SDLK_PAGEDOWN || k == SDLK_TAB)
                  tab((e.key.mod & SDL_KMOD_SHIFT) && k == SDLK_TAB ? -1 : 1);
              }
              if (e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN) {
                const auto b = e.gbutton.button;
                if (b == SDL_GAMEPAD_BUTTON_EAST || b == SDL_GAMEPAD_BUTTON_START) back();
                else if (b == SDL_GAMEPAD_BUTTON_LEFT_SHOULDER) tab(-1);
                else if (b == SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER) tab(1);
              }
              if (e.type == SDL_EVENT_MOUSE_BUTTON_DOWN) {
                carview::ui::HitZone hz{};
                if (e.button.button == SDL_BUTTON_RIGHT) back();
                else if (e.button.button == SDL_BUTTON_LEFT && ui_mouse_hit(e.button.x, e.button.y, hz)) {
                  if (hz.group == carview::ui::kHitTab) tab(hz.index == 0 ? -1 : 1);
                  else if (hz.group == carview::ui4::kHitButton && hz.index == 0) back();
                }
              }
              if (e.type == SDL_EVENT_MOUSE_WHEEL && e.wheel.y != 0) tab(e.wheel.y > 0 ? -1 : 1);
              return (e.type != SDL_EVENT_GAMEPAD_ADDED && e.type != SDL_EVENT_GAMEPAD_REMOVED &&
                      e.type != SDL_EVENT_JOYSTICK_ADDED && e.type != SDL_EVENT_JOYSTICK_REMOVED);
            }
            if (career_page.is_open()) {
              const int n_sponsors = app.have_skills_data ? int(app.skills_data.sponsor_challenges.size()) : 0;
              auto note_career_tab = [&]() {
                if (career_page.active_tab() == carview::CareerTab::kContentPacks &&
                    (app.saved.ach.festival_venues & drive::AchievementSignals::kMarketplace) == 0u) {
                  app.saved.ach.festival_venues |= drive::AchievementSignals::kMarketplace;
                  save_due = true;
                }
              };
              auto close_or_back = [&]() {
                if (career_page.active_tab() != carview::CareerTab::kProgress) {
                  career_page.set_tab(carview::CareerTab::kProgress);
                } else {
                  career_page.close();
                  if (!hub_menu.open() && hub_menu_from_pause) {
                    menu.open = true;
                    menu.screen = garage_pause_screen;
                    menu.selected = garage_pause_selected;
                    menu.shown_selected = -1;
                    hub_menu_from_pause = false;
                  }
                }
                app.audio_host.trigger_ui(audio::UiCue::kCancel);
              };
              if (e.type == SDL_EVENT_KEY_DOWN) {
                const SDL_Keycode k = e.key.key;
                if (k == SDLK_ESCAPE && !e.key.repeat) close_or_back();
                else if (k == SDLK_Q && !e.key.repeat) {
                  career_page.switch_tab(-1);
                  note_career_tab();
                  app.audio_host.trigger_ui(audio::UiCue::kMove);
                } else if ((k == SDLK_E || k == SDLK_TAB) && !e.key.repeat) {
                  career_page.switch_tab((e.key.mod & SDL_KMOD_SHIFT) ? -1 : +1);
                  note_career_tab();
                  app.audio_host.trigger_ui(audio::UiCue::kMove);
                } else if (k == SDLK_UP || k == SDLK_W) {
                  if (career_page.show_sponsors()) career_page.move_sponsor(-1, n_sponsors);
                  else career_page.move(-1);
                  app.audio_host.trigger_ui(audio::UiCue::kMove);
                } else if (k == SDLK_DOWN || k == SDLK_S) {
                  if (career_page.show_sponsors()) career_page.move_sponsor(1, n_sponsors);
                  else career_page.move(1);
                  app.audio_host.trigger_ui(audio::UiCue::kMove);
                }
              }
              if (e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN) {
                const auto b = e.gbutton.button;
                if (b == SDL_GAMEPAD_BUTTON_START || b == SDL_GAMEPAD_BUTTON_EAST) close_or_back();
                else if (b == SDL_GAMEPAD_BUTTON_LEFT_SHOULDER) {
                  career_page.switch_tab(-1);
                  note_career_tab();
                  app.audio_host.trigger_ui(audio::UiCue::kMove);
                } else if (b == SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER) {
                  career_page.switch_tab(+1);
                  note_career_tab();
                  app.audio_host.trigger_ui(audio::UiCue::kMove);
                } else if (b == SDL_GAMEPAD_BUTTON_DPAD_UP) {
                  if (career_page.show_sponsors()) career_page.move_sponsor(-1, n_sponsors);
                  else career_page.move(-1);
                  app.audio_host.trigger_ui(audio::UiCue::kMove);
                } else if (b == SDL_GAMEPAD_BUTTON_DPAD_DOWN) {
                  if (career_page.show_sponsors()) career_page.move_sponsor(1, n_sponsors);
                  else career_page.move(1);
                  app.audio_host.trigger_ui(audio::UiCue::kMove);
                }
              }
              if (e.type == SDL_EVENT_MOUSE_MOTION) {
                carview::ui::HitZone hz{};
                if (ui_mouse_hit(e.motion.x, e.motion.y, hz) && hz.group == carview::ui::kHitRow && hz.index >= 0) {
                  if (career_page.show_sponsors()) {
                    if (career_page.sponsor_selected() != hz.index && hz.index < n_sponsors) {
                      career_page.select_sponsor(hz.index, n_sponsors);
                      app.audio_host.trigger_ui(audio::UiCue::kMove);
                    }
                  } else if (career_page.visible_selected() != hz.index) {
                    career_page.select_visible(hz.index);
                    app.audio_host.trigger_ui(audio::UiCue::kMove);
                  }
                }
              }
              if (e.type == SDL_EVENT_MOUSE_BUTTON_DOWN) {
                if (e.button.button == SDL_BUTTON_RIGHT) {
                  close_or_back();
                } else if (e.button.button == SDL_BUTTON_LEFT) {
                  carview::ui::HitZone hz{};
                  if (ui_mouse_hit(e.button.x, e.button.y, hz)) {
                    if (hz.group == carview::ui::kHitTab && hz.index >= 0) {
                      if (career_page.active_tab() == carview::CareerTab::kStats &&
                          carview::SceneScreen(carview::kStatsScene).ok()) {
                        career_page.switch_tab(hz.index == 0 ? -1 : +1);
                      } else if (hz.index < int(carview::CareerTab::kCount)) {
                        career_page.set_tab(carview::CareerTab(hz.index));
                      }
                      note_career_tab();
                      app.audio_host.trigger_ui(audio::UiCue::kMove);
                    } else if (hz.group == carview::ui::kHitRow && hz.index >= 0) {
                      if (career_page.show_sponsors()) career_page.select_sponsor(hz.index, n_sponsors);
                      else career_page.select_visible(hz.index);
                      app.audio_host.trigger_ui(audio::UiCue::kAccept);
                    } else if (hz.group == carview::ui4::kHitButton) {
                      if ((career_page.active_tab() == carview::CareerTab::kStats &&
                           carview::SceneScreen(carview::kStatsScene).ok()) ||
                          (career_page.active_tab() == carview::CareerTab::kSponsorChallenges &&
                           carview::SceneScreen(carview::kSponsorScene).ok())) {
                        if (hz.index == 0) close_or_back();
                      } else {
                        if (hz.index == 0) {
                          career_page.switch_tab(-1);
                          note_career_tab();
                          app.audio_host.trigger_ui(audio::UiCue::kMove);
                        } else if (hz.index == 1) {
                          career_page.switch_tab(+1);
                          note_career_tab();
                          app.audio_host.trigger_ui(audio::UiCue::kMove);
                        } else if (hz.index >= 2) {
                          close_or_back();
                        }
                      }
                    }
                  }
                }
              }
              if (e.type == SDL_EVENT_MOUSE_WHEEL) {
                const int dir = e.wheel.y > 0 ? -1 : +1;
                if (career_page.show_sponsors()) career_page.move_sponsor(dir, n_sponsors);
                else career_page.move(dir);
                app.audio_host.trigger_ui(audio::UiCue::kMove);
              }
              return (e.type != SDL_EVENT_GAMEPAD_ADDED && e.type != SDL_EVENT_GAMEPAD_REMOVED && e.type != SDL_EVENT_JOYSTICK_ADDED && e.type != SDL_EVENT_JOYSTICK_REMOVED);
            }
            // The H_GENERIC lists (MY PROFILE, OPTIONS, the workshop, the paint
            // booth, photo mode): up/down, A opens the row, B backs out (to
            // the pause menu when it opened them), X the menu's engine extra.
            if (hub_menu.open() && !menu.open && !achievements.screen_open() && !photo_mode.active()) {
              const int n_rows = int(carview::hub_menu_rows(hub_menu.top()).size());
              auto move_sel = [&](int by) {
                hub_menu.move(by);
                app.audio_host.trigger_ui(audio::UiCue::kVscroll);
              };
              auto back = [&]() {
                if (!hub_menu.back() && hub_menu_from_pause) {
                  menu.open = true;
                  menu.screen = garage_pause_screen;
                  menu.selected = garage_pause_selected;
                  menu.shown_selected = -1;
                }
                if (!hub_menu.open()) hub_menu_from_pause = false;
                app.audio_host.trigger_ui(audio::UiCue::kCancel);
              };
              auto resume = [&]() {
                hub_menu.close();
                hub_menu_from_pause = false;
                app.audio_host.trigger_ui(audio::UiCue::kUnPause);
              };
              if (e.type == SDL_EVENT_KEY_DOWN) {
                const SDL_Keycode k = e.key.key;
                if (k == SDLK_ESCAPE && !e.key.repeat) back();
                else if (k == SDLK_UP || k == SDLK_W) move_sel(-1);
                else if (k == SDLK_DOWN || k == SDLK_S) move_sel(1);
                else if ((k == SDLK_RETURN || k == SDLK_KP_ENTER || k == SDLK_SPACE) && !e.key.repeat)
                  hub_menu_choose(false);
              }
              if (e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN) {
                const auto b = e.gbutton.button;
                if (b == SDL_GAMEPAD_BUTTON_START) resume();
                else if (b == SDL_GAMEPAD_BUTTON_EAST) back();
                else if (b == SDL_GAMEPAD_BUTTON_DPAD_UP) move_sel(-1);
                else if (b == SDL_GAMEPAD_BUTTON_DPAD_DOWN) move_sel(1);
                else if (b == SDL_GAMEPAD_BUTTON_SOUTH) hub_menu_choose(false);
              }
              if (e.type == SDL_EVENT_MOUSE_MOTION) {
                carview::ui::HitZone hz{};
                if (ui_mouse_hit(e.motion.x, e.motion.y, hz) && hz.group == carview::ui::kHitRow && hz.index >= 0 &&
                    hz.index < n_rows && hub_menu.selected() != hz.index) {
                  hub_menu.select(hz.index);
                  app.audio_host.trigger_ui(audio::UiCue::kVscroll);
                }
              }
              if (e.type == SDL_EVENT_MOUSE_BUTTON_DOWN) {
                if (e.button.button == SDL_BUTTON_RIGHT) {
                  back();
                } else if (e.button.button == SDL_BUTTON_LEFT) {
                  carview::ui::HitZone hz{};
                  if (ui_mouse_hit(e.button.x, e.button.y, hz)) {
                    if (hz.group == carview::ui::kHitRow && hz.index >= 0 && hz.index < n_rows) {
                      hub_menu.select(hz.index);
                      hub_menu_choose(false);
                    } else if (hz.group == carview::ui4::kHitButton) {
                      // The help bar: A SELECT, B BACK.
                      if (hz.index == 0) hub_menu_choose(false);
                      else if (hz.index == 1) back();
                    }
                  }
                }
              }
              if (e.type == SDL_EVENT_MOUSE_WHEEL) {
                if (e.wheel.y > 0) move_sel(-1);
                else if (e.wheel.y < 0) move_sel(1);
              }
              return (e.type != SDL_EVENT_GAMEPAD_ADDED && e.type != SDL_EVENT_GAMEPAD_REMOVED && e.type != SDL_EVENT_JOYSTICK_ADDED && e.type != SDL_EVENT_JOYSTICK_REMOVED);
            }
            // The pause menu takes the keys and buttons while open: its unified
            // rows and the subscreens it opens (B returns).
            if (menu.open) {
              using PScreen = PauseMenu::Screen;
              const bool on_rows = menu.screen == PScreen::kList;
              const bool on_network = menu.screen == PScreen::kMultiplayer;
              const int n_sponsors = app.have_skills_data ? int(app.skills_data.sponsor_challenges.size()) : 0;
              auto move_sel = [&](int by) {
                if (on_rows) menu.move(by);
                else if (menu.screen == PScreen::kSponsorChallenges && n_sponsors > 0)
                  menu.sponsor_selected = carview::wrap_row(menu.sponsor_selected, by, n_sponsors);
                else if (on_network) {
#ifdef __ANDROID__
                  netplay_menu_selection = std::clamp(netplay_menu_selection + by, 0, 8);
                  const bool text_row = netplay_menu_selection == 2 || netplay_menu_selection == 3 ||
                                        netplay_menu_selection == 5;
#else
                  netplay_menu_selection = std::clamp(netplay_menu_selection + by, 0, 5);
                  const bool text_row = netplay_menu_selection == 2 || netplay_menu_selection == 3;
#endif
                  if (netplay_text_input && !text_row) {
                    if (app.window) SDL_StopTextInput(app.window);
                    netplay_text_input = false;
                  }
                } else return;
                app.audio_host.trigger_ui(audio::UiCue::kVscroll);
              };
              auto accept = [&]() {
                // The popups over the rows: A confirms QUIT, or closes the
                // NO NETWORK ACCESS popup.
                if (on_network) {
                  app.audio_host.trigger_ui(audio::UiCue::kAccept);
#ifdef __ANDROID__
                  const bool text_row = netplay_menu_selection == 2 || netplay_menu_selection == 3 ||
                                        netplay_menu_selection == 5;
#else
                  const bool text_row = netplay_menu_selection == 2 || netplay_menu_selection == 3;
#endif
                  if (netplay_text_input && !text_row) {
                    if (app.window) SDL_StopTextInput(app.window);
                    netplay_text_input = false;
                  }
                  std::string err;
                  if (netplay_menu_selection == 0) netplay_host(&err);
#ifdef __ANDROID__
                  else if (netplay_menu_selection == 1) netplay_auto(&err);
#endif
                  else if (netplay_menu_selection == 2 || netplay_menu_selection == 3
#ifdef __ANDROID__
                           || netplay_menu_selection == 5
#endif
                  ) {
                    if (app.window && !netplay_text_input) SDL_StartTextInput(app.window);
                    netplay_text_input = true;
                  } else if (netplay_menu_selection == 4) netplay_join(&err);
#ifdef __ANDROID__
                  else if (netplay_menu_selection == 6) netplay_host(&err, true);
                  else if (netplay_menu_selection == 7) netplay_join(&err, true);
                  else if (netplay_menu_selection == 8) netplay_disconnect();
#else
                  else if (netplay_menu_selection == 5) netplay_disconnect();
#endif
                  return;
                }
                if (menu.screen == PScreen::kConfirm) {
                  app.audio_host.trigger_ui(audio::UiCue::kAccept);
                  confirm_pause_popup();
                  return;
                }
                if (menu.screen == PScreen::kOffline) {
                  pause_back();
                  return;
                }
                if (!on_rows) return;
                app.audio_host.trigger_ui(audio::UiCue::kAccept);
                choose();
              };
              auto resume = [&]() {
                if (netplay_text_input && app.window) SDL_StopTextInput(app.window);
                netplay_text_input = false;
                menu.open = false;
                menu.screen = PScreen::kList;
                app.audio_host.trigger_ui(audio::UiCue::kUnPause);
              };
              const bool difficulty = on_rows && menu.selected_action() == PauseMenu::kDifficulty;
              if (e.type == SDL_EVENT_TEXT_INPUT && on_network && netplay_text_input) {
                std::string& dst = netplay_menu_selection == 2 ? netplay_address
#ifdef __ANDROID__
                                   : netplay_menu_selection == 5 ? netplay_relay_address
#endif
                                   : netplay_code;
                const size_t limit = netplay_menu_selection == 3 ? 16u : 15u;
                for (const char* c = e.text.text; c && *c && dst.size() < limit; ++c) {
                  const unsigned char ch = static_cast<unsigned char>(*c);
                  if ((netplay_menu_selection != 3 && ((ch >= '0' && ch <= '9') || ch == '.' )) ||
                      (netplay_menu_selection == 3 && std::isxdigit(ch))) dst.push_back(char(std::toupper(ch)));
                }
              }
              if (e.type == SDL_EVENT_KEY_DOWN) {
                const SDL_Keycode k = e.key.key;
                if (on_network && netplay_text_input && k == SDLK_BACKSPACE) {
                  std::string& dst = netplay_menu_selection == 2 ? netplay_address
#ifdef __ANDROID__
                                     : netplay_menu_selection == 5 ? netplay_relay_address
#endif
                                     : netplay_code;
                  if (!dst.empty()) dst.pop_back();
                } else if (k == SDLK_ESCAPE && !e.key.repeat) {
                  pause_back();
                } else if (k == SDLK_UP || k == SDLK_W) {
                  move_sel(-1);
                } else if (k == SDLK_DOWN || k == SDLK_S) {
                  move_sel(1);
                } else if (difficulty && (k == SDLK_LEFT || k == SDLK_A)) {
                  cycle_difficulty(-1);
                } else if (difficulty && (k == SDLK_RIGHT || k == SDLK_D)) {
                  cycle_difficulty(+1);
                } else if ((k == SDLK_RETURN || k == SDLK_KP_ENTER || k == SDLK_SPACE) && !e.key.repeat) {
                  accept();
                }
              }
              if (e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN) {
                const auto b = e.gbutton.button;
                if (b == SDL_GAMEPAD_BUTTON_START) {
                  resume();
                } else if (b == SDL_GAMEPAD_BUTTON_EAST) {
                  pause_back();
                } else if (b == SDL_GAMEPAD_BUTTON_DPAD_UP) {
                  move_sel(-1);
                } else if (b == SDL_GAMEPAD_BUTTON_DPAD_DOWN) {
                  move_sel(1);
                } else if (difficulty && b == SDL_GAMEPAD_BUTTON_DPAD_LEFT) {
                  cycle_difficulty(-1);
                } else if (difficulty && b == SDL_GAMEPAD_BUTTON_DPAD_RIGHT) {
                  cycle_difficulty(+1);
                } else if (b == SDL_GAMEPAD_BUTTON_SOUTH) {
                  accept();
                }
              }
              if (e.type == SDL_EVENT_MOUSE_MOTION && (on_rows || on_network)) {
                carview::ui::HitZone hz{};
                const int n_menu = int(menu.rows().size());
                if (ui_mouse_hit(e.motion.x, e.motion.y, hz) && hz.group == carview::ui::kHitRow && hz.index >= 0) {
                  if (on_rows && hz.index < n_menu && menu.selected != hz.index) {
                    menu.selected = hz.index;
                    app.audio_host.trigger_ui(audio::UiCue::kVscroll);
                  } else if (on_network &&
#ifdef __ANDROID__
                             hz.index < 9
#else
                             hz.index < 6
#endif
                             && netplay_menu_selection != hz.index) {
                    netplay_menu_selection = hz.index;
                    if (netplay_text_input && netplay_menu_selection != 2 && netplay_menu_selection != 3
#ifdef __ANDROID__
                        && netplay_menu_selection != 5
#endif
                    ) {
                      if (app.window) SDL_StopTextInput(app.window);
                      netplay_text_input = false;
                    }
                    app.audio_host.trigger_ui(audio::UiCue::kVscroll);
                  }
                }
              }
              if (e.type == SDL_EVENT_MOUSE_BUTTON_DOWN) {
                if (e.button.button == SDL_BUTTON_RIGHT) {
                  pause_back();
                } else if (e.button.button == SDL_BUTTON_LEFT) {
                  carview::ui::HitZone hz{};
                  const int n_menu = int(menu.rows().size());
                  if (ui_mouse_hit(e.button.x, e.button.y, hz)) {
                    if (on_rows && hz.group == carview::ui::kHitRow && hz.index >= 0 && hz.index < n_menu) {
                      menu.selected = hz.index;
                      accept();
                    } else if (on_network && hz.group == carview::ui::kHitRow && hz.index >= 0 &&
#ifdef __ANDROID__
                               hz.index < 9
#else
                               hz.index < 6
#endif
                    ) {
                      netplay_menu_selection = hz.index;
                      accept();
                    } else if (hz.group == carview::ui4::kHitButton) {
                      // The help bar: rows A SELECT, B RESUME/BACK;
                      // the screens B BACK.
                      if (menu.popup_open() && hz.index == 0) accept();
                      else if (!on_rows || hz.index == 1) pause_back();
                      else if (hz.index == 0) accept();
                    }
                  }
                }
              }
              if (e.type == SDL_EVENT_MOUSE_WHEEL) {
                if (e.wheel.y > 0) move_sel(-1);
                else if (e.wheel.y < 0) move_sel(1);
              }
              return (e.type != SDL_EVENT_GAMEPAD_ADDED && e.type != SDL_EVENT_GAMEPAD_REMOVED && e.type != SDL_EVENT_JOYSTICK_ADDED && e.type != SDL_EVENT_JOYSTICK_REMOVED);
            }
            if (achievements.screen_open()) {
              auto close_achievements = [&]() {
                achievements.close_screen();
                achievements.save_state(achievements_path);
                if (!hub_menu.open() && hub_menu_from_pause) {
                  menu.open = true;
                  menu.screen = garage_pause_screen;
                  menu.selected = garage_pause_selected;
                  menu.shown_selected = -1;
                  hub_menu_from_pause = false;
                }
                app.audio_host.trigger_ui(audio::UiCue::kCancel);
              };
              if (e.type == SDL_EVENT_KEY_DOWN) {
                const SDL_Keycode k = e.key.key;
                if ((k == SDLK_ESCAPE || k == SDLK_F7) && !e.key.repeat) {
                  close_achievements();
                } else if (k == SDLK_LEFT || k == SDLK_A) {
                  achievements.move_focus(-1, 0);
                  app.audio_host.trigger_ui(audio::UiCue::kMove);
                } else if (k == SDLK_RIGHT || k == SDLK_D) {
                  achievements.move_focus(+1, 0);
                  app.audio_host.trigger_ui(audio::UiCue::kMove);
                } else if (k == SDLK_UP || k == SDLK_W) {
                  achievements.move_focus(0, -1);
                  app.audio_host.trigger_ui(audio::UiCue::kMove);
                } else if (k == SDLK_DOWN || k == SDLK_S) {
                  achievements.move_focus(0, +1);
                  app.audio_host.trigger_ui(audio::UiCue::kMove);
                } else if (k == SDLK_Q) {
                  achievements.switch_tab(-1);
                  app.audio_host.trigger_ui(audio::UiCue::kMove);
                } else if (k == SDLK_E || k == SDLK_TAB) {
                  achievements.switch_tab((e.key.mod & SDL_KMOD_SHIFT) ? -1 : +1);
                  app.audio_host.trigger_ui(audio::UiCue::kMove);
                } else if (k == SDLK_R && !e.key.repeat) {
                  achievements.cycle_sort();
                  app.audio_host.trigger_ui(audio::UiCue::kMove);
                } else if ((k == SDLK_T || k == SDLK_RETURN || k == SDLK_KP_ENTER || k == SDLK_SPACE) && !e.key.repeat) {
                  achievements.toggle_track_focused();
                  achievements.save_state(achievements_path);
                  app.audio_host.trigger_ui(audio::UiCue::kAccept);
                } else if (k == SDLK_F8 && !e.key.repeat) {
                  pending_shot = PendingShot::kF8;
                  host.renderer.request_capture(true);
                }
              }
              if (e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN) {
                const auto b = e.gbutton.button;
                if (b == SDL_GAMEPAD_BUTTON_EAST || b == SDL_GAMEPAD_BUTTON_START) {
                  close_achievements();
                } else if (b == SDL_GAMEPAD_BUTTON_DPAD_LEFT) {
                  achievements.move_focus(-1, 0);
                  app.audio_host.trigger_ui(audio::UiCue::kMove);
                } else if (b == SDL_GAMEPAD_BUTTON_DPAD_RIGHT) {
                  achievements.move_focus(+1, 0);
                  app.audio_host.trigger_ui(audio::UiCue::kMove);
                } else if (b == SDL_GAMEPAD_BUTTON_DPAD_UP) {
                  achievements.move_focus(0, -1);
                  app.audio_host.trigger_ui(audio::UiCue::kMove);
                } else if (b == SDL_GAMEPAD_BUTTON_DPAD_DOWN) {
                  achievements.move_focus(0, +1);
                  app.audio_host.trigger_ui(audio::UiCue::kMove);
                } else if (b == SDL_GAMEPAD_BUTTON_LEFT_SHOULDER) {
                  achievements.switch_tab(-1);
                  app.audio_host.trigger_ui(audio::UiCue::kMove);
                } else if (b == SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER) {
                  achievements.switch_tab(+1);
                  app.audio_host.trigger_ui(audio::UiCue::kMove);
                } else if (b == SDL_GAMEPAD_BUTTON_NORTH) {
                  achievements.cycle_sort();
                  app.audio_host.trigger_ui(audio::UiCue::kMove);
                } else if (b == SDL_GAMEPAD_BUTTON_WEST || b == SDL_GAMEPAD_BUTTON_SOUTH) {
                  achievements.toggle_track_focused();
                  achievements.save_state(achievements_path);
                  app.audio_host.trigger_ui(audio::UiCue::kAccept);
                }
              }
              if (e.type == SDL_EVENT_MOUSE_MOTION) {
                carview::ui::HitZone hz{};
                if (ui_mouse_hit(e.motion.x, e.motion.y, hz) && hz.group == carview::ui::kHitRow && hz.index >= 0 &&
                    achievements.focus_index() != hz.index) {
                  achievements.select_focus_index(hz.index);
                  app.audio_host.trigger_ui(audio::UiCue::kMove);
                }
              }
              if (e.type == SDL_EVENT_MOUSE_BUTTON_DOWN) {
                if (e.button.button == SDL_BUTTON_RIGHT) {
                  close_achievements();
                } else if (e.button.button == SDL_BUTTON_LEFT) {
                  carview::ui::HitZone hz{};
                  if (ui_mouse_hit(e.button.x, e.button.y, hz)) {
                    if (hz.group == carview::ui::kHitTab && hz.index >= 0 &&
                        size_t(hz.index) < achievements.tabs().size()) {
                      achievements.select_tab(achievements.tabs()[size_t(hz.index)]);
                      app.audio_host.trigger_ui(audio::UiCue::kMove);
                    } else if (hz.group == carview::ui::kHitRow && hz.index >= 0) {
                      achievements.select_focus_index(hz.index);
                      achievements.toggle_track_focused();
                      achievements.save_state(achievements_path);
                      app.audio_host.trigger_ui(audio::UiCue::kAccept);
                    } else if (hz.group == carview::ui4::kHitButton) {
                      if (hz.index == 0) {
                        achievements.toggle_track_focused();
                        achievements.save_state(achievements_path);
                        app.audio_host.trigger_ui(audio::UiCue::kAccept);
                      } else if (hz.index == 1) {
                        achievements.switch_tab(+1);
                        app.audio_host.trigger_ui(audio::UiCue::kMove);
                      } else if (hz.index == 2) {
                        achievements.cycle_sort();
                        app.audio_host.trigger_ui(audio::UiCue::kMove);
                      } else if (hz.index == 3) {
                        close_achievements();
                      }
                    }
                  }
                }
              }
              if (e.type == SDL_EVENT_MOUSE_WHEEL) {
                achievements.move_focus(0, e.wheel.y > 0 ? -1 : +1);
                app.audio_host.trigger_ui(audio::UiCue::kMove);
              }
              return (e.type != SDL_EVENT_GAMEPAD_ADDED && e.type != SDL_EVENT_GAMEPAD_REMOVED && e.type != SDL_EVENT_JOYSTICK_ADDED && e.type != SDL_EVENT_JOYSTICK_REMOVED);
            }
            if (photo_mode.active()) {
              auto snap_photo = [&]() {
                int cw = 0, ch = 0;
#ifdef __EMSCRIPTEN__
                {
                  uint32_t wcw = 0, wch = 0;
                  shift_wgpu_get_canvas_size(&wcw, &wch);
                  cw = int(wcw);
                  ch = int(wch);
                }
#else
                SDL_GetWindowSizeInPixels(app.window, &cw, &ch);
#endif
                if (cw > 0 && ch > 0) {
                  app.audio_host.trigger_ui(audio::UiCue::kPhotoShutter);
                  // R3-CAM-16: Fire Horizon Promo spotting immediately on shutter capture across
                  // all visible cars in frame (player, Race AI, Traffic, and roaming Festival AI).
                  const ShowroomFrame pframe = camera_view_frame(
                      photo_mode.camera().view(), info, vehicle, float(cw) / float(ch), host.renderer.reverse_z());
                  float cfw[16];
                  compute_clip_from_world(pframe, info, vehicle, cfw);
                  const auto promo =
                      promo_tracker.evaluate(cfw, photo_mode.camera().eye(), gather_promo_candidates(), true);
                  if (!promo.newly_spotted_ids.empty()) {
                    if (promo.credits_awarded > 0) {
                      const int64_t pcr = slice12.trainer.pacing.scale_credits(promo.credits_awarded);
                      app.career.credits += pcr;
                      app.career.total_winnings += pcr;
                    }
                    photo_mode.update_live_promo_preview(promo);
                    popup = {"HORIZON PROMO!",
                             std::to_string(promo.newly_spotted_ids.size()) + " NEW CAR(S) SPOTTED  (" +
                                 std::to_string(promo.total_spotted) + "/" + std::to_string(promo.total_cars) + ")",
                             vehicle.time(), -1, carview::ui::rgba(247, 255, 38)};
                    save_now("horizon promo");
                    eval_achievements(true);
                  }
#ifdef __EMSCRIPTEN__
                  shift_wgpu_request_canvas_download("shift-engine-photo.png");
                  photo_mode.notify_photo_saved(std::filesystem::path("shift-engine-photo.png"), promo);
                  notice = "PHOTO DOWNLOADING...";
                  notice_until = vehicle.time() + 2.5;
#else
                  photo_mode.begin_capture(uint32_t(cw), uint32_t(ch), 4);
                  pending_shot = PendingShot::kPhotoMode;
                  host.renderer.request_capture(false);
#endif
                  if (!app.race && app.pr_stunt_session.active()) pr_stunt_photo_pressed = true;
                }
              };
              auto exit_photo = [&]() {
                photo_mode.exit();
                if (!hub_menu.open() && hub_menu_from_pause) {
                  menu.open = true;
                  menu.screen = garage_pause_screen;
                  menu.selected = garage_pause_selected;
                  menu.shown_selected = -1;
                  hub_menu_from_pause = false;
                }
              };
              auto close_gallery = [&]() {
                photo_mode.close_gallery();
                // Pause -> Photo Mode -> View Photo keeps kPhotoSelect open underneath;
                // exit photo_mode so backing out returns directly to the Photo Mode menu.
                if (hub_menu.open()) photo_mode.exit();
              };
              if (photo_mode.gallery_open()) {
                if (e.type == SDL_EVENT_KEY_DOWN) {
                  const SDL_Keycode k = e.key.key;
                  if ((k == SDLK_ESCAPE || k == SDLK_G) && !e.key.repeat) close_gallery();
                  else if (k == SDLK_UP || k == SDLK_W) photo_mode.gallery_move(-1);
                  else if (k == SDLK_DOWN || k == SDLK_S) photo_mode.gallery_move(+1);
                  else if ((k == SDLK_DELETE || k == SDLK_X) && !e.key.repeat) photo_mode.gallery_delete_selected();
                } else if (e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN) {
                  const auto b = e.gbutton.button;
                  if (b == SDL_GAMEPAD_BUTTON_EAST || b == SDL_GAMEPAD_BUTTON_START) close_gallery();
                  else if (b == SDL_GAMEPAD_BUTTON_DPAD_UP) photo_mode.gallery_move(-1);
                  else if (b == SDL_GAMEPAD_BUTTON_DPAD_DOWN) photo_mode.gallery_move(+1);
                  else if (b == SDL_GAMEPAD_BUTTON_WEST) photo_mode.gallery_delete_selected();
                } else if (e.type == SDL_EVENT_MOUSE_BUTTON_DOWN) {
                  if (e.button.button == SDL_BUTTON_RIGHT) close_gallery();
                  else if (e.button.button == SDL_BUTTON_LEFT) {
                    carview::ui::HitZone hz{};
                    if (ui_mouse_hit(e.button.x, e.button.y, hz)) {
                      if (hz.group == carview::ui::kHitRow && hz.index >= 0) photo_mode.gallery_select(hz.index);
                      else if (hz.group == carview::ui4::kHitButton && hz.index == 0) photo_mode.gallery_delete_selected();
                      else if (hz.group == carview::ui4::kHitButton && hz.index == 1) close_gallery();
                    }
                  }
                } else if (e.type == SDL_EVENT_MOUSE_WHEEL) {
                  photo_mode.gallery_move(e.wheel.y > 0 ? -1 : +1);
                }
                return (e.type != SDL_EVENT_GAMEPAD_ADDED && e.type != SDL_EVENT_GAMEPAD_REMOVED &&
                        e.type != SDL_EVENT_JOYSTICK_ADDED && e.type != SDL_EVENT_JOYSTICK_REMOVED);
              }
              if (e.type == SDL_EVENT_KEY_DOWN) {
                const SDL_Keycode k = e.key.key;
                if (k == SDLK_ESCAPE) exit_photo();
                else if (k == SDLK_G && !e.key.repeat) photo_mode.open_gallery(photos_dir);
                else if (k == SDLK_TAB && !e.key.repeat) photo_mode.toggle_effects();
                else if ((k == SDLK_H || k == SDLK_F2) && !e.key.repeat) photo_mode.toggle_ui_hidden();
                else if (k == SDLK_UP) photo_mode.move_row(-1);
                else if (k == SDLK_DOWN) photo_mode.move_row(+1);
                else if (k == SDLK_LEFT) photo_mode.adjust_row(-1);
                else if (k == SDLK_RIGHT) photo_mode.adjust_row(+1);
                else if (k == SDLK_R && !e.key.repeat) photo_mode.effects().reset();
                else if (k == SDLK_F && !e.key.repeat) {
                  const drive::Vec3 pat = vehicle.position();
                  photo_mode.autofocus({pat.x, pat.y + 0.65, pat.z});
                } else if ((k == SDLK_RETURN || k == SDLK_KP_ENTER || k == SDLK_SPACE) && !e.key.repeat) {
                  snap_photo();
                } else if (k == SDLK_F8 && !e.key.repeat) {
                  pending_shot = PendingShot::kF8;
                  host.renderer.request_capture(!photo_mode.ui_hidden());
                }
              }
              if (e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN) {
                const auto b = e.gbutton.button;
                if (b == SDL_GAMEPAD_BUTTON_EAST || b == SDL_GAMEPAD_BUTTON_START) exit_photo();
                else if (b == SDL_GAMEPAD_BUTTON_NORTH) photo_mode.toggle_effects();
                else if (b == SDL_GAMEPAD_BUTTON_BACK) photo_mode.toggle_ui_hidden();
                else if (b == SDL_GAMEPAD_BUTTON_DPAD_UP) photo_mode.move_row(-1);
                else if (b == SDL_GAMEPAD_BUTTON_DPAD_DOWN) photo_mode.move_row(+1);
                else if (b == SDL_GAMEPAD_BUTTON_DPAD_LEFT) photo_mode.adjust_row(-1);
                else if (b == SDL_GAMEPAD_BUTTON_DPAD_RIGHT) photo_mode.adjust_row(+1);
                else if (b == SDL_GAMEPAD_BUTTON_LEFT_STICK) {
                  photo_mode.effects().reset();
                  app.audio_host.trigger_ui(audio::UiCue::kMove);
                } else if (b == SDL_GAMEPAD_BUTTON_WEST) {
                  const drive::Vec3 pat = vehicle.position();
                  photo_mode.autofocus({pat.x, pat.y + 0.65, pat.z});
                } else if (b == SDL_GAMEPAD_BUTTON_SOUTH) {
                  snap_photo();
                }
              }
              if (e.type == SDL_EVENT_MOUSE_MOTION) {
                carview::ui::HitZone hz{};
                if (ui_mouse_hit(e.motion.x, e.motion.y, hz) &&
                    (hz.group == carview::ui::kHitRow || hz.group == carview::ui::kHitStepLeft ||
                     hz.group == carview::ui::kHitStepRight) &&
                    hz.index >= 0 && photo_mode.selected_row() != hz.index) {
                  photo_mode.select_row(hz.index);
                  app.audio_host.trigger_ui(audio::UiCue::kMove);
                }
              }
              if (e.type == SDL_EVENT_MOUSE_BUTTON_DOWN) {
                if (e.button.button == SDL_BUTTON_RIGHT) {
                  exit_photo();
                  app.audio_host.trigger_ui(audio::UiCue::kCancel);
                } else if (e.button.button == SDL_BUTTON_LEFT) {
                  carview::ui::HitZone hz{};
                  if (ui_mouse_hit(e.button.x, e.button.y, hz)) {
                    if (hz.group == carview::ui::kHitStepLeft && hz.index >= 0) {
                      photo_mode.select_row(hz.index);
                      photo_mode.adjust_row(-1);
                      app.audio_host.trigger_ui(audio::UiCue::kMove);
                    } else if (hz.group == carview::ui::kHitStepRight && hz.index >= 0) {
                      photo_mode.select_row(hz.index);
                      photo_mode.adjust_row(+1);
                      app.audio_host.trigger_ui(audio::UiCue::kMove);
                    } else if (hz.group == carview::ui::kHitRow && hz.index >= 0) {
                      photo_mode.select_row(hz.index);
                      photo_mode.adjust_row(+1);
                      app.audio_host.trigger_ui(audio::UiCue::kMove);
                    } else if (hz.group == carview::ui4::kHitButton) {
                      if (hz.index == 0) { app.audio_host.trigger_ui(audio::UiCue::kAccept); snap_photo(); }
                      else if (hz.index == 1) { photo_mode.toggle_effects(); app.audio_host.trigger_ui(audio::UiCue::kMove); }
                      else if (hz.index == 3) {
                        const drive::Vec3 pat = vehicle.position();
                        photo_mode.autofocus({pat.x, pat.y + 0.65, pat.z});
                        app.audio_host.trigger_ui(audio::UiCue::kAccept);
                      } else if (hz.index == 4) {
                        photo_mode.effects().reset();
                        app.audio_host.trigger_ui(audio::UiCue::kMove);
                      } else if (hz.index == 5) {
                        exit_photo();
                        app.audio_host.trigger_ui(audio::UiCue::kCancel);
                      }
                    }
                  }
                }
              }
              if (e.type == SDL_EVENT_MOUSE_WHEEL) {
                if (photo_mode.effects_open()) photo_mode.move_row(e.wheel.y > 0 ? -1 : +1);
                else photo_mode.camera().set_fov_deg(photo_mode.camera().fov_deg() - double(e.wheel.y) * 2.5);
                app.audio_host.trigger_ui(audio::UiCue::kMove);
              }
              return (e.type != SDL_EVENT_GAMEPAD_ADDED && e.type != SDL_EVENT_GAMEPAD_REMOVED && e.type != SDL_EVENT_JOYSTICK_ADDED && e.type != SDL_EVENT_JOYSTICK_REMOVED);
            }
            if ((replay_viewer.active() || replay_viewer.browser_open()) && !photo_mode.active()) {
              auto close_replay = [&]() {
                replay_viewer.close();
                if (!hub_menu.open() && hub_menu_from_pause) {
                  menu.open = true;
                  menu.screen = garage_pause_screen;
                  menu.selected = garage_pause_selected;
                  menu.shown_selected = -1;
                  hub_menu_from_pause = false;
                }
              };
              auto enter_replay_photo = [&]() {
                replay_viewer.set_paused(true);
                if (const auto* fc = replay_viewer.focused_car()) {
                  const drive::Vec3 pf = drive::rotate({fc->quat[1], fc->quat[2], fc->quat[3], fc->quat[0]}, {0, 0, 1});
                  photo_mode.set_metric_units(app.metric_units);
                  photo_mode.enter({double(fc->pos[0]), double(fc->pos[1]), double(fc->pos[2])},
                                   std::atan2(pf.x, pf.z),
                                   carview::PhotoLimits::from_settings(live_photo_through_walls, live_photo_wider_limits));
                }
              };
              if (replay_viewer.browser_open()) {
                auto trigger_browser_delete = [&]() {
                  std::string derr;
                  const bool deleted = replay_viewer.browser_delete_selected(false, &derr);
                  app.audio_host.trigger_ui(deleted ? audio::UiCue::kAccept : audio::UiCue::kMove);
                };
                auto cancel_or_close_browser = [&]() {
                  if (replay_viewer.browser_delete_confirm_active()) {
                    replay_viewer.browser_cancel_delete();
                    replay_viewer.set_notice("DELETE CANCELLED", 2.0);
                  } else {
                    replay_viewer.close_browser();
                    if (!replay_viewer.active() && !hub_menu.open() && hub_menu_from_pause) {
                      menu.open = true;
                      menu.screen = garage_pause_screen;
                      menu.selected = garage_pause_selected;
                      menu.shown_selected = -1;
                      hub_menu_from_pause = false;
                    }
                  }
                  app.audio_host.trigger_ui(audio::UiCue::kCancel);
                };
                if (e.type == SDL_EVENT_KEY_DOWN) {
                  const SDL_Keycode k = e.key.key;
                  if (k == SDLK_ESCAPE && !e.key.repeat) cancel_or_close_browser();
                  else if (k == SDLK_UP || k == SDLK_W) replay_viewer.browser_move(-1);
                  else if (k == SDLK_DOWN || k == SDLK_S) replay_viewer.browser_move(+1);
                  else if ((k == SDLK_DELETE || k == SDLK_X) && !e.key.repeat) trigger_browser_delete();
                  else if ((k == SDLK_RETURN || k == SDLK_KP_ENTER || k == SDLK_SPACE) && !e.key.repeat) {
                    std::string lerr;
                    if (!replay_viewer.browser_load_selected(&lerr) && !lerr.empty())
                      replay_viewer.set_notice("LOAD FAILED: " + lerr);
                  }
                }
                if (e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN) {
                  const auto b = e.gbutton.button;
                  if (b == SDL_GAMEPAD_BUTTON_EAST) cancel_or_close_browser();
                  else if (b == SDL_GAMEPAD_BUTTON_DPAD_UP) replay_viewer.browser_move(-1);
                  else if (b == SDL_GAMEPAD_BUTTON_DPAD_DOWN) replay_viewer.browser_move(+1);
                  else if (b == SDL_GAMEPAD_BUTTON_WEST) trigger_browser_delete();
                  else if (b == SDL_GAMEPAD_BUTTON_SOUTH) replay_viewer.browser_load_selected();
                }
                if (e.type == SDL_EVENT_MOUSE_MOTION) {
                  carview::ui::HitZone hz{};
                  if (ui_mouse_hit(e.motion.x, e.motion.y, hz) && hz.group == carview::ui::kHitRow && hz.index >= 0 &&
                      replay_viewer.browser_selected() != hz.index) {
                    replay_viewer.browser_select(hz.index);
                    app.audio_host.trigger_ui(audio::UiCue::kMove);
                  }
                }
                if (e.type == SDL_EVENT_MOUSE_BUTTON_DOWN) {
                  if (e.button.button == SDL_BUTTON_RIGHT) {
                    cancel_or_close_browser();
                  } else if (e.button.button == SDL_BUTTON_LEFT) {
                    carview::ui::HitZone hz{};
                    if (ui_mouse_hit(e.button.x, e.button.y, hz)) {
                      if (hz.group == carview::ui::kHitRow && hz.index >= 0) {
                        replay_viewer.browser_select(hz.index);
                        app.audio_host.trigger_ui(audio::UiCue::kAccept);
                        std::string lerr;
                        if (!replay_viewer.browser_load_selected(&lerr) && !lerr.empty())
                          replay_viewer.set_notice("LOAD FAILED: " + lerr);
                      } else if (hz.group == carview::ui4::kHitButton) {
                        if (hz.index == 0) {
                          app.audio_host.trigger_ui(audio::UiCue::kAccept);
                          replay_viewer.browser_load_selected();
                        } else if (hz.index == 1) {
                          cancel_or_close_browser();
                        } else if (hz.index == 2) {
                          trigger_browser_delete();
                        }
                      }
                    }
                  }
                }
                if (e.type == SDL_EVENT_MOUSE_WHEEL) {
                  replay_viewer.browser_move(e.wheel.y > 0 ? -1 : +1);
                  app.audio_host.trigger_ui(audio::UiCue::kMove);
                }
              } else {
                if (e.type == SDL_EVENT_KEY_DOWN) {
                  const SDL_Keycode k = e.key.key;
                  if (k == SDLK_ESCAPE) close_replay();
                  else if (k == SDLK_SPACE && !e.key.repeat) replay_viewer.toggle_pause();
                  else if (k == SDLK_LEFT) {
                    if (replay_viewer.paused()) replay_viewer.step_frame(-1);
                    else replay_viewer.scrub(-1.5);
                  } else if (k == SDLK_RIGHT) {
                    if (replay_viewer.paused()) replay_viewer.step_frame(+1);
                    else replay_viewer.scrub(+1.5);
                  } else if (k == SDLK_LEFTBRACKET) replay_viewer.step_speed(-1);
                  else if (k == SDLK_RIGHTBRACKET) replay_viewer.step_speed(+1);
                  else if (k == SDLK_M && !e.key.repeat) replay_viewer.set_slow_motion();
                  else if (k == SDLK_C && !e.key.repeat) replay_viewer.cycle_camera(+1);
                  else if (k == SDLK_V && !e.key.repeat) replay_viewer.cycle_focus_car(+1);
                  else if (k == SDLK_T && !e.key.repeat) {
                    if (e.key.mod & SDL_KMOD_SHIFT) replay_viewer.toggle_telemetry();
                    else if (!replay_viewer.telemetry_visible()) replay_viewer.set_telemetry(true);
                    else if (replay_viewer.telemetry_page() == carview::ReplayTelemetryPage::kEngine)
                      replay_viewer.set_telemetry(false);
                    else replay_viewer.cycle_telemetry_page(+1);
                  } else if (k == SDLK_R && !e.key.repeat) {
                    replay_viewer.toggle_repeat();
                    replay_viewer.set_notice(replay_viewer.repeat() ? "REPEAT: ON" : "REPEAT: OFF", 2.0);
                  }
                  else if ((k == SDLK_H || k == SDLK_F2) && !e.key.repeat) replay_viewer.toggle_ui_hidden();
                  else if (k == SDLK_S && !e.key.repeat) {
                    std::filesystem::path saved_r;
                    std::string serr;
                    if (!replay_viewer.save_to_dir(replays_dir, saved_r, &serr))
                      replay_viewer.set_notice("SAVE FAILED: " + serr);
                  } else if (k == SDLK_L && !e.key.repeat) {
                    replay_viewer.open_browser(replays_dir);
                  } else if (k == SDLK_P && !e.key.repeat) {
                    enter_replay_photo();
                  } else if (k == SDLK_F8 && !e.key.repeat) {
                    pending_shot = PendingShot::kF8;
                    host.renderer.request_capture(!replay_viewer.ui_hidden());
                  }
                }
                if (e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN) {
                  const auto b = e.gbutton.button;
                  if (b == SDL_GAMEPAD_BUTTON_EAST || b == SDL_GAMEPAD_BUTTON_START) close_replay();
                  else if (b == SDL_GAMEPAD_BUTTON_SOUTH) replay_viewer.toggle_pause();
                  else if (b == SDL_GAMEPAD_BUTTON_WEST) replay_viewer.cycle_camera(+1);
                  else if (b == SDL_GAMEPAD_BUTTON_NORTH) replay_viewer.toggle_telemetry();
                  else if (b == SDL_GAMEPAD_BUTTON_LEFT_SHOULDER) replay_viewer.trigger_rewind();
                  else if (b == SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER) replay_viewer.trigger_fast_forward();
                  else if (b == SDL_GAMEPAD_BUTTON_DPAD_UP) enter_replay_photo();
                  else if (b == SDL_GAMEPAD_BUTTON_DPAD_LEFT) replay_viewer.scrub(-2.0);
                  else if (b == SDL_GAMEPAD_BUTTON_DPAD_RIGHT) replay_viewer.scrub(+2.0);
                  else if (b == SDL_GAMEPAD_BUTTON_DPAD_DOWN) replay_viewer.set_slow_motion();
                  else if (b == SDL_GAMEPAD_BUTTON_BACK) replay_viewer.toggle_ui_hidden();
                }
                if (e.type == SDL_EVENT_MOUSE_BUTTON_DOWN) {
                  if (e.button.button == SDL_BUTTON_RIGHT) {
                    close_replay();
                    app.audio_host.trigger_ui(audio::UiCue::kCancel);
                  } else if (e.button.button == SDL_BUTTON_LEFT) {
                    carview::ui::HitZone hz{};
                    if (ui_mouse_hit(e.button.x, e.button.y, hz)) {
                      if (hz.group == carview::ui::kHitRow) {
                        if (hz.index == 0) replay_viewer.trigger_rewind();
                        else if (hz.index == 1) { replay_viewer.set_paused(false); }
                        else if (hz.index == 2) { replay_viewer.set_paused(true); }
                        else if (hz.index == 3) replay_viewer.trigger_fast_forward();
                        else if (hz.index == 4) replay_viewer.cycle_camera(+1);
                        else if (hz.index == 5) replay_viewer.cycle_telemetry_page(+1);
                        else if (hz.index == 6) {
                          replay_viewer.toggle_repeat();
                          replay_viewer.set_notice(replay_viewer.repeat() ? "REPEAT: ON" : "REPEAT: OFF", 2.0);
                        }
                        app.audio_host.trigger_ui(audio::UiCue::kAccept);
                      } else if (hz.group == carview::ui4::kHitTimeline) {
                        const auto ui_pt = window_to_ui_coords(e.button.x, e.button.y);
                        const float span = std::max(1.0f, hz.x1 - hz.x0);
                        replay_viewer.seek_fraction(double(ui_pt.x - hz.x0) / double(span));
                        app.audio_host.trigger_ui(audio::UiCue::kMove);
                      } else if (hz.group == carview::ui4::kHitButton) {
                        if (hz.index == 0) { replay_viewer.toggle_pause(); app.audio_host.trigger_ui(audio::UiCue::kAccept); }
                        else if (hz.index == 2) { replay_viewer.cycle_camera(+1); app.audio_host.trigger_ui(audio::UiCue::kMove); }
                        else if (hz.index == 3) { replay_viewer.toggle_telemetry(); app.audio_host.trigger_ui(audio::UiCue::kMove); }
                        else if (hz.index == 4) { enter_replay_photo(); app.audio_host.trigger_ui(audio::UiCue::kAccept); }
                        else if (hz.index == 5) { close_replay(); app.audio_host.trigger_ui(audio::UiCue::kCancel); }
                      }
                    }
                  }
                }
                if (e.type == SDL_EVENT_MOUSE_WHEEL) {
                  if (replay_viewer.paused()) replay_viewer.step_frame(e.wheel.y > 0 ? +1 : -1);
                  else replay_viewer.scrub(e.wheel.y > 0 ? +1.5 : -1.5);
                }
              }
              return (e.type != SDL_EVENT_GAMEPAD_ADDED && e.type != SDL_EVENT_GAMEPAD_REMOVED && e.type != SDL_EVENT_JOYSTICK_ADDED && e.type != SDL_EVENT_JOYSTICK_REMOVED);
            }
            if (rewind_buf.active()) {
              auto restore_camera = [&](const drive::RewindCameraState& cs) {
                if (have_rig && cs.rig.has_value()) rig = *cs.rig;
                if (cs.has_view) last_cam_view = cs.view, have_cam_view = true;
                app.front = cs.front_view;
                rig_accel.reset();
              };
              auto restore_extra = [&](const drive::RewindExtraState& ex) {
                rotor_heat = std::clamp(ex.rotor_heat[0], 0.0f, 1.0f);
                host.showroom.set_rotor_heat(rotor_heat);
                prev_rumble_gear = ex.prev_rumble_gear;
                if (ex.prev_audio_checkpoint >= 0) prev_audio_checkpoint = ex.prev_audio_checkpoint;
                prev_audio_lap = ex.prev_audio_lap;
                if (!ex.speed_trap_state.empty() && app.speed_tracker) {
                  std::vector<std::pair<std::string, double>> traps, zones;
                  if (carview::rewind_codec::decode_speed_records(ex.speed_trap_state, traps, zones)) {
                    app.speed_tracker->load_records(traps, zones);
                    app.speed_tracker->reset_session_clock();
                  }
                }
                if (!ex.pr_stunt_state.empty()) {
                  std::set<std::string> disc, comp;
                  std::string active_pr;
                  if (carview::rewind_codec::decode_pr_stunt_state(ex.pr_stunt_state, disc, comp, active_pr)) {
                    app.outpost_progress.discovered_outposts = std::move(disc);
                    app.outpost_progress.completed_pr_stunts = std::move(comp);
                    if (active_pr.empty() && app.pr_stunt_session.active()) {
                      app.pr_stunt_session.cancel();
                    }
                  }
                }
                if (!ex.signs_state.empty()) {
                  std::set<std::string> restored_signs;
                  if (carview::rewind_codec::decode_string_set(ex.signs_state, restored_signs) &&
                      restored_signs != app.progress.signs_found) {
                    // Unhide every Discount Sign that was smashed after the rewind keyframe so it
                    // immediately reappears visually instead of remaining an invisible ghost sign.
                    for (const auto& sid : app.progress.signs_found) {
                      if (restored_signs.count(sid) != 0) continue;
                      for (const auto& sg : app.collectibles.signs) {
                        if (sg.id != sid) continue;
                        const std::array<float, 3> sp{float(sg.at.x), float(sg.at.y), float(sg.at.z)};
                        app.smashables.unhide_persistent_near(sp, 3.8f);
                        host.showroom.unhide_world_props_near(sp, 3.8f, true);
                        break;
                      }
                    }
                    app.progress.signs_found = std::move(restored_signs);
                    host.world_gather_options.hidden_positions = app.smashables.broken_hidden_positions();
                    if (host.streamer) {
                      host.streamer->set_hidden_positions(host.world_gather_options.hidden_positions);
                    }
                    if (host.free_roam) {
                      host.free_roam = std::make_unique<freeroam::FreeRoam>(app.collectibles, app.progress);
                      host.hidden_sent = host.free_roam->hidden();
                      host.world_gather_options.hidden = host.hidden_sent;
                      if (host.streamer) host.streamer->set_hidden(host.hidden_sent);
                    }
                  }
                }
              };
              auto do_resume = [&]() {
                drive::RewindCameraState cs;
                double restored_replay_time = 0.0;
                double restored_race_clock = 0.0;
                uint64_t snap_id = 0u;
                drive::RewindExtraState restored_extra{};
                if (rewind_buf.resume(vehicle, &cs, &restored_replay_time, &restored_race_clock, nullptr, nullptr,
                                      &snap_id, nullptr, &restored_extra)) {
                  host.particle_sys.clear();
                  restore_world_rewind(snap_id, true);
                  restore_extra(restored_extra);
                  host.skid_sys.truncate_after(float(restored_replay_time));
                  host.skid_sys.set_time(float(restored_replay_time));
                  host.skid_sys.break_all();
                  restore_camera(cs);
                  drawn_before = vehicle.pose();
                  accumulator = 0.0;
                }
              };
              auto do_cancel = [&]() {
                drive::RewindCameraState cs;
                uint64_t snap_id = 0u;
                drive::RewindExtraState restored_extra{};
                if (rewind_buf.cancel(vehicle, &cs, nullptr, nullptr, nullptr, nullptr, &snap_id, nullptr,
                                      &restored_extra)) {
                  restore_world_rewind(snap_id, false);
                  restore_extra(restored_extra);
                  host.skid_sys.break_all();
                  restore_camera(cs);
                  drawn_before = vehicle.pose();
                  accumulator = 0.0;
                }
              };
              if (e.type == SDL_EVENT_KEY_DOWN && !e.key.repeat) {
                const SDL_Keycode k = e.key.key;
                const std::string kn = sdl_key_name(k);
                auto key_bound_to_any_action = [&](std::string_view key_name) {
                  for (size_t i = 0; i < size_t(drive::ControlAction::kCount); ++i) {
                    if (live_controls.keys.matches(static_cast<drive::ControlAction>(i), key_name)) return true;
                  }
                  return false;
                };
                const bool is_rewind_key =
                    live_controls.keys.matches(drive::ControlAction::kRewind, kn) ||
                    (k == SDLK_BACKSPACE && !key_bound_to_any_action(kn));
                if (rewind_buf.is_paused_at_keyframe() &&
                    (k == SDLK_RETURN || k == SDLK_KP_ENTER || k == SDLK_SPACE))
                  do_resume();
                else if (rewind_buf.is_paused_at_keyframe() && is_rewind_key)
                  rewind_buf.rewind_further();
                else if (rewind_buf.is_paused_at_keyframe() && (k == SDLK_V || k == SDLK_X))
                  rewind_buf.request_view_replay();
                else if (k == SDLK_ESCAPE || k == SDLK_B)
                  do_cancel();
              } else if (e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN) {
                const auto b = e.gbutton.button;
                const drive::ControllerLayout pad_layout = drive::apply_handbrake_clutch_swap(
                    drive::default_controller_layout(live_controls.layout_id), live_controls.switch_handbrake_clutch);
                const std::string_view act = pad_layout.action_for(pad_control_from_button(b));
                const bool rewind_is_west = (pad_layout.action_for(drive::PadControl::kButtonX) == "Rewind");
                if (rewind_buf.is_paused_at_keyframe() && b == SDL_GAMEPAD_BUTTON_SOUTH)
                  do_resume();
                else if (rewind_buf.is_paused_at_keyframe() &&
                         (act == "Rewind" || (rewind_buf.rewind_on_back() && b == SDL_GAMEPAD_BUTTON_BACK)))
                  rewind_buf.rewind_further();
                else if (rewind_buf.is_paused_at_keyframe() &&
                         ((rewind_is_west && b == SDL_GAMEPAD_BUTTON_NORTH) ||
                          (!rewind_is_west && b == SDL_GAMEPAD_BUTTON_WEST)))
                  rewind_buf.request_view_replay();
                else if (b == SDL_GAMEPAD_BUTTON_EAST)
                  do_cancel();
              } else if (e.type == SDL_EVENT_MOUSE_BUTTON_DOWN) {
                if (e.button.button == SDL_BUTTON_RIGHT) {
                  do_cancel();
                  app.audio_host.trigger_ui(audio::UiCue::kCancel);
                } else if (e.button.button == SDL_BUTTON_LEFT) {
                  carview::ui::HitZone hz{};
                  if (ui_mouse_hit(e.button.x, e.button.y, hz) && hz.group == carview::ui4::kHitButton) {
                    const auto act = carview::rewind_overlay_action_for_button(
                        rewind_buf.is_rewinding(), rewind_buf.is_paused_at_keyframe(), rewind_buf.at_oldest_slot(),
                        hz.index);
                    if (act == carview::RewindOverlayAction::kResume) {
                      do_resume();
                      app.audio_host.trigger_ui(audio::UiCue::kAccept);
                    } else if (act == carview::RewindOverlayAction::kRewindFurther) {
                      rewind_buf.rewind_further();
                      app.audio_host.trigger_ui(audio::UiCue::kMove);
                    } else if (act == carview::RewindOverlayAction::kViewReplay) {
                      rewind_buf.request_view_replay();
                      app.audio_host.trigger_ui(audio::UiCue::kAccept);
                    } else if (act == carview::RewindOverlayAction::kCancel) {
                      do_cancel();
                      app.audio_host.trigger_ui(audio::UiCue::kCancel);
                    }
                  }
                }
              }
              return (e.type != SDL_EVENT_GAMEPAD_ADDED && e.type != SDL_EVENT_GAMEPAD_REMOVED && e.type != SDL_EVENT_JOYSTICK_ADDED && e.type != SDL_EVENT_JOYSTICK_REMOVED);
            }
  return false;
}

}  // namespace carview
