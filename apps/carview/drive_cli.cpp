#include "drive_cli.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include "career_page.h"
#include "cars/sources.h"
#include "drive/cameras.h"
#include "drive_helpers.h"
#include "drive_helpers_runtime.h"
#include "game_hud.h"
#include "games/demo_arcade/demo_arcade_module.h"
#include "games/fh1/fh1_module.h"
#include "games/fh2/fh2_module.h"
#include "games/fm3/fm3_module.h"
#include "games/fm4/fm4_module.h"
#include "hud_screen.h"
#include "hud.h"
#include "platform_support.h"
#include "rhi/rhi.h"
#include "settings.h"
#include "shift/title_registry.h"
#include "ui.h"
#ifdef __ANDROID__
#include "android_system_vulkan.h"
#endif

namespace carview {

void drive_usage() {
  std::fprintf(stderr,
               "usage: carview [options]   (the drive; the default mode)\n"
               "  where:   --play <dir> (play folder: play.txt, bake/, game) | --bake <dir> --world <colorado dir>\n"
               "           --car <media> --hour h --spawn x y z heading --near x z --cache file\n"
               "           --save file | --no-save --import-profile <export folder> (once; then\n"
               "           --import-profile-again <folder> replaces the career)\n"
               "  settings: --save-settings (keeps this run's look, sound, traffic and race options in the\n"
               "           user folder's settings.txt; the window reads it first) --no-settings\n"
               "  mods:    --mods <dir> (default: the user folder's mods/, the window only) --no-mods\n"
               "  look:    --size WxH|auto|native --fullscreen | --no-fullscreen --msaa 1|2|4\n"
               "           --preset retail|low|medium|high|ultra|low-power|performance-120|smooth-60|quality-30|mali-legacy|mali-balanced|mali-performance|mali-quality\n"
               "           --no-post --bloom | --no-bloom --exposure x --shadows off|low|high\n"
               "           --shadow-distance near|default|far|very-far|ultra --vsync on|off|adaptive\n"
               "           --fps-cap N --view chase|front --hud --no-reverse-z --language code\n"
               "  world:   --render-ground --flat-world --no-props --no-far --no-trees --async-stream\n"
               "  traffic: --traffic | --no-traffic --traffic-seed N\n"
               "  sound:   --sound <dir> | --no-sound --no-radio --tv-speakers\n"
               "           --playback-system tv|headphones|car|full|hometheater --radio-press s (headless:\n"
               "           D-pad right every s seconds); in the window , and . (D-pad left and right) change station\n"
               "  race:    --event <id> (FR22, FR16, ...): the event's race on its route, grid and opponents;\n"
               "           --difficulty easy|med|hard|pro|hard+ --no-rubberband --rubberband-strength 0..150\n"
               "           --rubberband-catchup 0..150 --rubberband-slowdown 0..150 --race-auto (the AI drives the\n"
               "           player's car; the default headless; no grid menu) --race-auto-menus (the AI\n"
               "           drives, the race screens still show and wait for A) --race-auto-skill N (the\n"
               "           autopilot drives at AI skill row N, 1-80, not the event's; a capture harness)\n"
               "           --race-ai-skill N (the opponents too) --race-ai-hold s (the opponents braked on\n"
               "           the grid s seconds after GO; a capture harness) --race-seed N\n"
               "           --race-replay <csv> (the player on an oracle path by race time; the M5 gate)\n"
               "  free roam: --reveal (unfound signs and barns on the map) --distance m (added to the total\n"
               "           driven) --no-collectibles; M opens the map (+ - zoom, arrows pan), Back on a pad;\n"
               "           --barn-reveal barnfind_NN plays that barn rumour's map reveal (testing)\n"
               "  report:  F12 in the window saves carview-pose-N.txt (car, position, heading, hour, camera;\n"
               "           its spawn line goes back in as --spawn x y z heading); the title shows the position\n"
               "  debug:   --contacts-log file (hard body contacts; walls with nothing drawn near)\n"
               "           --debug-title (show live car/speed/RPM/coords telemetry in the window title)\n"
               "           --record-session <dir> (or SHIFT_RECORD_SESSION=<dir>: zero-hitch playtest telemetry,\n"
               "           F11 / Cmd+Shift+B (macOS) / Back+RB bug bookmark screenshot + JSON repro, exit summary.json)\n"
               "           --autoplay script [--autoplay-out dir] (timed keys, PNG captures, autopilot\n"
               "           driving and a beat log, beats.csv; the format is in autoplay.h)\n"
               "  scripted and headless: --run name | --script file --speed kmh --seconds N --every S\n"
               "           --headless --out prefix.png --audio-out file.wav [--audio-mix] --bench --world-reference file.json\n"
               "           --bench-scenario noon_cruise|midnight_lights|cockpit_mirrors|race_pack|autoshow_studio|ui4_heavy|cold_boot_switch\n"
               "           --bench-json file.json --bench-csv file.csv --bench-full-fx --bench-audio --bench-warmup sec\n"
               "           --menu-png file.png --map-png prefix (the pause map and the minimap at the end)\n"
               "  ray tracing: --rt off|hybrid|pt|photo-pt --rt-bounces 1..4 --rt-spp 1..16 --rt-denoise|--no-rt-denoise\n"
               "  graphics api: --backend auto|vulkan|metal|dx12 --list-backends\n"
               "  multi-game: --game fh1|fh2|fm3|fm4|demo_arcade (or <dir>; aliases: --title <id>, --game-dir <dir>) --list-games\n"
               "           --tu <zip|stfs|dir> --disc2 <dir|iso> --dlc-dir <dir> --tod morning|noon|afternoon|dusk|night\n"
               "           --sim-steering --showcase <index|name> --mode <...|showcase>\n"
               "           --showroom [room] --cam-preset <name> --cam-seq <name> --ui-screen hud|pause|map|season|prerace|postrace\n"
               "           --autovista --autovista-hotspot <name|0..4>\n"
               "  other modes: carview --bake <dir> --car <media> (showroom), carview --game-root <dir> (disc viewer),\n"
               "           carview --world ... (world viewer), carview --xds-png ...\n");
}

void print_rhi_backends() {
  auto display_name = [](shift::rhi::BackendKind k) -> const char* {
    switch (k) {
      case shift::rhi::BackendKind::Vulkan: return "Vulkan 1.3";
      case shift::rhi::BackendKind::Metal: return "Metal 3";
      case shift::rhi::BackendKind::D3D12: return "DirectX 12";
      case shift::rhi::BackendKind::Auto: return "Auto";
    }
    return "Auto";
  };

  std::string compiled;
  for (shift::rhi::BackendKind k :
       {shift::rhi::BackendKind::Vulkan, shift::rhi::BackendKind::Metal, shift::rhi::BackendKind::D3D12}) {
    if (shift::rhi::is_backend_compiled(k)) {
      if (!compiled.empty()) compiled += ", ";
      compiled += display_name(k);
    }
  }
  std::printf("RHI backends compiled: %s\n", compiled.empty() ? "(none)" : compiled.c_str());

  const auto adapters = shift::rhi::enumerate_adapters(shift::rhi::BackendKind::Auto);
  std::printf("Available RHI adapters (%zu):\n", adapters.size());
  for (const auto& a : adapters) {
    const char* kind = a.is_discrete ? "discrete" : (a.is_integrated ? "integrated" : (a.is_software ? "software" : "other"));
    const double vram_gib = double(a.device_local_bytes) / (1024.0 * 1024.0 * 1024.0);
    std::printf("  [%s] %s (%s, VRAM %.1f GiB, RT=%s)\n",
                display_name(a.backend), a.name.c_str(), kind, vram_gib, a.supports_ray_query ? "yes" : "no");
  }
}

void register_all_carview_games(shift::TitleRegistry& reg) {
  if (reg.find("fh1") && reg.find("fh2") && reg.find("fm3") && reg.find("fm4") && reg.find("demo_arcade") &&
      reg.find("fh1")->playable_runtime_ready() && reg.find("fh2")->playable_runtime_ready() &&
      reg.find("fm3")->playable_runtime_ready() && reg.find("fm4")->playable_runtime_ready() &&
      reg.find("demo_arcade")->playable_runtime_ready()) {
    return;
  }
  shift::games::fh1::register_all_builtin_games(reg);
  shift::games::fh2::register_fh2_module(reg);
  shift::games::fm3::register_fm3_module(reg);
  shift::games::fm4::register_fm4_module(reg);
  shift::games::demo_arcade::register_demo_arcade_module(reg);
}

void print_registered_games() {
  auto& reg = shift::default_title_registry();
  register_all_carview_games(reg);
  const auto mods = reg.all();
  std::printf("Registered racing games (%zu):\n", mods.size());
  for (const shift::IGameModule* m : mods) {
    const auto& d = m->descriptor();
    std::printf("  [%s] %s (title_id=%08X, mode=%s, ui=%s, playable=%s)\n", d.id.c_str(), d.display_name.c_str(),
                d.title_id, shift::to_string(d.world_mode), shift::to_string(d.ui_runtime),
                m->playable_runtime_ready() ? "yes" : "descriptor-only");
  }
}

bool is_showroom_world_name(std::string_view name) {
  while (!name.empty() && (name.back() == '/' || name.back() == '\\')) name.remove_suffix(1);
  if (const size_t slash = name.find_last_of("/\\"); slash != std::string_view::npos) {
    name.remove_prefix(slash + 1);
  }
  if (name.empty()) return false;
  std::string lo;
  lo.reserve(name.size());
  for (char ch : name) {
    lo.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(ch))));
  }
  return lo == "uiautoshow" || lo == "uiworkshop" || lo == "uipaintshop" || lo == "uitrack" || lo == "uiwhite" ||
         lo == "uilivery" || lo == "uiupgrades";
}

bool DriveConfig::parse(int argc, char** argv, int& exit_code) {
  exit_code = 0;
  {
    bool window = true, use_settings = true;
    for (int i = 1; i < argc; ++i) {
      const std::string a = argv[i];
      if (a == "--headless" || a == "--bench" || a == "--bench-scenario" || a == "--menu-png" || a == "--help" || a == "-h" || a == "--list-backends" || a == "--list-games") window = false;
      if (a == "--no-settings") use_settings = false;
    }
    // VIS-29: --no-settings holds for the whole run, the settings page and
    // the pause menu included, not only for the start-up read.
    carview::set_settings_file_disabled(!use_settings);
    if ((window || std::getenv("SHIFT_SETTINGS")) && use_settings) {
      std::vector<std::string> notes;
      args = carview::read_settings(carview::settings_path(), &notes);
      for (const auto& n : notes) std::fprintf(stderr, "carview: note: %s\n", n.c_str());
      if (!args.empty()) std::printf("settings: %s (%zu tokens)\n", carview::settings_path().string().c_str(), args.size());
    }
    for (int i = 1; i < argc; ++i) args.emplace_back(argv[i]);
  }
  bool cli_vrs_explicit = false;
  bool cli_shadows_explicit = false;
  bool cli_shadow_distance_explicit = false;
  bool cli_bloom_explicit = false;
  for (size_t i = 0; i < args.size(); ++i) {
    const std::string a = args[i];
    auto next = [&]() -> const char* { return i + 1 < args.size() ? args[++i].c_str() : ""; };
    if (a == "--drive" || a == "--no-settings") continue;
    if (a == "--bench-scenario") {
      const std::string sc_name = next();
      if (!carview::bench::parse_scenario(sc_name, bench_scenario)) {
        std::fprintf(stderr, "carview: unknown --bench-scenario '%s'\n", sc_name.c_str());
        exit_code = 2; return false;
      }
      bench_scenario_set = true;
      bench = headless = async_stream = true;
      no_save = true;
      continue;
    }
    if (a == "--bench-json") { bench_json_path = next(); continue; }
    if (a == "--bench-csv") { bench_csv_path = next(); continue; }
    if (a == "--bench-full-fx") { bench_full_fx = true; continue; }
    if (a == "--bench-audio") { bench_audio = true; continue; }
    if (a == "--bench-warmup") {
      bench_warmup_sec = std::max(0.0, std::atof(next()));
      bench_warmup_explicit = true;
      continue;
    }
    if (a == "--save-settings") { save_settings = true; continue; }
    if (a == "--race-ai-hold") {
      race_options.opponent_hold_s = std::clamp(std::atof(next()), 0.0, 600.0);
      continue;
    }
    if (a == "--no-title") { no_title = true; continue; }
    if (a == "--hub-studio") { cli_hub_studio = true; continue; }
    if (a == "--hub-shot") { cli_hub_shot_room = next(); cli_hub_shot_png = next(); continue; }
    if (a == "--hub-shot-delay") { cli_hub_shot_delay = std::atof(next()); continue; }
    if (a == "--hub-shot-round-trip") { cli_hub_shot_round_trip = true; continue; }
    if (a == "--skip-intro-movies") { skip_intro_movies = true; continue; }
    if (a == "--no-skip-intro-movies") { skip_intro_movies = false; continue; }
    if (a == "--show-copyright-screen") { show_copyright_screen = true; continue; }
    if (a == "--no-show-copyright-screen") { show_copyright_screen = false; continue; }
    if (a == "--start-in-single-player") { start_in_single_player = true; continue; }
    if (a == "--no-start-in-single-player") { start_in_single_player = false; continue; }
    if (a == "--skip-vo-with-a") { skip_vo_with_a = true; continue; }
    if (a == "--no-skip-vo-with-a") { skip_vo_with_a = false; continue; }
    if (a == "--units") {
      const std::string u = next();
      metric_units = !(u == "imperial" || u == "mph" || u == "IMP" || u == "MPH");
      continue;
    }
    if (a == "--brightness") {
      display_brightness = std::clamp(std::atoi(next()), 0, 100);
      display_brightness_explicit = true;
      continue;
    }
    if (a == "--subtitles") {
      subtitles_enabled = true;
      subtitles_explicit = true;
      continue;
    }
    if (a == "--no-subtitles") {
      subtitles_enabled = false;
      subtitles_explicit = true;
      continue;
    }
    if (a == "--race-auto-skill") { race_options.autopilot_skill = std::clamp(std::atoi(next()), 1, 80); continue; }
    if (a == "--race-ai-skill") { race_options.opponent_skill = std::clamp(std::atoi(next()), 1, 80); continue; }
    if (a == "--story-intro") { story_intro_cli = true; continue; }
    if (a == "--campaign-stage") { cli_campaign_stage = next(); continue; }
    if (a == "--cutscene") { cli_cutscene = next(); continue; }
    if (a == "--cutscene-time") { cli_cutscene_time = std::max(0.0, std::atof(next())); continue; }
    if (a == "--telemetry-json") { telemetry_json_path = next(); continue; }
    if (a == "--record-session") { record_session_dir = next(); continue; }
    if (a == "--autoplay") { autoplay_script = next(); continue; }
    if (a == "--autoplay-out") { autoplay_out = next(); continue; }
    if (a == "--capture-times") { capture_times_csv = next(); continue; }
    if (a == "--fmv") { cli_fmv_path = next(); continue; }
    if (a == "--mods") { mods_root = next(); mods_off = false; continue; }
    if (a == "--no-mods") { mods_off = true; continue; }
    if (a == "--mods-native") { mods_native = true; continue; }
    if (a == "--dev-hints") { cli_dev_hints = true; continue; }
    if (a == "--debug-title") { debug_title = true; continue; }
    if (a == "--sync-folder") { sync_folder = next(); continue; }
    if (a == "--device-name") { device_name = next(); continue; }
    if (a == "--profile") { profile_name = next(); continue; }
    if (a == "--fullscreen") { fullscreen = true; continue; }
    if (a == "--no-fullscreen") { fullscreen = false; continue; }
    bool handled = true;
    if (a == "--headless") headless = true;
    else if (a == "--mute") { sound = false; sound_given = true; }
    else if (a == "--bake") bake_dir = next();
    else if (a == "--car") car = next();
    else if (a == "--bench-car-switch") bench_switch_car = next();
    else if (a == "--out") out = next();
    else if (a == "--run") run = next();
    else if (a == "--view") view = next();
    else if (a == "--camera") {
      const char* v = next();
      if (v && ((v[0] >= '0' && v[0] <= '9') || (v[0] == '-' && v[1] >= '0' && v[1] <= '9'))) {
        camera_mode = std::atoi(v);
      } else {
        view = v ? v : "";
      }
    }
    else if (a == "--script") script_path = next();
    else if (a == "--seconds") seconds = std::atof(next());
    else if (a == "--window-frames") window_frames_limit = uint32_t(std::atoi(next()));
    else if (a == "--every") every = std::atof(next());
    else if (a == "--world") world_dir = next();
    else if (a == "--game") {
      const std::string val = next();
      const bool has_path_syntax = val.find('/') != std::string::npos || val.find('\\') != std::string::npos ||
                                   val.find(':') != std::string::npos || (!val.empty() && val[0] == '.');
      bool treat_as_dir = has_path_syntax;
      if (!treat_as_dir && !val.empty()) {
        std::error_code ec;
        const std::filesystem::path p(val);
        if (std::filesystem::is_directory(p, ec)) {
          auto& reg = shift::default_title_registry();
          register_all_carview_games(reg);
          const bool known_id = reg.find(shift::normalize_game_id(val)) != nullptr;
          treat_as_dir = !known_id || std::filesystem::is_directory(p / "media", ec);
        }
      }
      if (treat_as_dir) {
        game_root_given = val;
      } else {
        game_id = shift::normalize_game_id(val);
        game_explicit = true;
      }
    }
    else if (a == "--title") {
      game_id = shift::normalize_game_id(next());
      game_explicit = true;
    }
    else if (a == "--game-dir") {
      game_root_given = next();
    }
    else if (a == "--ai-count") {
      ai_count = std::clamp(std::atoi(next()), 0, 15);
    }
    else if (a == "--telemetry-page") {
      telemetry_page = std::clamp(std::atoi(next()), -1, 4);
    }
    else if (a == "--showroom") {
      showroom = true;
      if (i + 1 < args.size() && !args[i + 1].empty() && args[i + 1][0] != '-') {
        showroom_room = args[++i];
      }
    }
    else if (a == "--cam-preset") {
      cam_preset = next();
    }
    else if (a == "--cam-seq") {
      cam_seq = next();
    }
    else if (a == "--mode") {
      game_mode = next();
    }
    else if (a == "--ui-screen") {
      ui_screen = next();
    }
    else if (a == "--play-intro") {
      play_intro = true;
      if (i + 1 < args.size() && !args[i + 1].empty() && args[i + 1][0] != '-') {
        intro_video_vpath = args[++i];
      }
    }
    else if (a == "--disc2") {
      disc2_path = next();
    }
    else if (a == "--tu") {
      tu_path = next();
    }
    else if (a == "--dlc-dir") {
      dlc_dir = next();
    }
    else if (a == "--tod") {
      tod_preset = next();
    }
    else if (a == "--sim-steering") {
      sim_steering = true;
    }
    else if (a == "--no-sim-steering") {
      sim_steering = false;
    }
    else if (a == "--showcase") {
      showcase_name = next();
    }
    else if (a == "--livery") {
      livery_preset = next();
    }
    else if (a == "--hub") {
      hub_name = next();
    }
    else if (a == "--cache") cache_path = next();
    else if (a == "--speed") cruise_kmh = std::atof(next()), cruise_kmh_explicit = true;
    else if (a == "--render-ground") render_ground = true;
    else if (a == "--flat-world") flat_world = true;
    else if (a == "--no-props") no_props = true;
    else if (a == "--no-far") no_far = true;
    else if (a == "--no-trees") no_trees = true;
    else if (a == "--bench") bench = headless = async_stream = no_save = true;  // streams like the window, never mutates live save
    else if (a == "--msaa") {
      const std::string mv = next();
      msaa = (mv == "off" || mv == "1" || mv == "1x") ? 1u
           : (mv == "2" || mv == "2x") ? 2u
           : carview::modern::clamp_msaa(uint32_t(std::atoi(mv.c_str())));
      cli_graphics.msaa = msaa;
      cli_msaa_explicit = true;
    }
    else if (a == "--preset") {
      const std::string p = next();
      preset_name = p;
      cli_preset_explicit = true;
      // Clear earlier settings.txt / pre-preset overrides so switching presets
      // (e.g. ultra -> performance-120) never leaks stale heavy effects; flags
      // that appear AFTER --preset still override the preset cleanly.
      cli_msaa_explicit = false;
      cli_aa_explicit = false;
      cli_vrs_explicit = false;
      cli_shadows_explicit = false;
      cli_bloom_explicit = false;
      cli_ssao_explicit = false;
      cli_sscs_explicit = false;
      cli_hextile_explicit = false;
      cli_velblur_explicit = false;
      cli_pcss_explicit = false;
      cli_ssr_explicit = false;
      cli_volfog_explicit = false;
      cli_cardetail_explicit = false;
      cli_texcap_explicit = false;
      cli_fpscap_explicit = false;
      cli_scale_explicit = false;
      cli_output_explicit = false;
      cli_aniso_explicit = false;
      cli_model_lod_explicit = false;
      cli_draw_dist_explicit = false;
      shadows_flag.clear();
      bloom_flag = -1;
      motion_blur_flag = -1;
      dof_flag = -1;
      carview::GraphicsPresetSpec pspec;
      if (carview::resolve_graphics_preset(p, pspec)) {
        msaa = pspec.msaa;
        cli_graphics.msaa = pspec.msaa;
        low_preset = pspec.low_preset;
        preset_reflection_rate = pspec.env_map_rate;
        preset_anisotropy = pspec.anisotropy;
        cli_graphics.anisotropy = pspec.anisotropy;
        cli_graphics.model_lod = pspec.model_lod;
        cli_graphics.draw_distance = pspec.draw_distance;
        cli_graphics.mip_bias = pspec.mip_bias;
        shadows_flag = pspec.shadows;
        bloom_flag = pspec.bloom ? 1 : 0;
      } else {
        msaa = p == "low" ? 1 : 4;
        cli_graphics.msaa = msaa;
        low_preset = p == "low";
        preset_reflection_rate = low_preset ? 0.5f : 1.0f;
        preset_anisotropy = low_preset ? 2.0f : 4.0f;
        cli_graphics.anisotropy = preset_anisotropy;
      }
    }
    else if (a == "--touch-controls") {
      carview::TouchVisibility tv;
      if (carview::parse_touch_visibility(next(), tv)) touch_controls.set_visibility(tv);
    }
    else if (a == "--touch-steer") {
      carview::TouchSteerMode sm;
      if (carview::parse_touch_steer_mode(next(), sm)) touch_controls.set_steer_mode(sm);
    }
    else if (a == "--touch-hud-preset") {
      carview::TouchHudPreset preset;
      if (carview::parse_touch_hud_preset(next(), preset)) touch_controls.set_hud_preset(preset);
    }
    else if (a == "--touch-hud-primary" || a == "--touch-hud-secondary") {
      uint32_t color = 0;
      const std::string value = next();
      if (carview::parse_touch_hud_color(value, color)) {
        if (a == "--touch-hud-primary") touch_controls.set_hud_primary(color);
        else touch_controls.set_hud_secondary(color);
      }
    }
    else if (a == "--no-touch-hud-fps") touch_controls.set_show_fps(false);
    else if (a == "--touch-hud-fps") touch_controls.set_show_fps(true);
    else if (a == "--no-touch-hud-glow") touch_controls.set_glow_enabled(false);
    else if (a == "--touch-hud-glow") touch_controls.set_glow_enabled(true);
    else if (a == "--touch-auto-accel") {
      touch_controls.set_auto_accelerate(true);
    }
    else if (a == "--no-touch-auto-accel") {
      touch_controls.set_auto_accelerate(false);
    }
    else if (a == "--touch-scale") {
      const float pct = float(std::atof(next()));
      if (pct >= 50.0f && pct <= 150.0f) touch_controls.set_scale(pct * 0.01f);
    }
    else if (a == "--touch-opacity") {
      const float pct = float(std::atof(next()));
      if (pct >= 20.0f && pct <= 100.0f) touch_controls.set_opacity(pct * 0.01f);
    }
    else if (a == "--touch-tilt-sens") {
      const float pct = float(std::atof(next()));
      if (pct >= 40.0f && pct <= 250.0f) touch_controls.set_tilt_sensitivity(pct * 0.01f);
    }
    else if (a == "--touch-haptics") {
      touch_controls.set_haptics(true);
    }
    else if (a == "--no-touch-haptics") {
      touch_controls.set_haptics(false);
    }
    else if (a == "--android-gpu-driver") {
      android_gpu_driver = next();
    }
    else if (a == "--backend" || a == "--graphics_backend") {
      const std::string raw = next();
      shift::rhi::BackendKind parsed = shift::rhi::BackendKind::Auto;
      if (!shift::rhi::try_parse_backend_kind(raw, parsed)) {
        std::fprintf(stderr, "carview: --backend takes auto, vulkan, metal or dx12 (got '%s')\n", raw.c_str());
        exit_code = 2;
        return false;
      }
      graphics_backend = (parsed == shift::rhi::BackendKind::D3D12) ? "dx12" : shift::rhi::backend_kind_name(parsed);
    }
    else if (a == "--list-backends") {
      list_backends = true;
      print_rhi_backends();
      exit_code = 0;
      return false;
    }
    else if (a == "--list-games") {
      list_games = true;
      print_registered_games();
      exit_code = 0;
      return false;
    }
    else if (a == "--no-post") post_on = false;
    else if (a == "--shadows") {
      shadows_flag = next();
      cli_shadows_explicit = true;
      if (shadows_flag != "off" && shadows_flag != "low" && shadows_flag != "high") {
        std::fprintf(stderr, "carview --drive: --shadows takes off, low or high\n");
        exit_code = 2; return false;
      }
    }
    else if (a == "--bloom") bloom_flag = 1, cli_bloom_explicit = true;
    else if (a == "--no-bloom") bloom_flag = 0, cli_bloom_explicit = true;
    else if (a == "--motion-blur") motion_blur_flag = 1;
    else if (a == "--no-motion-blur") motion_blur_flag = 0;
    else if (a == "--dof") dof_flag = 1;
    else if (a == "--no-dof") dof_flag = 0;
    else if (a == "--photo-through-walls") photo_through_walls_cli = true;
    else if (a == "--photo-wider-limits") photo_wider_limits_cli = true;
    else if (a == "--braking-line") braking_line_mode = next();
    else if (a == "--assists") assists_preset = next();
    else if (a == "--pit-demo") pit_demo = true;
    else if (a == "--rewind-demo") rewind_demo = true;
    else if (a == "--replay-demo") replay_demo = true;
    else if (a == "--photo-mode") photo_mode = true;
    else if (a == "--photo-preset") photo_preset = next();
    else if (a == "--photo-out") { photo_out = next(); photo_mode = true; }
    else if (a == "--autovista") autovista = true;
    else if (a == "--autovista-hotspot") autovista_hotspot = next();
    else if (a == "--menu") {
      if (i + 1 < args.size() && !args[i + 1].empty() && args[i + 1][0] != '-') {
        menu_screen = args[++i];
      } else {
        menu_screen = "main";
      }
    }
    else if (a == "--timed-autosave") timed_autosave = true;
    else if (a == "--demo-photo-mode") demo_photo_png = next(), headless = true;
    else if (a == "--demo-replay-view") demo_replay_png = next(), headless = true;
    else if (a == "--demo-achievements") demo_achievements_png = next(), headless = true;
    else if (a == "--demo-touch-hud") demo_touch_hud_png = next(), headless = true;
    else if (a == "--demo-upgrade-shop") demo_upgrade_shop_png = next(), headless = true;
    else if (a == "--exposure") exposure_given = std::atof(next());
    else if (a == "--world-reference") world_reference_path = next();
    else if (a == "--hud") hud = true;
    else if (a == "--sound") sound_dir = next(), sound_given = true;
    else if (a == "--play") play_dir = next();
    else if (carview::AudioConfig::parse_arg(args, i, audio_cfg)) {
      sound = audio_cfg.sound;
      radio_on = audio_cfg.radio_on;
    }
    else if (a == "--event") race_event = next();
    else if (a == "--difficulty") {
      if (!race::parse_difficulty(next(), race_options.difficulty)) {
        std::fprintf(stderr, "carview: --difficulty easy|med|hard|pro|hard+\n");
        exit_code = 2; return false;
      }
    } else if (a == "--ai-mode") {
      if (!race::parse_ai_mode(next(), race_options.ai_mode)) {
        std::fprintf(stderr, "carview: --ai-mode stock|fair|hard\n");
        exit_code = 2; return false;
      }
      if (race_options.ai_mode != race::AiMode::kStock) {
        race_options.rubberband = false;
        race_options.rubberband_tuning.enabled = false;
      }
    } else if (a == "--no-rubberband") {
      race_options.rubberband = false;
      race_options.rubberband_tuning.enabled = false;
      if (race_options.ai_mode == race::AiMode::kStock) race_options.ai_mode = race::AiMode::kFair;
    } else if (a == "--rubberband") {
      race_options.rubberband = true;
      race_options.rubberband_tuning.enabled = true;
    } else if (a == "--rubberband-strength") {
      race_options.rubberband_tuning.strength = float(std::clamp(std::atof(next()), 0.0, 150.0) * 0.01);
    } else if (a == "--rubberband-catchup") {
      race_options.rubberband_tuning.catchup_scale = float(std::clamp(std::atof(next()), 0.0, 150.0) * 0.01);
    } else if (a == "--rubberband-slowdown") {
      race_options.rubberband_tuning.slowdown_scale = float(std::clamp(std::atof(next()), 0.0, 150.0) * 0.01);
    } else {
      handled = false;
    }
    if (handled) continue;
    if (a == "--race-auto") race_auto = 1;
    else if (a == "--race-auto-menus") race_auto = 1, race_auto_menus = true;
    else if (a == "--race-replay") race_options.replay = next();
    else if (a == "--race-seed") race_options.seed = std::strtoull(next(), nullptr, 10);
    else if (a == "--radio-press") radio_press_every = std::atof(next());
    else if (a == "--traffic") traffic_flag = 1;
    else if (a == "--no-traffic") traffic_flag = 0;
    else if (a == "--demo-speed-trap") demo_speed_trap = true;
    else if (a == "--demo-h2h") demo_h2h = true;
    else if (a == "--demo-rally-stage") demo_rally_stage = true;
    else if (a == "--demo-rally-service") demo_rally_service = true;
    else if (a == "--demo-rally-hub") demo_rally_hub = true;
    else if (a == "--demo-rally-final") demo_rally_final = true;
    else if (a == "--demo-rally-last-stage") demo_rally_last_stage = 1;
    else if (a == "--demo-club") demo_club = true;
    else if (a == "--hour") {
      hour = std::fmod(std::fmod(std::atof(next()), 24.0) + 24.0, 24.0);
      hour_explicit = true;
    } else if (a == "--tod-preset") {
      if (!hour_explicit) hour = std::fmod(std::fmod(std::atof(next()), 24.0) + 24.0, 24.0);
      else (void)next();
    } else if (a == "--day-length") {
      const std::string dl = next();
      if (dl == "15m") day_length_scale = 2.0;
      else if (dl == "60m") day_length_scale = 0.5;
      else if (dl == "realtime") day_length_scale = 1827.9 / 86400.0;
      else if (dl == "frozen") day_length_scale = 0.0;
      else day_length_scale = 1.0;
    }
    else if (a == "--traffic-seed") traffic_seed = std::strtoull(next(), nullptr, 10);
    else if (a == "--audio-out") audio_out = next();
    else if (a == "--audio-mix") audio_mix = true;
    else if (a == "--async-stream") async_stream = true;
    else if (a == "--contacts-log") contacts_log_path = next();
    else if (a == "--texture-census") texture_census = true;
    else if (a == "--route") gather_route = std::atoi(next()), gather_route_given = true;
    else if (a == "--language") language = next();
    else if (a == "--no-reverse-z") reverse_z = false;
    else if (a == "--no-cull") backface_cull = false;
    else if (a == "--z-prepass") z_prepass = true;
    else if (a == "--near") {
      near_x = std::atof(next());
      near_z = std::atof(next());
      near_given = true;
    } else if (a == "--spawn") {
      for (double& v : spawn) v = std::atof(next());
      have_spawn = true;
      cli_spawn_given = true;
    } else if (a == "--title-screen") {
      cli_title_screen = true;
    } else if (a == "--title-menu") {
      cli_title_screen = true;
      cli_title_menu = true;
    } else if (a == "--save") {
      save_path = next();
    } else if (a == "--no-save") {
      no_save = true;
    } else if (a == "--import-profile") {
      import_dir = next();
    } else if (a == "--import-profile-again") {
      import_dir = next();
      import_again = true;
    } else if (a == "--menu-png") {
      menu_png = next();
    } else if (a == "--no-collectibles") {
      collectibles_on = false;
    } else if (a == "--reveal") {
      reveal = true;
    } else if (a == "--treasure-map") {
      treasure_map_setting = true;
    } else if (a == "--no-treasure-map") {
      treasure_map_setting = false;
    } else if (a == "--gps-to" && i + 2 < args.size()) {
      cli_gps_x = std::atof(args[++i].c_str());
      cli_gps_z = std::atof(args[++i].c_str());
      has_cli_gps = true;
    } else if (a == "--pr-stunt") {
      cli_pr_stunt = next();
    } else if (a == "--barn-reveal") {
      cli_barn_reveal = next();
    } else if (a == "--outpost-hub") {
      cli_outpost_hub = next();
    } else if (a == "--pause-map-png") {
      pause_map_png = next();
    } else if (a == "--map-zoom") {
      cli_map_zoom = std::clamp(std::atof(next()), 1.0, 24.0);
    } else if (a == "--distance") {
      seed_distance = std::atof(next());
    } else if (a == "--map-png") {
      map_png = next();
    } else if (a == "--career-png") {
      career_png = next();
    }
    else if (a == "--size") {
      const std::string sz_val = next();
      if (sz_val == "auto") {
        cli_graphics.render_height = 0u;
        cli_graphics.scale = 0;
        cli_graphics.base_540p = false;
        size_given = false;
        cli_scale_explicit = true;
      } else if (sz_val == "native") {
        cli_graphics.render_height = carview::modern::kNativePhysicalHeight;
        cli_graphics.scale = 0;
        cli_graphics.base_540p = false;
        cli_scale_explicit = true;
      } else {
        if (!parse_size_arg(sz_val.c_str(), width, height)) {
          exit_code = 2;
          return false;
        }
        size_given = true;
        if (cli_graphics.render_height == carview::modern::kNativePhysicalHeight) {
          cli_graphics.render_height = height;
        }
      }
    } else if (carview::modern::apply_graphics_option(cli_graphics, args, i)) {
      if (a == "--ssao") cli_ssao_explicit = true;
      else if (a == "--contact-shadows") cli_sscs_explicit = true;
      else if (a == "--hex-tiling" || a == "--no-hex-tiling") cli_hextile_explicit = true;
      else if (a == "--velocity-blur") cli_velblur_explicit = true;
      else if (a == "--shadow-pcss") cli_pcss_explicit = true;
      else if (a == "--shadow-distance") cli_shadow_distance_explicit = true;
      else if (a == "--ssr") cli_ssr_explicit = true;
      else if (a == "--volumetric-fog") cli_volfog_explicit = true;
      else if (a == "--car-detail" || a == "--no-car-detail") cli_cardetail_explicit = true;
      else if (a == "--aa") cli_aa_explicit = true;
      else if (a == "--texture-cap") cli_texcap_explicit = true;
      else if (a == "--anisotropy") { cli_aniso_explicit = true; preset_anisotropy = cli_graphics.anisotropy; }
      else if (a == "--model-lod") cli_model_lod_explicit = true;
      else if (a == "--draw-distance") cli_draw_dist_explicit = true;
      else if (a == "--fps-cap") cli_fpscap_explicit = true;
      else if (a == "--render-scale" || a == "--scene-540p" || a == "--no-scene-540p") cli_scale_explicit = true;
      else if (a == "--output") cli_output_explicit = true;
      else if (a == "--vrs" || a == "--no-vrs") cli_vrs_explicit = true;
    } else if (a == "--hdr-pattern") {
      cli_hdr_pattern = uint32_t(std::clamp(std::atoi(next()), 0, 3));
    } else if (a == "--hdr-pattern-nits") {
      cli_hdr_pattern_nits = std::clamp(float(std::atof(next())), 80.0f, 10000.0f);
    } else if (a == "--perf-overlay") {
      cli_perf_overlay = true;
    } else if (a == "--frame-inspector") {
      cli_frame_inspector = true;
    } else if (a == "--inspector-view") {
      cli_inspector_view = carview::parse_inspector_view(next());
    } else if (a == "--help" || a == "-h") {
      drive_usage();
      exit_code = 0; return false;
    } else if (bool settings_takes_val = false; carview::is_settings_option(a, &settings_takes_val)) {
      // Valid settings.txt options applied at DriveSession boot (controls, assists, damage, Slice 12).
      if (settings_takes_val) (void)next();
    } else {
      std::fprintf(stderr, "carview: unknown option %s\n", a.c_str());
      drive_usage();
      exit_code = 2; return false;
    }
  }
  // Resolve active game module & per-game isolated state paths (ARCH-02).
  {
    auto& reg = shift::default_title_registry();
    register_all_carview_games(reg);
    if (game_explicit) {
      active_game = reg.find(game_id);
      if (!active_game) {
        std::fprintf(stderr, "carview: unknown --game '%s' (use --list-games to see registered titles)\n",
                     game_id.c_str());
        exit_code = 2;
        return false;
      }
      game_id = active_game->descriptor().id;
    } else if (!game_root_given.empty()) {
      active_game = reg.detect_from_directory(game_root_given);
      if (active_game) {
        game_id = active_game->descriptor().id;
      } else {
        active_game = reg.find("fh1");
        game_id = "fh1";
      }
    } else {
      active_game = reg.find("fh1");
      game_id = "fh1";
    }
    if (active_game && !active_game->playable_runtime_ready()) {
      std::fprintf(stderr,
                   "carview: game '%s' (%s) is registered as descriptor-only; playable drive runtime is not yet enabled\n",
                   active_game->descriptor().id.c_str(), active_game->descriptor().display_name.c_str());
      exit_code = 2;
      return false;
    }
    const std::filesystem::path state_base =
        !play_dir.empty() ? play_dir : carview::settings_path().parent_path();
    resolved_state_paths = shift::resolve_game_state_paths(state_base, game_id, /*prefer_legacy_fh1=*/true);
  }
  if (record_session_dir.empty()) {
    if (const char* env_rec = std::getenv("SHIFT_RECORD_SESSION"); env_rec && *env_rec) {
      record_session_dir = env_rec;
    }
  }
  // Apply scalable Phase A + B SOTA defaults per graphics preset unless explicitly overridden via CLI/settings.
  // Both desktop and Android share resolve_graphics_preset() as the single source of truth.
#ifdef __ANDROID__
  // Fresh Android installs must not inherit the desktop-ish smooth-60
  // default on ARM Mali: on Mali-G57 it means 720p base, 2x MSAA and high
  // draw distance before DRS collapses the image.  Use the Mali profile
  // unless the user explicitly chose a preset/MSAA/shadow setting.
  if (!cli_preset_explicit && preset_name.empty() && !cli_msaa_explicit && !cli_shadows_explicit) {
    const AndroidSystemVulkan probe = probe_android_system_vulkan();
    preset_name = probe.legacy_vulkan11 ? "mali-legacy"
                  : probe.gpu.vendorID == 0x13b5 ? "mali-performance"
                                                 : "smooth-60";
  }
#endif
  {
    carview::GraphicsPresetSpec pspec;
    if (carview::resolve_graphics_preset(preset_name, pspec)) {
      low_preset = pspec.low_preset;
      preset_reflection_rate = pspec.env_map_rate;
      if (!cli_msaa_explicit) {
        msaa = pspec.msaa;
        cli_graphics.msaa = pspec.msaa;
      } else {
        cli_graphics.msaa = carview::modern::clamp_msaa(msaa);
      }
      if (!cli_shadows_explicit && shadows_flag.empty()) shadows_flag = pspec.shadows;
      if (!cli_bloom_explicit && bloom_flag < 0) bloom_flag = pspec.bloom ? 1 : 0;
      if (!cli_aniso_explicit) {
        cli_graphics.anisotropy = pspec.anisotropy;
        preset_anisotropy = pspec.anisotropy;
      }
      if (!cli_model_lod_explicit) cli_graphics.model_lod = pspec.model_lod;
      if (!cli_draw_dist_explicit) cli_graphics.draw_distance = pspec.draw_distance;
#ifdef __ANDROID__
      if (!cli_shadow_distance_explicit) cli_graphics.shadow_distance = pspec.shadow_distance;
#endif
      if (!cli_ssao_explicit) cli_graphics.ssao = pspec.gtao;
      if (!cli_sscs_explicit) cli_graphics.contact_shadows = pspec.contact_shadows;
      if (!cli_hextile_explicit) cli_graphics.hex_tiling = pspec.hex_tiling;
      if (!cli_velblur_explicit) cli_graphics.velocity_blur = pspec.velocity_blur;
      if (!cli_pcss_explicit) cli_graphics.shadow_pcss = pspec.shadow_pcss;
      if (!cli_ssr_explicit) cli_graphics.ssr = pspec.ssr;
      if (!cli_volfog_explicit) cli_graphics.volumetric_fog = pspec.volumetric_fog;
      if (!cli_cardetail_explicit) cli_graphics.car_detail = pspec.car_detail;
      if (!cli_fpscap_explicit && pspec.target_fps > 0) cli_graphics.fps_cap = pspec.target_fps;
    }
#ifdef __ANDROID__
    {
      // Android mobile display/memory knobs only (VRS, resolution scale, CAS, texture cap, motion blur/DoF).
      // Shared quality fields (MSAA, shadows, bloom, SSAO, SSCS, PCSS, SSR, fog, aniso, env-map rate, target_fps)
      // come strictly from resolve_graphics_preset() above so Android and desktop presets never contradict.
      std::string pl = preset_name;
      for (char& ch : pl) ch = char(std::tolower(static_cast<unsigned char>(ch)));
      if (pl == "low-power" || pl == "low_power" || pl == "ultra-low-30" || pl == "ultra-low") {
        if (!cli_aa_explicit) cli_graphics.aa = carview::modern::AaMode::kOff;
        if (!cli_vrs_explicit) cli_graphics.vrs = true;
        if (!cli_texcap_explicit) cli_graphics.texture_cap = carview::modern::TextureCap::k512;
        if (!cli_scale_explicit) {
          cli_graphics.scale = 1;
          cli_graphics.base_540p = true;
        }
        if (!cli_output_explicit) {
          cli_graphics.upscaler = carview::modern::Upscaler::kCas;
          cli_graphics.sharpening = 55.0f;
        }
        if (motion_blur_flag < 0) motion_blur_flag = 0;
        if (dof_flag < 0) dof_flag = 0;
      } else if (pl == "performance-120" || pl == "performance_120" || pl == "odin-120") {
        if (!cli_aa_explicit) cli_graphics.aa = carview::modern::AaMode::kOff;
        if (!cli_vrs_explicit) cli_graphics.vrs = true;
        if (!cli_texcap_explicit) cli_graphics.texture_cap = carview::modern::TextureCap::k1024;
        if (!cli_scale_explicit) {
          cli_graphics.scale = 1;
          cli_graphics.base_540p = true;
        }
        if (!cli_output_explicit) {
          cli_graphics.upscaler = carview::modern::Upscaler::kCas;
          cli_graphics.sharpening = 65.0f;
        }
        if (motion_blur_flag < 0) motion_blur_flag = 0;
        if (dof_flag < 0) dof_flag = 0;
      } else if (pl == "smooth-60" || pl == "smooth_60" || pl == "balanced-40" || low_preset) {
        if (!cli_aa_explicit) cli_graphics.aa = carview::modern::AaMode::kOff;
        if (!cli_vrs_explicit) cli_graphics.vrs = true;
        if (!cli_texcap_explicit) cli_graphics.texture_cap = carview::modern::TextureCap::k1024;
        if (!cli_fpscap_explicit && pl == "balanced-40") cli_graphics.fps_cap = 40;
        if (!cli_scale_explicit) {
          cli_graphics.scale = 1;
          cli_graphics.base_540p = false;
        }
        if (!cli_output_explicit && cli_graphics.scale != 0) {
          cli_graphics.upscaler = carview::modern::Upscaler::kCas;
          cli_graphics.sharpening = 55.0f;
        }
        if (motion_blur_flag < 0) motion_blur_flag = 0;
        if (dof_flag < 0) dof_flag = 0;
      } else if (pl == "mali-performance") {
        // Entry-level Mali profile: preserve full-resolution UI, render the 3D scene at
        // the 540p base and upscale with CAS. Shared quality settings come from the
        // preset spec above; explicit user overrides always win.
        if (!cli_aa_explicit) cli_graphics.aa = carview::modern::AaMode::kFxaaWorld;
        if (!cli_vrs_explicit) cli_graphics.vrs = true;
        if (!cli_texcap_explicit) cli_graphics.texture_cap = carview::modern::TextureCap::k1024;
        if (!cli_scale_explicit) {
          cli_graphics.scale = 1;
          cli_graphics.base_540p = true;
        }
        if (!cli_output_explicit) {
          cli_graphics.upscaler = carview::modern::Upscaler::kCas;
          cli_graphics.sharpening = 55.0f;
        }
        if (motion_blur_flag < 0) motion_blur_flag = 0;
        if (dof_flag < 0) dof_flag = 0;
      } else if (pl == "mali-legacy" || pl == "mali_legacy" || pl == "vulkan-1.1") {
        if (!cli_aa_explicit) cli_graphics.aa = carview::modern::AaMode::kFxaaWorld;
        if (!cli_vrs_explicit) cli_graphics.vrs = true;
        if (!cli_texcap_explicit) cli_graphics.texture_cap = carview::modern::TextureCap::k1024;
        if (!cli_scale_explicit) {
          cli_graphics.scale = 1;
          cli_graphics.base_540p = true;
        }
        if (!cli_output_explicit) {
          cli_graphics.upscaler = carview::modern::Upscaler::kCas;
          cli_graphics.sharpening = 55.0f;
        }
        if (motion_blur_flag < 0) motion_blur_flag = 0;
        if (dof_flag < 0) dof_flag = 0;
      } else if (pl == "mali-balanced") {
        if (!cli_aa_explicit) cli_graphics.aa = carview::modern::AaMode::kFxaaWorld;
        if (!cli_vrs_explicit) cli_graphics.vrs = true;
        if (!cli_texcap_explicit) cli_graphics.texture_cap = carview::modern::TextureCap::k1024;
        if (!cli_scale_explicit) {
          cli_graphics.scale = 1;
          cli_graphics.base_540p = false;
        }
        if (!cli_output_explicit) {
          cli_graphics.upscaler = carview::modern::Upscaler::kCas;
          cli_graphics.sharpening = 55.0f;
        }
        if (motion_blur_flag < 0) motion_blur_flag = 0;
        if (dof_flag < 0) dof_flag = 0;
      } else if (pl == "mali-quality") {
        if (!cli_aa_explicit) cli_graphics.aa = carview::modern::AaMode::kFxaaWorld;
        if (!cli_vrs_explicit) cli_graphics.vrs = true;
        if (!cli_scale_explicit) {
          cli_graphics.scale = 0;
          cli_graphics.base_540p = false;
        }
        if (!cli_texcap_explicit) cli_graphics.texture_cap = carview::modern::TextureCap::kFull;
        if (dof_flag < 0) dof_flag = 0;
      } else if (pl == "quality-30" || pl == "quality_30") {
        if (!cli_aa_explicit) cli_graphics.aa = carview::modern::AaMode::kFxaaWorld;
        if (!cli_vrs_explicit) cli_graphics.vrs = true;
        if (!cli_scale_explicit) {
          cli_graphics.scale = 0;
          cli_graphics.base_540p = false;
        }
        if (!cli_texcap_explicit) cli_graphics.texture_cap = carview::modern::TextureCap::kFull;
        if (dof_flag < 0) dof_flag = 0;
      } else if (pl.empty() || pl == "retail" || pl == "original" || pl == "default") {
        if (!cli_scale_explicit && !size_given) {
          cli_graphics.scale = 1;
          cli_graphics.base_540p = false;
          cli_graphics.render_height = 0u;
        }
        if (!cli_vrs_explicit) cli_graphics.vrs = true;
        if (!cli_fpscap_explicit) cli_graphics.fps_cap = 0;
        if (!cli_output_explicit) {
          cli_graphics.upscaler = carview::modern::Upscaler::kCas;
          cli_graphics.sharpening = 45.0f;
        }
      } else if (pl == "ultra" || pl == "best-graphics" || pl == "high" || pl == "quality-60") {
        if (!cli_vrs_explicit) cli_graphics.vrs = true;
        if (!cli_scale_explicit) {
          cli_graphics.scale = 0;
          cli_graphics.base_540p = false;
        }
        if (!cli_texcap_explicit) cli_graphics.texture_cap = carview::modern::TextureCap::kFull;
      }
    }
#endif
  }
  // Unified resolution & Retina HiDPI default:
  // - An explicit --size WxH without --render-scale sets the 3D render height directly.
  // - Otherwise desktop windowed/fullscreen launches default to auto (scale = 0), which
  //   renders 3D at 1x logical display resolution (avoiding 4x Retina overshading on macOS).
  if (!cli_scale_explicit) {
    if (size_given) {
      cli_graphics.render_height = height;
      cli_graphics.scale = 0;
      cli_graphics.base_540p = false;
    }
#ifndef __ANDROID__
    else if (!headless && !bench) {
      cli_graphics.render_height = 0u;
      cli_graphics.scale = 0;
      cli_graphics.base_540p = false;
    }
#endif
  }
  // Apply deterministic defaults for named benchmark scenarios (--bench-scenario).
  if (bench_scenario_set) {
    using S = carview::bench::Scenario;
    switch (bench_scenario) {
      case S::kNoonCruise:
        if (!hour_explicit) hour = 12.0;
        bench_full_fx = true;
        hud = true;
        if (traffic_flag < 0) traffic_flag = 1;
        if (!cruise_kmh_explicit) cruise_kmh = 85.0;
        if (!bench_warmup_explicit) bench_warmup_sec = std::min(1.0, seconds * 0.25);
        break;
      case S::kMidnightLights:
        if (!hour_explicit) hour = 2.0;
        bench_full_fx = true;
        hud = true;
        if (traffic_flag < 0) traffic_flag = 1;
        if (!cruise_kmh_explicit) cruise_kmh = 80.0;
        if (!bench_warmup_explicit) bench_warmup_sec = std::min(1.0, seconds * 0.25);
        break;
      case S::kCockpitMirrors:
        if (!hour_explicit) hour = 12.0;
        camera_mode = int(drive::CameraMode::kCockpit);
        bench_full_fx = true;
        hud = true;
        if (traffic_flag < 0) traffic_flag = 1;
        if (!cruise_kmh_explicit) cruise_kmh = 80.0;
        if (!bench_warmup_explicit) bench_warmup_sec = std::min(1.0, seconds * 0.25);
        break;
      case S::kRacePack:
        if (race_event.empty()) race_event = "FR22";
        if (race_auto < 0) race_auto = 1;
        bench_full_fx = true;
        hud = true;
        if (!bench_warmup_explicit) bench_warmup_sec = std::min(1.0, seconds * 0.25);
        break;
      case S::kAutoshowStudio:
        bench_full_fx = true;
        hud = true;
        if (traffic_flag < 0) traffic_flag = 0;
        if (!bench_warmup_explicit) bench_warmup_sec = std::min(0.5, seconds * 0.2);
        break;
      case S::kUi4Heavy:
        bench_full_fx = true;
        hud = true;
        if (traffic_flag < 0) traffic_flag = 0;
        if (!bench_warmup_explicit) bench_warmup_sec = std::min(0.5, seconds * 0.2);
        break;
      case S::kColdBootSwitch:
        bench_full_fx = true;
        hud = true;
        if (traffic_flag < 0) traffic_flag = 1;
        if (!bench_warmup_explicit) bench_warmup_sec = std::min(0.5, seconds * 0.2);
        break;
      case S::kCustom:
        break;
    }
    if (!size_given) width = 1280, height = 720;
  }
  if (bench && bench_full_fx) {
    hud = true;
    bench_audio = true;
  }
  if (save_settings) {
    std::string e;
    const auto file = carview::settings_path();
    if (file.empty() || !carview::write_settings(file, args, &e)) {
      std::fprintf(stderr, "carview: --save-settings: %s\n", file.empty() ? "no user folder" : e.c_str());
      exit_code = 1; return false;
    }
    std::printf("settings: saved %s\n", file.string().c_str());
  }
  return true;
}

int run_headless_menu_dumps(const DriveConfig& cfg, UiFontCache& font_cache) {
    {
      const char* g = std::getenv("SHIFT_GAME_ROOT");
      const char* s = std::getenv("SHIFT_STATE_ROOT");
      load_ui_fonts(!cfg.game_root_given.empty() ? cfg.game_root_given : std::filesystem::path(g ? g : ""), font_cache,
                    std::filesystem::path(s ? s : ""));
    }
    // The HUD with the pause menu open, the second item chosen, at scale 3.
    HudState st;
    st.kmh = 87;
    st.gear = 3;
    st.rpm = 5400;
    st.redline_rpm = 8000;
    st.banner = "NIS_SkylineGTRVSpecII_02 - [ ] pick a car  R back on the road";
    PauseMenu menu;
    menu.show();
    menu.move(1);
    menu.fill(st);
    // SHIFT_MENU_SAMPLE=shop or autoshow: those panels' longest lines.
    carview::CareerBoard sample_board;
    bool has_board = false;
    if (const char* sample = std::getenv("SHIFT_MENU_SAMPLE")) {
      st.menu.clear();
      if (std::string(sample) == "shop") {
        st.menu_title = "upgrades  S 700  4,075,645 CR  sign discount 100";
        for (const char* l : {"pistons compression  [level 3]  owned", "transmission  [stock 0]  fitted",
                              "tire width front  [level 11]  12,500 CR", "weight reduction  [level 3]  fitted"})
          st.menu.push_back(l);
      } else if (std::string(sample) == "career") {
        carview::CareerSummary cs;
        cs.level_name = "Orange", cs.wristband_points = 41250, cs.credits = 4075645, cs.total_winnings = 13225340;
        cs.races = 87, cs.victories = 52, cs.podiums = 74, cs.garage_cars = 38;
        cs.club_cars = 12, cs.club_done = 9, cs.club_total = 30, cs.has_rally = true, cs.rallies = 3, cs.rally_stages = 9;
        carview::CareerPage page;
        page.open(cs, cars::list_packs(std::getenv("SHIFT_STATE_ROOT") ? std::getenv("SHIFT_STATE_ROOT") : ""));
        page.move(6);
        int sel = 0;
        page.fill(st.menu_title, st.menu, sel);
        auto& b = sample_board;
        b.band_name = "ORANGE WRISTBAND", b.band_next = "Purple", b.points = 41250, b.band_lo = 30000, b.band_hi = 60000;
        b.credits = cs.credits, b.winnings = cs.total_winnings, b.races = 87, b.wins = 52, b.podiums = 74;
        b.garage = 38, b.signs = 64, b.barns = 9, b.barns_total = 9, b.club_done = 9, b.club_total = 30;
        b.rally = true, b.rally_level = 4, b.rally_xp = 18200, b.rallies = 3, b.rally_wins = 2;
        b.packs_owned = page.packs_owned(), b.packs_total = page.packs_total();
        has_board = true;
      } else {
        st.menu_title = "autoshow  137/137  available 13,225,340 CR";
        for (const char* l : {"R1 999  FER_F40Competizione_89  1,000,000 CR", "B 437  MIT_LancerEvoXGSR_08  52,000 CR"})
          st.menu.push_back(l);
      }
      st.menu_selected = 1;
    }
    if (!write_menu_png(st, cfg.menu_png.string(), has_board ? &sample_board : nullptr)) return 1;
    {
      // Beside it, <name>_hud.png: free roam's HUD with a discovery card.
      carview::DriveHud d;
      d.kmh = 87, d.rpm = 5200, d.redline_rpm = 7500, d.gear = 3, d.time = 1.5;
      d.credits = 1300, d.band_name = "YELLOW WRISTBAND", d.band_points = 50, d.band_hi = 220;
      const auto sign = carview::notify_text(carview::NotifyKind::kDiscountSigns, {}, {"12", "100"}, {"12%"});
      d.popup_kind = carview::NotifyKind::kDiscountSigns;
      d.popup_title = sign.title, d.popup_text = sign.message, d.popup_at = 0;
      d.popup_progress = 0.12;
      carview::ui::List list;
      list.rect(0, 0, 1280, 720, carview::ui::rgba(70, 92, 120), 0, carview::ui::rgba(150, 128, 96));
      carview::build_drive_hud(list, d, 1280, 720);
      std::vector<uint8_t> rgba;
      carview::ui::rasterize(list.items(), rgba, 1280, 720);
      auto hud_png = cfg.menu_png;
      hud_png.replace_filename(cfg.menu_png.stem().string() + "_hud.png");
      if (!write_png(hud_png.string(), 1280, 720, 4, rgba.data())) return 1;
      std::printf("hud: 1280x720 to %s\n", hud_png.string().c_str());
    }
    {
      // And <name>_race.png: a race's HUD mid-race, driving the wrong way.
      carview::RaceHud r;
      r.phase = carview::RaceHud::kRacing, r.event = "SAMPLE", r.circuit = true, r.lap = 2, r.laps = 4;
      r.place = 3, r.cars = 8, r.clock = 74.2, r.best_lap = 40.07, r.wrong_way = true;
      for (int i = 1; i <= 8; ++i)
        r.rows.push_back({i == 3 ? "YOU" : "OPPONENT " + std::to_string(i), i, i == 3, false, -1});
      carview::DriveHud d;
      d.kmh = 42, d.rpm = 3100, d.redline_rpm = 7500, d.gear = 2, d.time = 0.1, d.race = &r;
      carview::ui::List list;
      list.rect(0, 0, 1280, 720, carview::ui::rgba(70, 92, 120), 0, carview::ui::rgba(150, 128, 96));
      carview::build_drive_hud(list, d, 1280, 720);
      std::vector<uint8_t> rgba;
      carview::ui::rasterize(list.items(), rgba, 1280, 720);
      auto race_png = cfg.menu_png;
      race_png.replace_filename(cfg.menu_png.stem().string() + "_race.png");
      if (!write_png(race_png.string(), 1280, 720, 4, rgba.data())) return 1;
      std::printf("race: 1280x720 to %s\n", race_png.string().c_str());
    }
    for (int page = 0; page < 4; ++page) {
      // And <name>_results<page>.png: the FINISHED banner, the cash reward,
      // then (2) the RACE RESULTS table.
      carview::RaceHud r;
      r.phase = carview::RaceHud::kFinished, r.event = "SAMPLE", r.circuit = true, r.laps = 4;
      r.place = 6, r.cars = 8, r.clock = 186, r.finish_time = 182, r.credits = 2500, r.wristband = 400;
      r.results_page = page == 2 ? 0 : page == 3 ? 2 : page, r.results_table = page == 2, r.balance = 4078145;
      if (page == 2) {
        const char* who[] = {"Alan Brewer", "Marko Baran", "Peter Bankov", "User", "Don Funk", "Jason Zander", "Scott Mitchell", "Bjorn Rettig"};
        const char* cars[] = {"Lancer Evo.6 GSR", "Range Rover'12", "Jeep SRT8 '12", "Nissan GT-R R34", "Nissan GT-R R34", "Audi Quattro", "Nissan GT-R R34", "Audi RS 4"};
        const int pis[] = {510, 511, 509, 461, 508, 507, 508, 507};
        const double best[] = {38.109, 37.472, 38.337, 39.960, 39.375, 39.173, 40.033, 39.864};
        const double total[] = {162.187, 162.562, 164.211, 164.961, 165.682, 166.026, 166.391, 167.381};
        for (int i = 0; i < 8; ++i) {
          carview::RaceHudRow row;
          row.name = who[i], row.place = i + 1, row.player = i == 3, row.finished = true, row.time = total[i];
          row.car = cars[i], row.car_class = i == 3 ? "B" : "A", row.pi = pis[i], row.best_lap = best[i];
          r.rows.push_back(row);
        }
      }
      r.band_before = 41250 - 400, r.band_after = 41250, r.band_lo = 30000, r.band_hi = 60000;
      r.band_name = "Orange", r.band_next = "Purple";
      r.base_credits = 2000, r.mileage_bonus = 200, r.difficulty_pct = 15, r.difficulty_bonus = 330, r.credits = 2530;
      if (page == 3) r.band_name = "Blue", r.band_up = true;
      carview::DriveHud d;
      d.race = &r, d.time = 10;
      carview::ui::List list;
      list.rect(0, 0, 1280, 720, carview::ui::rgba(70, 92, 120), 0, carview::ui::rgba(150, 128, 96));
      carview::build_drive_hud(list, d, 1280, 720);
      std::vector<uint8_t> rgba;
      carview::ui::rasterize(list.items(), rgba, 1280, 720);
      auto res_png = cfg.menu_png;
      res_png.replace_filename(cfg.menu_png.stem().string() + "_results" + std::to_string(page) + ".png");
      if (!write_png(res_png.string(), 1280, 720, 4, rgba.data())) return 1;
      std::printf("results: 1280x720 to %s\n", res_png.string().c_str());
    }
    // Extended UI audit renders for visual parity verification against oracle frames.
    auto dump_hud = [&](const std::string& suffix, const carview::DriveHud& d) {
      carview::ui::List list;
      list.rect(0, 0, 1280, 720, carview::ui::rgba(58, 80, 108), 0, carview::ui::rgba(146, 122, 92));
      carview::build_drive_hud(list, d, 1280, 720);
      std::vector<uint8_t> rgba;
      carview::ui::rasterize(list.items(), rgba, 1280, 720);
      auto out_p = cfg.menu_png;
      out_p.replace_filename(cfg.menu_png.stem().string() + suffix + ".png");
      if (!write_png(out_p.string(), 1280, 720, 4, rgba.data())) return false;
      std::printf("audit: 1280x720 to %s\n", out_p.string().c_str());
      return true;
    };
    {
      carview::TitleScreenHud ts;
      ts.active = true;
      carview::DriveHud d;
      d.title_screen = &ts, d.time = 0.0;
      if (!dump_hud("_title_splash", d)) return 1;
      ts.menu.show_menu();
      ts.menu.has_save = true;
      if (!dump_hud("_title_menu", d)) return 1;
    }
    {
      carview::WorldMarkerHud wm;
      wm.visible = true, wm.in_range = true, wm.screen_x = 580, wm.screen_y = 260;
      wm.title = "RECARO RED ROCK RAMPAGE", wm.subtitle = "FESTIVAL RACE  •  CLASS B OR LOWER";
      wm.prompt = "ENTER NOW", wm.badge = "NEW", wm.eligible = true;
      carview::SkillChainHud sk;
      sk.active = true, sk.chain_points = 750, sk.multiplier = 2, sk.last_skill = "GREAT DRIFT", sk.last_points = 250;
      sk.popularity_rank = 238, sk.popularity_progress = 0.65;
      carview::DriveHud d;
      d.kmh = 114, d.rpm = 5600, d.redline_rpm = 7500, d.gear = 3, d.time = 2.0;
      d.world_marker = &wm, d.skills = &sk;
      if (!dump_hud("_freeroam_marker", d)) return 1;
    }
    {
      carview::RaceHud r;
      r.phase = carview::RaceHud::kGrid, r.event = "RECARO RED ROCK RAMPAGE", r.event_type = "FESTIVAL RACE";
      r.grid_menu_open = true;
      r.grid_menu = {"START RACE", "< DIFFICULTY: MED (+5%) >", "QUIT RACE"};
      r.grid_selected = 0;
      r.grid_car_info = "1995 Volkswagen Corrado VR6  [D 285]";
      carview::DriveHud d;
      d.race = &r, d.time = 1.0;
      if (!dump_hud("_race_grid", d)) return 1;
    }
    {
      carview::RaceHud r;
      r.phase = carview::RaceHud::kFinished, r.results_page = 3, r.won_car_name = "1997 Mazda RX-7";
      carview::DriveHud d;
      d.race = &r, d.time = 10.0;
      if (!dump_hud("_won_car", d)) return 1;
    }
    {
      carview::CeremonyHud c;
      c.active = true, c.headline = "NEW WRISTBAND EARNED!", c.band_name = "GREEN WRISTBAND";
      c.band_colour = "GREEN", c.subtitle = "7 NEW FESTIVAL EVENTS UNLOCKED!";
      c.bonus_car = "1997 Mazda RX-7";
      carview::DriveHud d;
      d.ceremony = &c, d.time = 2.0;
      if (!dump_hud("_ceremony", d)) return 1;
    }
    std::printf("menu: 1280x720 to %s\n", cfg.menu_png.string().c_str());
    return 0;
}

}  // namespace carview
