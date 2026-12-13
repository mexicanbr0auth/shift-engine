// Parsed CLI + Settings configuration for `carview --drive` and headless menu
// audit image dumps.
#pragma once

#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

#include "audio_host.h"
#include "benchmark.h"
#include "frame_inspector.h"
#include "perf_overlay.h"
#include "race_view.h"
#include "render_modern.h"
#include "shift/game_module.h"
#include "shift/title_registry.h"
#include "touch_controls.h"
#include "world/world.h"

namespace carview {

struct UiFontCache;

struct DriveConfig {
  std::chrono::steady_clock::time_point drive_start_tp = std::chrono::steady_clock::now();
  bench::StartupMetrics bench_startup{};

  bool post_on = true;
  int bloom_flag = -1;
  int motion_blur_flag = -1;
  int dof_flag = -1;
  double exposure_given = 0;
  bool low_preset = false;
  std::string shadows_flag;
  std::filesystem::path bake_dir, script_path, world_dir, cache_path;
  double near_x = world::kDumpCameraX;
  double near_z = world::kDumpCameraZ;
  double near_heading = world::kDumpCameraHeading;
  double cruise_kmh = 40;
  double spawn[4] = {0, 0, 0, 0};
  std::filesystem::path game_root_given;
  bool near_given = false, have_spawn = false, cli_spawn_given = false, fast_travel = false, fast_travel_has_y = false,
       render_ground = false, async_stream = false, flat_world = false, no_props = false, no_far = false,
       no_trees = false;
  bool cli_title_screen = false, cli_title_menu = false;
  // The hub rooms (MENU-02): --hub-studio keeps the engine's studio stage in
  // place of the rooms' own tracks; --hub-shot <room> <png> (a harness: autoshow,
  // workshop, paintshop, garage) opens the room's first screen once free roam is
  // up, captures it after --hub-shot-delay seconds and quits; with
  // --hub-shot-round-trip it then closes the room, captures free roam
  // (<png>_roam.png), opens the room again and captures <png>_again.png.
  bool cli_hub_studio = false;
  std::string cli_hub_shot_room;
  std::filesystem::path cli_hub_shot_png;
  double cli_hub_shot_delay = 4.0;
  bool cli_hub_shot_round_trip = false;
  bool bench = false;
  bench::Scenario bench_scenario = bench::Scenario::kCustom;
  bool bench_scenario_set = false;
  std::filesystem::path bench_json_path, bench_csv_path;
  bool bench_full_fx = false;
  bool bench_audio = false;
  double bench_warmup_sec = 0.0;
  bool bench_warmup_explicit = false;
  std::string preset_name = "retail";
  bool cruise_kmh_explicit = false;
  uint32_t window_frames_limit = 0;
  FrameStats frame_stats;
  uint32_t msaa = 4;
  std::filesystem::path world_reference_path;
  std::string car, out, run = "slalom", view = "chase";
  uint32_t width = 960, height = 540;
  bool size_given = false;
  bool fullscreen = false;
  double seconds = 6, every = 1;
  bool headless = false;
  bool hud = false;
  std::filesystem::path save_path, menu_png;
  std::filesystem::path import_dir;
  bool import_again = false;
  bool no_save = false;
  bool validation = std::getenv("SHIFT_VALIDATION") != nullptr;
  std::filesystem::path sound_dir = "out/sound", audio_out;
  // --audio-mix: the --audio-out render carries the whole driving mix (tyres,
  // wind, impacts, surfaces, ambience), not only the engine.
  bool audio_mix = false;
  bool sound = true, sound_given = false;
  bool radio_on = true;
  double radio_press_every = 0;
  AudioConfig audio_cfg;
  std::string race_event;
  RaceView::Options race_options;
  int race_auto = -1;
  bool race_auto_menus = false;  // --race-auto-menus: the AI drives, the race screens still show
  std::filesystem::path play_dir;
  int traffic_flag = -1;
  double hour = 12;
  double day_length_scale = 1.0;
  bool hour_explicit = false;
  uint64_t traffic_seed = 1;
  std::filesystem::path contacts_log_path;
  bool texture_census = false;
  bool collectibles_on = true, reveal = false, treasure_map_setting = false;
  bool has_cli_gps = false;
  double cli_gps_x = 0.0, cli_gps_z = 0.0;
  std::string cli_pr_stunt, cli_outpost_hub;
  std::string cli_barn_reveal;  // --barn-reveal: a barn rumour's map reveal once the world is up (testing)
  bool demo_speed_trap = false, demo_h2h = false;
  bool demo_rally_stage = false, demo_rally_service = false, demo_club = false;
  // The Rally hub at start, every championship unlocked and the heats won
  // (in memory; the save given with --save takes it).
  bool demo_rally_hub = false;
  // The first championship's end at start (every stage driven, champion):
  // the final's screens (Q212).
  bool demo_rally_final = false;
  // The final (MS_RALLY_02) at its last stage: the Rally world, stages 1-3
  // recorded in the lead, then stage 4 driven (with --race-auto, the real
  // finish and the final's screens). 1: switch to the Rally world; 2: start.
  int demo_rally_last_stage = 0;
  std::filesystem::path pause_map_png;
  double cli_map_zoom = 4.5;
  double seed_distance = 0;
  std::filesystem::path map_png, career_png;
  int gather_route = 0;
  bool gather_route_given = false;
  int camera_mode = 0;
  std::string language = "EN";
  bool reverse_z = true;
  bool backface_cull = (std::getenv("SHIFT_NO_CULL") == nullptr);
  bool z_prepass = (std::getenv("SHIFT_Z_PREPASS") != nullptr);
  float preset_reflection_rate = 1.0f;
  float preset_anisotropy = -1.0f;
  modern::GraphicsSettings cli_graphics;
  bool cli_ssao_explicit = false;
  bool cli_sscs_explicit = false;
  bool cli_drs_explicit = false;
  bool cli_hextile_explicit = false;
  bool cli_velblur_explicit = false;
  bool cli_pcss_explicit = false;
  bool cli_ssr_explicit = false;
  bool cli_volfog_explicit = false;
  bool cli_cardetail_explicit = false;
  bool cli_preset_explicit = false;
  bool cli_msaa_explicit = false;
  bool cli_aa_explicit = false;
  bool cli_texcap_explicit = false;
  bool cli_fpscap_explicit = false;
  bool cli_scale_explicit = false;
  bool cli_output_explicit = false;
  bool cli_aniso_explicit = false;
  bool cli_model_lod_explicit = false;
  bool cli_draw_dist_explicit = false;
  uint32_t cli_hdr_pattern = 0;
  float cli_hdr_pattern_nits = 1000.0f;
  bool cli_perf_overlay = false;
  bool cli_frame_inspector = false;
  bool debug_title = false;  // R3-UI-18: show live telemetry in window title only when explicitly requested
  InspectorView cli_inspector_view = InspectorView::kColor;
  std::vector<std::string> args;
  bool photo_through_walls_cli = false;
  bool photo_wider_limits_cli = false;
  bool timed_autosave = false;  // --timed-autosave: the engine's 30 s save (an extra; the original saves at checkpoints)
  std::filesystem::path demo_photo_png;
  std::filesystem::path demo_replay_png;
  std::filesystem::path demo_achievements_png;
  std::filesystem::path demo_touch_hud_png;
  std::filesystem::path demo_upgrade_shop_png;
  TouchControls touch_controls;
  std::string android_gpu_driver = "auto";
  std::string graphics_backend = "auto";
  int display_brightness = 60;  // 0..100 (Main/Gamma * 100, default 60)
  bool display_brightness_explicit = false;
  bool subtitles_enabled = false;  // Main/Subtitles (default DISABLE when UI/audio languages match)
  bool subtitles_explicit = false;
  bool list_backends = false;
  bool save_settings = false;
  bool no_title = false;
  bool skip_intro_movies = false;
  bool show_copyright_screen = false;  // default OFF (auto-skip P_STA_Disclaimer at boot); opt-in via Settings / --show-copyright-screen
  bool start_in_single_player = false;
  bool skip_vo_with_a = true;
  bool metric_units = false;  // the original defaults to miles (Q277)
  bool story_intro_cli = false;
  std::string cli_campaign_stage;
  // Capture entry point: `--cutscene <name> [--cutscene-time <s>]` plays a
  // disc cutscene frozen at that time.
  std::string cli_cutscene;
  double cli_cutscene_time = 0.0;
  std::filesystem::path telemetry_json_path;
  std::filesystem::path record_session_dir;
  // --autoplay <script> [--autoplay-out <dir>] (autoplay.h).
  std::filesystem::path autoplay_script, autoplay_out;
  std::string capture_times_csv;
  std::filesystem::path cli_fmv_path;
  std::filesystem::path mods_root;
  bool mods_off = false;
  bool mods_native = false;
  bool cli_dev_hints = (std::getenv("SHIFT_DEV_HINTS") != nullptr && std::string(std::getenv("SHIFT_DEV_HINTS")) == "1");
  std::filesystem::path sync_folder;
  std::string device_name, profile_name;
  std::string bench_switch_car;
  // Multi-game title selection (ARCH-02): canonical id ("fh1", "fh2", "fm3", "fm4").
  std::string game_id = "fh1";
  bool game_explicit = false;
  bool list_games = false;
  int ai_count = 0;             // --ai-count N: extra AI race opponents on FM3/FH2 circuits
  int telemetry_page = -1;      // --telemetry-page 0..4: live Motorsport Telemetry HUD (UI-15)
  // Multi-game showroom mode (ARCH-26, FH2-07, FM3-09).
  bool showroom = false;        // --showroom [room]: interactive / animated car showroom
  std::string showroom_room;    // optional room name (uiautoshow, uiworkshop, uipaintshop, UITrack, UIWhite, UILivery, UIupgrades)
  std::string cam_preset;       // --cam-preset <name>: UICarTargetCameraPresets.xml preset override
  std::string cam_seq;          // --cam-seq <name>: camera.zip XML member / sequence override
  std::string game_mode;        // --mode <freeroam|roadtrip|bucketlist|championship|showcase|season|circuit|p2p|multiclass|drag|drift|timetrial>
  std::string ui_screen = "hud";  // --ui-screen <hud|pause|map|season|prerace|postrace>
  bool play_intro = false;        // --play-intro [vpath]: play title intro .bik/.wmv before driving (skippable)
  std::string intro_video_vpath;  // optional explicit VFS video path override
  std::filesystem::path disc2_path;  // --disc2 <dir|iso>: mount FM3/FM4 Disc 2 STFS content & DB merge overlay
  std::filesystem::path tu_path;     // --tu <zip|stfs|dir>: Title Update STFS overlay mount (FH2/FM3/FM4)
  std::filesystem::path dlc_dir;     // --dlc-dir <dir>: mount directory of FM4/FM3/FH1 STFS DLC packs
  std::string tod_preset;            // --tod <morning|noon|afternoon|dusk|night>: FM4 Multi-TOD IBL lighting preset
  bool sim_steering = false;         // --sim-steering: enable FM4 Simulation Steering mode
  std::string showcase_name;         // --showcase <index|name>: FH2 Showcase Event selector
  std::string livery_preset;         // --livery <motorsport|horizon|gulf|file>: bake 1000-layer vinyl livery onto player car
  std::string hub_name;              // --hub <Nice|Sisteron|Montellino|Castelletto|SanGiovanni|SaintMartin>: FH2 hub spawn
  std::string braking_line_mode;     // --braking-line <off|braking|full>: 3D dynamic speed-colored driving line
  std::string assists_preset = "normal";  // --assists <easy|normal|sim>: ABS/TCS/STM/Autobrake preset
  bool pit_demo = false;             // --pit-demo: engage pit-lane entry/service/exit cycle
  bool rewind_demo = false;          // --rewind-demo: drive forward then engage smooth multi-car Rewind scrub
  bool replay_demo = false;          // --replay-demo: play back session via Replay Director TV trackside cams
  bool photo_mode = false;           // --photo-mode: freeze scene & capture HUD-free graded Photo Mode camera
  std::string photo_preset = "editorial";  // --photo-preset <natural|editorial|warm|noir|contrast>
  std::filesystem::path photo_out;   // --photo-out <png>: explicit HUD-free Photo Mode PNG path
  bool autovista = false;            // --autovista: launch FM4 interactive Autovista showroom inspection mode
  std::string autovista_hotspot;     // --autovista-hotspot <name|0..4>: initial Autovista inspection hotspot
  std::string menu_screen;           // --menu [main|events|garage|buy|upgrade|tuning|livery|prerace|postrace]: open interactive game shell
  const shift::IGameModule* active_game = nullptr;
  shift::GameStatePaths resolved_state_paths;

  // Parses settings file + CLI arguments; returns false if the app should exit with `exit_code`.
  bool parse(int argc, char** argv, int& exit_code);
};

// Returns true when `name` names a known FH1/FH2/FM3 showroom world/room
// (uiautoshow, uiworkshop, uipaintshop, uitrack, uiwhite, uilivery, uiupgrades; case-insensitive).
bool is_showroom_world_name(std::string_view name);

void drive_usage();
void print_rhi_backends();
void register_all_carview_games(shift::TitleRegistry& reg);
void print_registered_games();

// Handles `--menu-png` headless UI audit image dumps. Returns exit status (0 ok, 1 error).
int run_headless_menu_dumps(const DriveConfig& cfg, UiFontCache& font_cache);

}  // namespace carview
