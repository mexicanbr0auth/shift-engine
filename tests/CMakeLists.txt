# carview's reference reader and metric are plain C++ with no Vulkan.
add_executable(fh1data_tests fh1data_tests.cpp ../apps/carview/reference.cpp)
target_include_directories(fh1data_tests PRIVATE ../apps/carview)
target_link_libraries(fh1data_tests PRIVATE fh1data shift_cars)
add_test(NAME fh1data_tests COMMAND fh1data_tests)

# The title update's UI files over the disc's (fh1data/ui_overlay.h); the
# corpus run needs SHIFT_GAME_ROOT and SHIFT_STATE_ROOT (exit 77 without).
add_executable(ui_overlay_tests ui_overlay_tests.cpp)
target_link_libraries(ui_overlay_tests PRIVATE fh1data)
add_test(NAME ui_overlay_tests COMMAND ui_overlay_tests)
add_test(NAME ui_overlay_corpus COMMAND ui_overlay_tests --corpus)
set_tests_properties(ui_overlay_corpus PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300 LABELS corpus)

add_executable(drive_tests drive_tests.cpp)
target_link_libraries(drive_tests PRIVATE shift_drive)
add_test(NAME drive_tests COMMAND drive_tests)

add_executable(rewind_tests rewind_tests.cpp)
target_link_libraries(rewind_tests PRIVATE shift_drive)
add_test(NAME rewind_tests COMMAND rewind_tests)

add_executable(driving_line_tests driving_line_tests.cpp)
target_link_libraries(driving_line_tests PRIVATE shift_drive)
add_test(NAME driving_line_tests COMMAND driving_line_tests)

# SPEC-ENGINE-SOUND: the rule checks, the reader and the player; with
# SHIFT_GAME_ROOT also the R34's loops over the player's files.
add_executable(audio_tests audio_tests.cpp)
target_link_libraries(audio_tests PRIVATE shift_audio)
add_test(NAME audio_tests COMMAND audio_tests)

# The cutscene reader and player on synthetic documents; the corpus test
# parses every free-roam cutscene on the disc (skipped, exit 77, without
# SHIFT_GAME_ROOT).
add_executable(cutscene_tests cutscene_tests.cpp)
target_link_libraries(cutscene_tests PRIVATE shift_cutscene)
add_test(NAME cutscene_tests COMMAND cutscene_tests)
add_executable(cutscene_corpus_tests cutscene_corpus_tests.cpp)
target_link_libraries(cutscene_corpus_tests PRIVATE shift_cutscene shift_race shift_audio fh1data)
add_test(NAME cutscene_corpus_tests COMMAND cutscene_corpus_tests)
set_tests_properties(cutscene_corpus_tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 120 LABELS corpus)

# The first-time career's stage order, stepped headless.
add_executable(first_time_career_tests first_time_career_tests.cpp)
target_link_libraries(first_time_career_tests PRIVATE shift_race)
add_test(NAME first_time_career_tests COMMAND first_time_career_tests)

# Audio parity with FH1: the synthetic rule checks, and with --corpus the
# checks over the player's files (SHIFT_GAME_ROOT; exit 77 without).
add_executable(audio_parity_tests audio_parity_tests.cpp)
target_link_libraries(audio_parity_tests PRIVATE shift_audio shift_traffic)
add_test(NAME audio_parity_tests COMMAND audio_parity_tests)
add_test(NAME audio_parity_corpus COMMAND audio_parity_tests --corpus)
set_tests_properties(audio_parity_corpus PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 900 LABELS corpus)

add_executable(data_tests data_tests.cpp)
target_link_libraries(data_tests PRIVATE shift_data)
add_test(NAME data_tests COMMAND data_tests)

# Counts over the player's own files (FORMAT-CARS Tests). Skipped (exit 77)
# unless SHIFT_GAME_ROOT names the disc and, for the DLC counts,
# SHIFT_STATE_ROOT the launcher state root with the installed packages.
add_test(NAME car_corpus_counts COMMAND car-corpus --check)
set_tests_properties(car_corpus_counts PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 1800 LABELS corpus)

# The stand-in world over the player's Colorado (skipped, exit 77, without
# SHIFT_GAME_ROOT). The first run builds a model index in the temp folder.
add_executable(world_tests world_tests.cpp)
target_link_libraries(world_tests PRIVATE shift_world)
add_test(NAME world_tests COMMAND world_tests)
set_tests_properties(world_tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 600 LABELS corpus)

# Colorado's collision census (COLLISION.md Tests) over the player's files
# (skipped, exit 77, without SHIFT_GAME_ROOT).
add_executable(collision_tests collision_tests.cpp)
target_link_libraries(collision_tests PRIVATE shift_world)
add_test(NAME collision_tests COMMAND collision_tests)
set_tests_properties(collision_tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 900 LABELS corpus)

# SPEC-CAR-PHYSICS on the R34's rows: unit checks and scenarios A, B and the
# turn circle on the analytic ground (skipped, exit 77, without
# SHIFT_GAME_ROOT).
add_executable(physics_tests physics_tests.cpp)
target_link_libraries(physics_tests PRIVATE shift_drive)
add_test(NAME physics_tests COMMAND physics_tests)
set_tests_properties(physics_tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300 LABELS corpus)

# SPEC-CAMERAS: the five driving cameras of two cars parked, from the
# player's files (skipped, exit 77, without SHIFT_GAME_ROOT).
add_executable(camera_tests camera_tests.cpp)
target_link_libraries(camera_tests PRIVATE shift_drive)
add_test(NAME camera_tests COMMAND camera_tests)
set_tests_properties(camera_tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300 LABELS corpus)

add_executable(rumble_tests rumble_tests.cpp)
target_link_libraries(rumble_tests PRIVATE shift_drive)
add_test(NAME rumble_tests COMMAND rumble_tests)

add_executable(controls_tests controls_tests.cpp)
target_link_libraries(controls_tests PRIVATE shift_drive)
add_test(NAME controls_tests COMMAND controls_tests)

add_executable(wheel_dualsense_tests wheel_dualsense_tests.cpp ../apps/carview/ui.cpp ../apps/carview/ui4_chrome.cpp)
target_include_directories(wheel_dualsense_tests PRIVATE ../apps/carview)
target_link_libraries(wheel_dualsense_tests PRIVATE shift_drive fh1data)
add_test(NAME wheel_dualsense_tests COMMAND wheel_dualsense_tests)

add_executable(camera_telemetry_tests camera_telemetry_tests.cpp ../apps/carview/camera_editor.cpp
               ../apps/carview/engine_overlay_ui.cpp
               ../apps/carview/ui.cpp ../apps/carview/ui4_chrome.cpp)
target_include_directories(camera_telemetry_tests PRIVATE ../apps/carview)
target_link_libraries(camera_telemetry_tests PRIVATE shift_drive fh1data shift_ui)
add_test(NAME camera_telemetry_tests COMMAND camera_telemetry_tests)

add_executable(trainer_pacing_tests trainer_pacing_tests.cpp
               ../apps/carview/trainer_overlay.cpp
               ../apps/carview/camera_editor.cpp
               ../apps/carview/autoshow.cpp
               ../apps/carview/upgrade_shop.cpp
               ../apps/carview/hub_scene.cpp)
target_include_directories(trainer_pacing_tests PRIVATE ../apps/carview)
target_link_libraries(trainer_pacing_tests PRIVATE carview_render carview_hud shift_cutscene shift_race shift_freeroam shift_garage shift_drive
                      shift_cars shift_stb shift_sqlite3)
add_test(NAME trainer_pacing_tests COMMAND trainer_pacing_tests)

# SPEC-TRAFFIC: the road map, the settings and the time-of-day factor over
# the player's files (skipped, exit 77, without SHIFT_GAME_ROOT).
add_executable(traffic_tests traffic_tests.cpp)
target_link_libraries(traffic_tests PRIVATE shift_traffic)
add_test(NAME traffic_tests COMMAND traffic_tests)
set_tests_properties(traffic_tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300 LABELS corpus)

# carview's windowed start-up: SDL with video, gamepad and audio under the
# dummy drivers (a build without SDL audio failed only at a player's start).
add_executable(sdl_init_tests sdl_init_tests.cpp)
target_link_libraries(sdl_init_tests PRIVATE SDL3::SDL3-static)
add_test(NAME sdl_init_tests COMMAND sdl_init_tests)

add_executable(handbrake_tests handbrake_tests.cpp)
target_link_libraries(handbrake_tests PRIVATE shift_drive)
add_test(NAME handbrake_tests COMMAND handbrake_tests)
set_tests_properties(handbrake_tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 120 LABELS corpus)

add_executable(freeroam_tests freeroam_tests.cpp)
target_link_libraries(freeroam_tests PRIVATE shift_freeroam)
add_test(NAME freeroam_tests COMMAND freeroam_tests)

# Free-roam (co-op) sponsor challenges (PROG-11) on synthetic XML; the corpus
# run reads FreeRoamChallenges.xml/.str from the disc (exit 77 without
# SHIFT_GAME_ROOT, a failure when it is set and the data does not load).
add_executable(freeroam_challenges_tests freeroam_challenges_tests.cpp)
target_link_libraries(freeroam_challenges_tests PRIVATE shift_freeroam shift_drive fh1data)
add_test(NAME freeroam_challenges_tests COMMAND freeroam_challenges_tests)
add_test(NAME freeroam_challenges_corpus COMMAND freeroam_challenges_tests --corpus)
set_tests_properties(freeroam_challenges_corpus PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 120 LABELS corpus)

add_executable(club_tests club_tests.cpp)
target_link_libraries(club_tests PRIVATE shift_freeroam fh1data shift_drive)
add_test(NAME club_tests COMMAND club_tests)

add_executable(radio_tests radio_tests.cpp)
target_link_libraries(radio_tests PRIVATE shift_audio)
add_test(NAME radio_tests COMMAND radio_tests)

add_executable(runtime_radio_tests runtime_radio_tests.cpp)
target_link_libraries(runtime_radio_tests PRIVATE shift_audio)
if(MSVC)
  target_compile_options(runtime_radio_tests PRIVATE /W4)
else()
  target_compile_options(runtime_radio_tests PRIVATE -Wall -Wextra)
endif()
add_test(NAME runtime_radio_tests COMMAND runtime_radio_tests)

add_executable(race_tests race_tests.cpp)
target_link_libraries(race_tests PRIVATE shift_race)
add_test(NAME race_tests COMMAND race_tests)

add_executable(reset_rules_corpus_tests reset_rules_corpus_tests.cpp)
target_link_libraries(reset_rules_corpus_tests PRIVATE shift_race)
add_test(NAME reset_rules_corpus_tests COMMAND reset_rules_corpus_tests)
set_tests_properties(reset_rules_corpus_tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 120 LABELS corpus)

add_executable(rally_tests rally_tests.cpp)
target_link_libraries(rally_tests PRIVATE shift_race shift_garage shift_audio shift_data shift_drive)
add_test(NAME rally_tests COMMAND rally_tests)

# Every string-table lookup the sources make by name resolves in the
# player's tables; the corpus run needs SHIFT_GAME_ROOT and SHIFT_STATE_ROOT
# (exit 77 without).
add_executable(string_refs_tests string_refs_tests.cpp)
target_compile_definitions(string_refs_tests PRIVATE SHIFT_SOURCE_DIR="${PROJECT_SOURCE_DIR}")
target_link_libraries(string_refs_tests PRIVATE shift_race shift_cars fh1data)
add_test(NAME string_refs_tests COMMAND string_refs_tests)
add_test(NAME string_refs_corpus COMMAND string_refs_tests --corpus)
set_tests_properties(string_refs_corpus PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300 LABELS corpus)

# The Pinyon Shift reference save's counts (FORMAT-PROFILE Tests) over the
# plaintext exports in out/profile (skipped, exit 77, without them).
add_test(NAME profile_import_counts COMMAND profile-import --check ${CMAKE_SOURCE_DIR}/out/profile)
set_tests_properties(profile_import_counts PROPERTIES SKIP_RETURN_CODE 77 LABELS corpus)

add_executable(garage_tests garage_tests.cpp)
target_link_libraries(garage_tests PRIVATE shift_garage)
add_test(NAME garage_tests COMMAND garage_tests)

# The pause menu's settings page (plain C++).
add_executable(settings_tests settings_tests.cpp ../apps/carview/settings_page.cpp ../apps/carview/render_modern.cpp ../apps/carview/rt_logic.cpp)
target_include_directories(settings_tests PRIVATE ../apps/carview)
target_link_libraries(settings_tests PRIVATE shift_drive shift_race)
add_test(NAME settings_tests COMMAND settings_tests)

add_executable(ui_tests ui_tests.cpp ../apps/carview/ui.cpp ../apps/carview/ui4_chrome.cpp
               ../games/fh1/gameplay/events_page.cpp ../apps/carview/hud.cpp)
target_include_directories(ui_tests PRIVATE ../apps/carview "${PROJECT_SOURCE_DIR}")
target_link_libraries(ui_tests PRIVATE carview_hud shift_stb fh1data shift_race shift_garage shift_freeroam)
add_test(NAME ui_tests COMMAND ui_tests)

add_executable(race_flow_tests race_flow_tests.cpp)
target_include_directories(race_flow_tests PRIVATE ../apps/carview)
target_link_libraries(race_flow_tests PRIVATE carview_hud)
add_test(NAME race_flow_tests COMMAND race_flow_tests)
# Slice 11: render scale / HUD / HDR / upscaler fallbacks / .cube reader / frame stats (no Vulkan).
add_executable(render_modern_tests render_modern_tests.cpp ../apps/carview/render_modern.cpp ../apps/carview/rt_logic.cpp
               ../apps/carview/perf_overlay.cpp ../apps/carview/engine_overlay_ui.cpp ../apps/carview/frame_inspector.cpp
               ../apps/carview/upscaler.cpp ../apps/carview/ui.cpp
               ../apps/carview/platform_support.cpp)
target_include_directories(render_modern_tests PRIVATE ../apps/carview)
target_link_libraries(render_modern_tests PRIVATE shift_stb fh1data shift_ui SDL3::SDL3-static)
add_test(NAME render_modern_tests COMMAND render_modern_tests)
add_executable(benchmark_tests benchmark_tests.cpp ../apps/carview/benchmark.cpp
               ../apps/carview/perf_overlay.cpp ../apps/carview/engine_overlay_ui.cpp ../apps/carview/ui.cpp)
target_include_directories(benchmark_tests PRIVATE ../apps/carview)
target_link_libraries(benchmark_tests PRIVATE shift_stb fh1data shift_ui)
add_test(NAME benchmark_tests COMMAND benchmark_tests)

add_executable(playtest_recorder_tests playtest_recorder_tests.cpp ../apps/carview/playtest_recorder.cpp)
target_include_directories(playtest_recorder_tests PRIVATE ../apps/carview)
target_link_libraries(playtest_recorder_tests PRIVATE shift_stb)
add_test(NAME playtest_recorder_tests COMMAND playtest_recorder_tests)
# Slice 11: the GPU-driven world's arena allocator, resident set, draw table and culling rule (no Vulkan).
add_executable(world_gpu_tests world_gpu_tests.cpp ../apps/carview/world_gpu_logic.cpp)
target_include_directories(world_gpu_tests PRIVATE ../apps/carview)
add_test(NAME world_gpu_tests COMMAND world_gpu_tests)

# Hardware Ray Tracing & Path Tracing capability negotiation, tier clamping, BVH masks, BLAS LRU & settings (no Vulkan).
add_executable(rt_logic_tests rt_logic_tests.cpp ../apps/carview/rt_logic.cpp ../apps/carview/render_modern.cpp
               ../apps/carview/settings_page.cpp)
target_include_directories(rt_logic_tests PRIVATE ../apps/carview)
target_link_libraries(rt_logic_tests PRIVATE shift_drive shift_race)
add_test(NAME rt_logic_tests COMMAND rt_logic_tests)

add_executable(career_tests career_tests.cpp)
target_link_libraries(career_tests PRIVATE shift_race shift_freeroam shift_drive shift_data)
add_test(NAME career_tests COMMAND career_tests)
# PostRaceOptions mileage rules over the player's files (exit 77 without SHIFT_GAME_ROOT).
add_test(NAME post_race_options_corpus COMMAND career_tests --corpus)
set_tests_properties(post_race_options_corpus PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 120 LABELS corpus)

add_executable(carview_drive_tests carview_drive_tests.cpp)
target_include_directories(carview_drive_tests PRIVATE ../apps/carview)
target_link_libraries(carview_drive_tests PRIVATE shift_world shift_drive shift_audio)
add_test(NAME carview_drive_tests COMMAND carview_drive_tests)

add_executable(world_texture_lru_tests world_texture_lru_tests.cpp)
target_include_directories(world_texture_lru_tests PRIVATE ../apps/carview)
add_test(NAME world_texture_lru_tests COMMAND world_texture_lru_tests)

add_executable(tod_tests tod_tests.cpp)
target_link_libraries(tod_tests PRIVATE shift_world)
add_test(NAME tod_tests COMMAND tod_tests)

add_executable(vfx_tests vfx_tests.cpp)
target_link_libraries(vfx_tests PRIVATE shift_world)
add_test(NAME vfx_tests COMMAND vfx_tests)

add_executable(smashables_tests smashables_tests.cpp)
target_link_libraries(smashables_tests PRIVATE shift_world)
add_test(NAME smashables_tests COMMAND smashables_tests)

add_executable(world_polish_tests world_polish_tests.cpp ../apps/carview/settings_page.cpp
               ../apps/carview/render_modern.cpp ../apps/carview/rt_logic.cpp)
target_include_directories(world_polish_tests PRIVATE ../apps/carview)
target_link_libraries(world_polish_tests PRIVATE shift_world shift_drive shift_race)
add_test(NAME world_polish_tests COMMAND world_polish_tests)

add_executable(lamps_tests lamps_tests.cpp)
target_link_libraries(lamps_tests PRIVATE shift_drive fh1data)
add_test(NAME lamps_tests COMMAND lamps_tests)

add_executable(gps_tests gps_tests.cpp ../apps/carview/settings_page.cpp
               ../apps/carview/render_modern.cpp ../apps/carview/rt_logic.cpp)
target_include_directories(gps_tests PRIVATE ../apps/carview)
target_link_libraries(gps_tests PRIVATE shift_traffic shift_audio shift_drive shift_race)
add_test(NAME gps_tests COMMAND gps_tests)

add_executable(road_discovery_tests road_discovery_tests.cpp ../apps/carview/map_view.cpp ../apps/carview/map_anim.cpp
               ../apps/carview/settings_page.cpp ../apps/carview/render_modern.cpp ../apps/carview/rt_logic.cpp)
target_include_directories(road_discovery_tests PRIVATE ../apps/carview)
target_link_libraries(road_discovery_tests PRIVATE shift_freeroam shift_traffic shift_profile shift_drive fh1data shift_audio shift_race)
add_test(NAME road_discovery_tests COMMAND road_discovery_tests)

add_executable(outpost_tests outpost_tests.cpp)
target_link_libraries(outpost_tests PRIVATE shift_freeroam shift_drive fh1data shift_audio)
add_test(NAME outpost_tests COMMAND outpost_tests)

add_executable(pi_tuning_tests pi_tuning_tests.cpp)
target_include_directories(pi_tuning_tests PRIVATE ../libs/race/include)
target_link_libraries(pi_tuning_tests PRIVATE shift_garage shift_drive shift_cars shift_sqlite3)
add_test(NAME pi_tuning_tests COMMAND pi_tuning_tests)

add_executable(visual_upgrades_tests visual_upgrades_tests.cpp)
target_link_libraries(visual_upgrades_tests PRIVATE shift_cars)
add_test(NAME visual_upgrades_tests COMMAND visual_upgrades_tests)

add_executable(cars_visual_parity_tests ../libs/cars/tests/cars_visual_parity_tests.cpp)
target_link_libraries(cars_visual_parity_tests PRIVATE shift_cars)
add_test(NAME cars_visual_parity_tests COMMAND cars_visual_parity_tests)

add_executable(hub_shop_tests hub_shop_tests.cpp
  ../apps/carview/autoshow.cpp
  ../apps/carview/upgrade_shop.cpp
  ../apps/carview/hub_scene.cpp)
target_include_directories(hub_shop_tests PRIVATE ../apps/carview)
target_link_libraries(hub_shop_tests PRIVATE carview_render carview_hud shift_cutscene shift_freeroam shift_garage shift_race shift_drive shift_cars shift_sqlite3)
add_test(NAME hub_shop_tests COMMAND hub_shop_tests)

add_executable(livery_damage_tests livery_damage_tests.cpp
  ../apps/carview/autoshow.cpp
  ../apps/carview/upgrade_shop.cpp
  ../apps/carview/hub_scene.cpp
  ../apps/carview/livery_editor.cpp
  ../apps/carview/settings_page.cpp)
target_include_directories(livery_damage_tests PRIVATE ../apps/carview)
target_link_libraries(livery_damage_tests PRIVATE carview_render carview_hud shift_cutscene shift_freeroam shift_garage shift_race shift_drive shift_cars shift_sqlite3 shift_stb)
add_test(NAME livery_damage_tests COMMAND livery_damage_tests)

add_executable(acoustics_vo_radio_tests acoustics_vo_radio_tests.cpp)
target_link_libraries(acoustics_vo_radio_tests PRIVATE shift_audio fh1data)
add_test(NAME acoustics_vo_radio_tests COMMAND acoustics_vo_radio_tests)

# Slice 13A: the modding platform (a sample native mod for the plugin test).
add_library(shift_test_mod_plugin MODULE mod_plugin_sample.c)
target_include_directories(shift_test_mod_plugin PRIVATE ../libs/cars/include)
add_executable(mods_tests mods_tests.cpp)
target_link_libraries(mods_tests PRIVATE shift_cars shift_sqlite3 fh1data)
if(TARGET shift_stb)
  target_link_libraries(mods_tests PRIVATE shift_stb)
endif()
add_dependencies(mods_tests shift_test_mod_plugin)
target_compile_definitions(mods_tests PRIVATE SHIFT_TEST_PLUGIN="$<TARGET_FILE:shift_test_mod_plugin>")
add_test(NAME mods_tests COMMAND mods_tests)
set_tests_properties(mods_tests PROPERTIES TIMEOUT 300)

add_executable(save_ecosystem_tests save_ecosystem_tests.cpp)
target_link_libraries(save_ecosystem_tests PRIVATE shift_profile shift_drive shift_garage fh1data shift_sqlite3)
add_test(NAME save_ecosystem_tests COMMAND save_ecosystem_tests)

# Importing an original profile resumes where it was (PROG-13/14/15):
# synthetic always; the two reference saves with SHIFT_GAME_ROOT and
# SHIFT_STATE_ROOT (exports from SHIFT_PROFILE_EXPORTS, else
# <SHIFT_STATE_ROOT>/../profile; skipped, exit 77, without them).
add_executable(save_import_tests save_import_tests.cpp)
target_link_libraries(save_import_tests PRIVATE shift_profile shift_race shift_freeroam shift_drive shift_garage
                      shift_sqlite3)
add_test(NAME save_import_tests COMMAND save_import_tests)
add_executable(save_import_corpus_tests save_import_corpus_tests.cpp)
target_link_libraries(save_import_corpus_tests PRIVATE shift_profile shift_race shift_freeroam shift_drive
                      shift_garage)
add_test(NAME save_import_corpus_tests COMMAND save_import_corpus_tests)
set_tests_properties(save_import_corpus_tests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 600 LABELS corpus)

if(SHIFT_BUILD_CARVIEW)
  add_executable(mods_saves_ui_tests mods_saves_ui_tests.cpp
    ../apps/carview/mods_page.cpp
    ../apps/carview/save_sync_ui.cpp
    ../apps/carview/ui_widgets.cpp
    ../games/fh1/gameplay/events_page.cpp
    ../apps/carview/settings_page.cpp)
  target_include_directories(mods_saves_ui_tests PRIVATE ../apps/carview "${PROJECT_SOURCE_DIR}")
  target_link_libraries(mods_saves_ui_tests PRIVATE carview_render carview_hud shift_cars shift_profile shift_freeroam shift_race
                        shift_garage shift_drive shift_stb fh1data shift_sqlite3)
  add_test(NAME mods_saves_ui_tests COMMAND mods_saves_ui_tests)
endif()

if(SHIFT_BUILD_CARVIEW)
  add_executable(fmv_story_tests fmv_story_tests.cpp
    ../apps/carview/fmv_player.cpp
    ../games/fh1/gameplay/story_intro.cpp
    ../apps/carview/settings.cpp
    ../apps/carview/settings_page.cpp)
  target_include_directories(fmv_story_tests PRIVATE ../apps/carview "${PROJECT_SOURCE_DIR}")
  target_link_libraries(fmv_story_tests PRIVATE carview_render shift_audio shift_drive shift_race)
  add_test(NAME fmv_story_tests COMMAND fmv_story_tests)

  # The radio DJ's gameplay triggers (audio/radio_dj.h); the corpus run checks
  # every name against the player's RadioSystem.xml (skipped, exit 77,
  # without SHIFT_GAME_ROOT).
  add_executable(radio_dj_tests radio_dj_tests.cpp
    ../apps/carview/fmv_player.cpp
    ../games/fh1/gameplay/story_intro.cpp
    ../apps/carview/settings.cpp
    ../apps/carview/settings_page.cpp)
  target_include_directories(radio_dj_tests PRIVATE ../apps/carview "${PROJECT_SOURCE_DIR}")
  target_link_libraries(radio_dj_tests PRIVATE carview_render shift_audio shift_drive shift_race shift_freeroam)
  add_test(NAME radio_dj_tests COMMAND radio_dj_tests)
  add_test(NAME radio_dj_corpus COMMAND radio_dj_tests --corpus)
  set_tests_properties(radio_dj_corpus PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300 LABELS corpus)

  add_executable(campaign_flow_tests campaign_flow_tests.cpp
    ../games/fh1/gameplay/campaign_director.cpp
    ../apps/carview/cutscene_runtime.cpp
    ../games/fh1/gameplay/first_time_career_ui.cpp
    ../games/fh1/gameplay/campaign_ui.cpp
    ../apps/carview/audio_host.cpp
    ../apps/carview/fmv_player.cpp)
  target_include_directories(campaign_flow_tests PRIVATE ../apps/carview "${PROJECT_SOURCE_DIR}")
  target_link_libraries(campaign_flow_tests PRIVATE carview_render carview_hud shift_race shift_cutscene shift_audio shift_drive
                        shift_cars)
  add_test(NAME campaign_flow_tests COMMAND campaign_flow_tests)

  add_executable(ui4_cjk_l10n_tests ui4_cjk_l10n_tests.cpp
    ../apps/carview/ui_widgets.cpp
    ../games/fh1/gameplay/events_page.cpp
    ../apps/carview/settings_page.cpp
    ../apps/carview/fmv_player.cpp
    ../games/fh1/gameplay/story_intro.cpp)
  target_include_directories(ui4_cjk_l10n_tests PRIVATE ../apps/carview "${PROJECT_SOURCE_DIR}")
  target_link_libraries(ui4_cjk_l10n_tests PRIVATE carview_render carview_hud shift_freeroam shift_race shift_garage shift_drive
                        shift_cars shift_audio shift_stb)
  add_test(NAME ui4_cjk_l10n_tests COMMAND ui4_cjk_l10n_tests)

  add_executable(ui4_parity_tests ui4_parity_tests.cpp
    ../apps/carview/ui_widgets.cpp
    ../apps/carview/map_view.cpp
    ../games/fh1/gameplay/events_page.cpp
    ../apps/carview/autoshow.cpp
    ../apps/carview/upgrade_shop.cpp
    ../apps/carview/hub_scene.cpp
    ../apps/carview/livery_editor.cpp
    ../apps/carview/photo_mode.cpp
    ../apps/carview/replay_view.cpp
    ../apps/carview/achievements.cpp
    ../apps/carview/mods_page.cpp
    ../apps/carview/save_sync_ui.cpp
    ../games/fh1/gameplay/club_view.cpp
    ../apps/carview/camera_editor.cpp
    ../apps/carview/trainer_overlay.cpp
    ../apps/carview/settings_page.cpp)
  target_include_directories(ui4_parity_tests PRIVATE ../apps/carview "${PROJECT_SOURCE_DIR}")
  target_link_libraries(ui4_parity_tests PRIVATE carview_render carview_hud shift_cutscene shift_freeroam shift_traffic shift_race shift_garage
                        shift_drive shift_cars shift_audio shift_profile shift_stb shift_sqlite3)
  add_test(NAME ui4_parity_tests COMMAND ui4_parity_tests)

  # Scene-driven screens (docs/UI_SCENE_SCREENS.md) against the game files.
  add_executable(scene_screen_tests scene_screen_tests.cpp
    ../apps/carview/ui_widgets.cpp
    ../games/fh1/gameplay/events_page.cpp
    ../apps/carview/settings_page.cpp
    ../apps/carview/fmv_player.cpp
    ../games/fh1/gameplay/story_intro.cpp)
  target_include_directories(scene_screen_tests PRIVATE ../apps/carview "${PROJECT_SOURCE_DIR}")
  target_link_libraries(scene_screen_tests PRIVATE carview_render carview_hud shift_freeroam shift_race shift_garage
                        shift_drive shift_cars shift_audio shift_stb)
  add_test(NAME scene_screen_tests COMMAND scene_screen_tests)
  set_tests_properties(scene_screen_tests PROPERTIES LABELS corpus SKIP_RETURN_CODE 77)

  # The title update's 1000 Club and Horizon Rally screens and rules.
  foreach(t club_rally_tests club_rally_corpus_tests)
    add_executable(${t} ${t}.cpp
      ../apps/carview/ui_widgets.cpp
      ../games/fh1/gameplay/events_page.cpp
      ../games/fh1/gameplay/club_menu.cpp
      ../games/fh1/gameplay/club_screens.cpp
      ../apps/carview/settings_page.cpp
      ../apps/carview/fmv_player.cpp
      ../games/fh1/gameplay/story_intro.cpp)
    target_include_directories(${t} PRIVATE ../apps/carview "${PROJECT_SOURCE_DIR}")
    target_link_libraries(${t} PRIVATE carview_render carview_hud shift_freeroam shift_race shift_garage
                          shift_drive shift_cars shift_audio shift_stb)
    add_test(NAME ${t} COMMAND ${t})
  endforeach()
  set_tests_properties(club_rally_corpus_tests PROPERTIES LABELS corpus SKIP_RETURN_CODE 77)
endif()

add_executable(photo_mode_tests photo_mode_tests.cpp ../apps/carview/photo_mode.cpp ../apps/carview/multi_game_photo_mode.cpp
               ../apps/carview/ui.cpp ../apps/carview/ui4_chrome.cpp ../apps/carview/settings_page.cpp
               ../apps/carview/render_modern.cpp ../apps/carview/rt_logic.cpp)
target_include_directories(photo_mode_tests PRIVATE ../apps/carview)
target_link_libraries(photo_mode_tests PRIVATE carview_hud shift_drive shift_stb fh1data shift_volk shift_rhi shift_race)
add_test(NAME photo_mode_tests COMMAND photo_mode_tests)

add_executable(replay_tests replay_tests.cpp ../apps/carview/replay_view.cpp ../apps/carview/ui.cpp
               ../apps/carview/ui4_chrome.cpp)
target_include_directories(replay_tests PRIVATE ../apps/carview)
target_link_libraries(replay_tests PRIVATE carview_hud shift_drive fh1data)
add_test(NAME replay_tests COMMAND replay_tests)

add_executable(achievements_tests achievements_tests.cpp ../apps/carview/achievements.cpp ../apps/carview/ui.cpp
               ../apps/carview/ui4_chrome.cpp)
target_include_directories(achievements_tests PRIVATE ../apps/carview)
target_link_libraries(achievements_tests PRIVATE carview_hud fh1data shift_drive shift_freeroam shift_stb shift_race shift_garage)
add_test(NAME achievements_tests COMMAND achievements_tests)
# The title's 70-entry achievement table from the content packages' spa.bin
# under SHIFT_STATE_ROOT (or SHIFT_SPA_ROOT); exit 77 with neither set.
add_test(NAME achievements_corpus COMMAND achievements_tests --corpus)
set_tests_properties(achievements_corpus PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 120 LABELS corpus)

if(SHIFT_BUILD_CARVIEW)
  add_executable(showroom_vram_tests showroom_vram_tests.cpp)
  target_link_libraries(showroom_vram_tests PRIVATE carview_render)
  add_test(NAME showroom_vram_tests COMMAND showroom_vram_tests)
  set_tests_properties(showroom_vram_tests PROPERTIES SKIP_RETURN_CODE 77)

  add_executable(platform_touch_tests platform_touch_tests.cpp)
  target_link_libraries(platform_touch_tests PRIVATE carview_render)
  add_test(NAME platform_touch_tests COMMAND platform_touch_tests)

  add_executable(playability_fixes_tests playability_fixes_tests.cpp)
  target_link_libraries(playability_fixes_tests PRIVATE carview_render shift_drive shift_world)
  add_test(NAME playability_fixes_tests COMMAND playability_fixes_tests)

  add_executable(carview_modern_runtime_tests carview_modern_runtime_tests.cpp)
  target_link_libraries(carview_modern_runtime_tests PRIVATE carview_render shift_rhi shift_world shift_drive fh1data)
  if(MSVC)
    target_compile_options(carview_modern_runtime_tests PRIVATE /W4)
  else()
    target_compile_options(carview_modern_runtime_tests PRIVATE -Wall -Wextra)
  endif()
  add_test(NAME carview_modern_runtime_tests COMMAND carview_modern_runtime_tests)
  set_tests_properties(carview_modern_runtime_tests PROPERTIES SKIP_RETURN_CODE 77)

  add_executable(rhi_shader_compat_tests rhi_shader_compat_tests.cpp)
  target_link_libraries(rhi_shader_compat_tests PRIVATE carview_render)
  target_compile_definitions(rhi_shader_compat_tests PRIVATE SHIFT_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
  add_test(NAME rhi_shader_compat_tests COMMAND rhi_shader_compat_tests)

  add_executable(platform_hardening_tests platform_hardening_tests.cpp ../apps/carview/display_hdr_win.cpp)
  target_include_directories(platform_hardening_tests PRIVATE ../apps/carview)
  target_link_libraries(platform_hardening_tests PRIVATE carview_render fh1data shift_rhi)
  if(MSVC)
    target_compile_options(platform_hardening_tests PRIVATE /W4)
  else()
    target_compile_options(platform_hardening_tests PRIVATE -Wall -Wextra)
  endif()
  target_compile_definitions(platform_hardening_tests PRIVATE SHIFT_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
  add_test(NAME platform_hardening_tests COMMAND platform_hardening_tests)
endif()

if(SHIFT_BUILD_LAUNCHER)
  add_executable(launcher_tests launcher_tests.cpp)
  target_link_libraries(launcher_tests PRIVATE shift_launcher_core)
  add_test(NAME launcher_tests COMMAND launcher_tests)
endif()

add_executable(rhi_tests rhi_tests.cpp)
target_link_libraries(rhi_tests PRIVATE shift_rhi)
if(MSVC)
  target_compile_options(rhi_tests PRIVATE /W4)
else()
  target_compile_options(rhi_tests PRIVATE -Wall -Wextra)
endif()
add_test(NAME rhi_tests COMMAND rhi_tests)

add_executable(rhi_parity_tests rhi_parity_tests.cpp)
target_link_libraries(rhi_parity_tests PRIVATE shift_rhi)
if(MSVC)
  target_compile_options(rhi_parity_tests PRIVATE /W4)
else()
  target_compile_options(rhi_parity_tests PRIVATE -Wall -Wextra)
endif()
add_test(NAME rhi_parity_tests COMMAND rhi_parity_tests)

add_executable(rhi_render_graph_tests rhi_render_graph_tests.cpp)
target_link_libraries(rhi_render_graph_tests PRIVATE shift_rhi fh1data)
if(MSVC)
  target_compile_options(rhi_render_graph_tests PRIVATE /W4)
else()
  target_compile_options(rhi_render_graph_tests PRIVATE -Wall -Wextra)
endif()
add_test(NAME rhi_render_graph_tests COMMAND rhi_render_graph_tests)

add_executable(rhi_vis_buffer_tests rhi_vis_buffer_tests.cpp)
target_link_libraries(rhi_vis_buffer_tests PRIVATE shift_rhi)
if(MSVC)
  target_compile_options(rhi_vis_buffer_tests PRIVATE /W4)
else()
  target_compile_options(rhi_vis_buffer_tests PRIVATE -Wall -Wextra)
endif()
add_test(NAME rhi_vis_buffer_tests COMMAND rhi_vis_buffer_tests)

add_executable(rhi_xenos_detile_tests rhi_xenos_detile_tests.cpp)
target_link_libraries(rhi_xenos_detile_tests PRIVATE shift_rhi fh1data)
if(MSVC)
  target_compile_options(rhi_xenos_detile_tests PRIVATE /W4)
else()
  target_compile_options(rhi_xenos_detile_tests PRIVATE -Wall -Wextra)
endif()
add_test(NAME rhi_xenos_detile_tests COMMAND rhi_xenos_detile_tests)
set_tests_properties(rhi_xenos_detile_tests PROPERTIES SKIP_RETURN_CODE 77)

add_executable(rhi_modern_pipeline_tests rhi_modern_pipeline_tests.cpp)
target_link_libraries(rhi_modern_pipeline_tests PRIVATE shift_rhi)
if(MSVC)
  target_compile_options(rhi_modern_pipeline_tests PRIVATE /W4)
else()
  target_compile_options(rhi_modern_pipeline_tests PRIVATE -Wall -Wextra)
endif()
add_test(NAME rhi_modern_pipeline_tests COMMAND rhi_modern_pipeline_tests)
set_tests_properties(rhi_modern_pipeline_tests PROPERTIES SKIP_RETURN_CODE 77)

add_executable(native_cache_streaming_tests native_cache_streaming_tests.cpp)
target_link_libraries(native_cache_streaming_tests PRIVATE shift_world shift_drive fh1data)
if(MSVC)
  target_compile_options(native_cache_streaming_tests PRIVATE /W4)
else()
  target_compile_options(native_cache_streaming_tests PRIVATE -Wall -Wextra)
endif()
add_test(NAME native_cache_streaming_tests COMMAND native_cache_streaming_tests)

add_executable(android_standalone_tests android_standalone_tests.cpp)
target_link_libraries(android_standalone_tests PRIVATE shift_setup)
add_test(NAME android_standalone_tests COMMAND android_standalone_tests)

if(WIN32)
  add_executable(rhi_dx12_tests rhi_dx12_tests.cpp)
  target_link_libraries(rhi_dx12_tests PRIVATE shift_rhi)
  if(MSVC)
    target_compile_options(rhi_dx12_tests PRIVATE /W4)
  else()
    target_compile_options(rhi_dx12_tests PRIVATE -Wall -Wextra)
  endif()
  add_test(NAME rhi_dx12_tests COMMAND rhi_dx12_tests)
endif()

# Progression rules from the game's data (PROG-02/07/08/10/12): synthetic
# checks, and the disc's tables with --corpus (exit 77 without
# SHIFT_GAME_ROOT, a failure when it is set and the data does not load).
add_executable(progression_tests progression_tests.cpp)
target_link_libraries(progression_tests PRIVATE shift_race shift_freeroam shift_garage shift_cars)
add_test(NAME progression_tests COMMAND progression_tests)
add_test(NAME progression_corpus COMMAND progression_tests --corpus)
set_tests_properties(progression_corpus PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300 LABELS corpus)

add_executable(asm_kernels_tests asm_kernels_tests.cpp)
target_link_libraries(asm_kernels_tests PRIVATE fh1data shift_audio shift_drive shift_cars shift_world)
if(MSVC)
  target_compile_options(asm_kernels_tests PRIVATE /W4)
else()
  target_compile_options(asm_kernels_tests PRIVATE -Wall -Wextra)
endif()
add_test(NAME asm_kernels_tests COMMAND asm_kernels_tests)

# Multi-game Phase 1 (MG-1) architecture tests: synthetic CI + optional multi-disc --corpus.
add_executable(multi_game_arch_tests multi_game_arch_tests.cpp)
target_link_libraries(multi_game_arch_tests PRIVATE shift_core shift_vfs shift_catalog shift_setup shift_data fh1data shift_audio shift_race shift_drive shift_world shift_profile shift_cars shift_game_fh1 shift_game_fh2 shift_game_fm3 shift_game_demo_arcade shift_sqlite3)
if(MSVC)
  target_compile_options(multi_game_arch_tests PRIVATE /W4)
else()
  target_compile_options(multi_game_arch_tests PRIVATE -Wall -Wextra)
endif()
add_test(NAME multi_game_arch_tests COMMAND multi_game_arch_tests)
add_test(NAME multi_game_arch_corpus COMMAND multi_game_arch_tests --corpus)
set_tests_properties(multi_game_arch_corpus PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300 LABELS corpus)

# Pillar 2 (MG-2): headless shift_ui / AnarkUiRuntime tests + multi-title --corpus.
add_executable(ui_runtime_tests ui_runtime_tests.cpp)
target_link_libraries(ui_runtime_tests PRIVATE shift_ui shift_vfs shift_forzatech360)
if(MSVC)
  target_compile_options(ui_runtime_tests PRIVATE /W4)
else()
  target_compile_options(ui_runtime_tests PRIVATE -Wall -Wextra)
endif()
add_test(NAME ui_runtime_tests COMMAND ui_runtime_tests)
add_test(NAME ui_runtime_corpus COMMAND ui_runtime_tests --corpus)
set_tests_properties(ui_runtime_corpus PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300 LABELS corpus)

# Pillar 2A: synthetic real-time multi-title audio mixer tests (lock-free RT DSP + music + VO ducking).
add_executable(multi_game_audio_tests multi_game_audio_tests.cpp)
target_link_libraries(multi_game_audio_tests PRIVATE shift_audio)
if(MSVC)
  target_compile_options(multi_game_audio_tests PRIVATE /W4)
else()
  target_compile_options(multi_game_audio_tests PRIVATE -Wall -Wextra)
endif()
add_test(NAME multi_game_audio_tests COMMAND multi_game_audio_tests)

# Pillar 2B + 4A: synthetic multi-game controls, 6-camera rig, 3D cockpit DigitalGauge, active aero,
# multi-car rewind, replay director/TV cameras, driving assists, 3D racing line & pit-stop helpers.
if(SHIFT_BUILD_CARVIEW)
  add_executable(multi_game_camera_controls_tests multi_game_camera_controls_tests.cpp
    ../apps/carview/multi_game_controls.cpp
    ../apps/carview/multi_game_cameras.cpp
    ../apps/carview/multi_game_replay_rewind.cpp)
  target_include_directories(multi_game_camera_controls_tests PRIVATE ../apps/carview)
  target_link_libraries(multi_game_camera_controls_tests PRIVATE shift_drive shift_race SDL3::SDL3)
  if(MSVC)
    target_compile_options(multi_game_camera_controls_tests PRIVATE /W4)
  else()
    target_compile_options(multi_game_camera_controls_tests PRIVATE -Wall -Wextra)
  endif()
  add_test(NAME multi_game_camera_controls_tests COMMAND multi_game_camera_controls_tests)
endif()

add_executable(fh2_gameplay_tests fh2_gameplay_tests.cpp)
target_link_libraries(fh2_gameplay_tests PRIVATE shift_game_fh2)
if(MSVC)
  target_compile_options(fh2_gameplay_tests PRIVATE /W4)
else()
  target_compile_options(fh2_gameplay_tests PRIVATE -Wall -Wextra)
endif()
add_test(NAME fh2_gameplay_tests COMMAND fh2_gameplay_tests)
add_test(NAME fh2_gameplay_corpus COMMAND fh2_gameplay_tests --corpus)
set_tests_properties(fh2_gameplay_corpus PROPERTIES SKIP_RETURN_CODE 77 LABELS corpus)

add_executable(fm3_gameplay_tests fm3_gameplay_tests.cpp)
target_link_libraries(fm3_gameplay_tests PRIVATE shift_game_fm3)
if(MSVC)
  target_compile_options(fm3_gameplay_tests PRIVATE /W4)
else()
  target_compile_options(fm3_gameplay_tests PRIVATE -Wall -Wextra)
endif()
add_test(NAME fm3_gameplay_tests COMMAND fm3_gameplay_tests)
add_test(NAME fm3_gameplay_corpus COMMAND fm3_gameplay_tests --corpus)
set_tests_properties(fm3_gameplay_corpus PROPERTIES SKIP_RETURN_CODE 77 LABELS corpus)

if(SHIFT_BUILD_CARVIEW)
  add_executable(multi_game_ui4_tests multi_game_ui4_tests.cpp
    ../apps/carview/ui4_gpu_bridge.cpp
    ../apps/carview/multi_game_controls.cpp)
  target_include_directories(multi_game_ui4_tests PRIVATE ../apps/carview)
  target_link_libraries(multi_game_ui4_tests PRIVATE carview_render shift_ui shift_vfs shift_forzatech360)
  if(MSVC)
    target_compile_options(multi_game_ui4_tests PRIVATE /W4)
  else()
    target_compile_options(multi_game_ui4_tests PRIVATE -Wall -Wextra)
  endif()
  add_test(NAME multi_game_ui4_tests COMMAND multi_game_ui4_tests)
  add_test(NAME multi_game_ui4_corpus COMMAND multi_game_ui4_tests --corpus)
  set_tests_properties(multi_game_ui4_corpus PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300 LABELS corpus)

  add_executable(multi_game_shell_tests multi_game_shell_tests.cpp
    ../apps/carview/multi_game_shell.cpp
    ../apps/carview/ui.cpp)
  target_include_directories(multi_game_shell_tests PRIVATE ../apps/carview)
  target_link_libraries(multi_game_shell_tests PRIVATE shift_drive shift_race shift_cars fh1data)
  if(MSVC)
    target_compile_options(multi_game_shell_tests PRIVATE /W4)
  else()
    target_compile_options(multi_game_shell_tests PRIVATE -Wall -Wextra)
  endif()
  add_test(NAME multi_game_shell_tests COMMAND multi_game_shell_tests)
endif()

add_executable(fm4_gameplay_tests fm4_gameplay_tests.cpp)
target_link_libraries(fm4_gameplay_tests PRIVATE shift::game_fm4)
if(MSVC)
  target_compile_options(fm4_gameplay_tests PRIVATE /W4)
else()
  target_compile_options(fm4_gameplay_tests PRIVATE -Wall -Wextra)
endif()
add_test(NAME fm4_gameplay_tests COMMAND fm4_gameplay_tests)
add_test(NAME fm4_gameplay_corpus COMMAND fm4_gameplay_tests --corpus)
set_tests_properties(fm4_gameplay_corpus PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300 LABELS corpus)

add_executable(multi_game_localization_tests multi_game_localization_tests.cpp)
target_link_libraries(multi_game_localization_tests PRIVATE shift_catalog shift_vfs fh1data)
if(MSVC)
  target_compile_options(multi_game_localization_tests PRIVATE /W4)
else()
  target_compile_options(multi_game_localization_tests PRIVATE -Wall -Wextra)
endif()
add_test(NAME multi_game_localization_tests COMMAND multi_game_localization_tests)
add_test(NAME multi_game_localization_corpus COMMAND multi_game_localization_tests --corpus)
set_tests_properties(multi_game_localization_corpus PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300 LABELS corpus)

if(NOT EMSCRIPTEN AND TARGET shift_volk)
  add_executable(android_vulkan_compat_tests android_vulkan_compat_tests.cpp
                 ../apps/carview/android_vulkan_compat.cpp)
  target_include_directories(android_vulkan_compat_tests PRIVATE ../apps/carview)
  target_link_libraries(android_vulkan_compat_tests PRIVATE shift_volk)
  add_test(NAME android_vulkan_compat_tests COMMAND android_vulkan_compat_tests)
endif()

if(ANDROID AND TARGET shift_volk)
  add_executable(mali_vulkan_probe mali_vulkan_probe.cpp)
  target_include_directories(mali_vulkan_probe PRIVATE ../apps/carview)
  target_link_libraries(mali_vulkan_probe PRIVATE shift_volk)
  add_test(NAME mali_vulkan_probe COMMAND mali_vulkan_probe)
  set_tests_properties(mali_vulkan_probe PROPERTIES SKIP_RETURN_CODE 77)
endif()

add_executable(texture_codec_tests texture_codec_tests.cpp)
target_include_directories(texture_codec_tests PRIVATE ../apps/carview)
add_test(NAME texture_codec_tests COMMAND texture_codec_tests)

# Direct private-network multiplayer vehicle-state packet validation.
add_executable(netplay_tests netplay_tests.cpp)
target_link_libraries(netplay_tests PRIVATE shift_drive)
add_test(NAME netplay_tests COMMAND netplay_tests)
