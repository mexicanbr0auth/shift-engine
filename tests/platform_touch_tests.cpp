#include <SDL3/SDL.h>

#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>

#include "platform_support.h"
#include "showroom.h"
#include "touch_controls.h"

namespace {

void test_touch_layout_aspects() {
  // Verify safe normalized bounds across phone (20:9), handheld/Odin (16:9), and tablet (4:3).
  const std::pair<float, float> sizes[] = {
      {2400.0f, 1080.0f}, {1920.0f, 1080.0f}, {1600.0f, 720.0f}, {1280.0f, 720.0f}, {2048.0f, 1536.0f}};
  for (auto [w, h] : sizes) {
    const auto lay = carview::TouchControls::compute_layout(w, h);
    assert(lay.steer_left.x0 > 0.0f && lay.steer_left.x1 < lay.steer_right.x0);
    assert(lay.steer_right.x1 < 0.45f);
    assert(lay.brake.x1 < lay.throttle.x0 && lay.throttle.x1 < 1.0f);
    assert(lay.handbrake.y1 < lay.brake.y0);
    assert(lay.shift_up.x1 < lay.brake.x0);
    assert(lay.btn_mode.x0 > 0.1f && lay.btn_pause.x1 < 0.9f);

    // Phase 1 parity: minimap and tachometer safe rects must NEVER overlap any touch control.
    carview::TouchRect mm, tach;
    carview::TouchControls::hud_safe_rects(w, h, mm, tach);
    assert(mm.x0 >= 0.0f && mm.y0 >= 0.0f && mm.x1 <= 1.0f && mm.y1 <= 1.0f);
    assert(tach.x0 >= 0.0f && tach.y0 >= 0.0f && tach.x1 <= 1.0f && tach.y1 <= 1.0f);
    assert(!carview::TouchControls::rects_overlap(mm, tach));
    const carview::TouchRect pads[] = {
        lay.steer_left, lay.steer_right,    lay.throttle,      lay.brake,      lay.handbrake, lay.shift_up,
        lay.shift_down, lay.btn_mode,       lay.btn_rewind,    lay.btn_camera, lay.btn_radio, lay.btn_map,
        lay.btn_pause,  lay.btn_top_camera, lay.btn_top_reset, lay.btn_reset,  lay.btn_photo};
    for (const auto& p : pads) {
      assert(!carview::TouchControls::rects_overlap(mm, p));
      assert(!carview::TouchControls::rects_overlap(tach, p));
    }

    // Android SETUP pill sits in the top-center safe bar and must NEVER overlap
    // top-right HUD (position/timer/playerbar), top-left HUD, minimap, tachometer, or touch pads.
    const carview::TouchRect setup_pill = carview::TouchControls::android_setup_pill_rect(w, h);
    const carview::TouchRect tr_hud = carview::TouchControls::top_right_hud_rect(w, h);
    const carview::TouchRect tl_hud = carview::TouchControls::top_left_hud_rect(w, h);
    assert(setup_pill.x0 > 0.30f && setup_pill.x1 < 0.70f);
    assert(setup_pill.y0 >= 0.0f && setup_pill.y1 < 0.10f);
    assert(std::fabs(setup_pill.cx() - 0.5f) < 1e-4f);
    assert(!carview::TouchControls::rects_overlap(setup_pill, tr_hud));
    assert(!carview::TouchControls::rects_overlap(setup_pill, tl_hud));
    assert(!carview::TouchControls::rects_overlap(setup_pill, mm));
    assert(!carview::TouchControls::rects_overlap(setup_pill, tach));
    for (const auto& p : pads) {
      assert(!carview::TouchControls::rects_overlap(setup_pill, p));
    }
  }
  carview::TouchHudPreset preset = carview::TouchHudPreset::kClassic;
  assert(carview::parse_touch_hud_preset("neon", preset) && preset == carview::TouchHudPreset::kNeon);
  assert(carview::parse_touch_hud_preset("performance", preset) && preset == carview::TouchHudPreset::kPerformance);
  assert(!carview::parse_touch_hud_preset("unknown", preset));
  uint32_t hud_color = 0;
  assert(carview::parse_touch_hud_color("#A840FF", hud_color) && hud_color == 0xFFA840FFu);
  assert(!carview::parse_touch_hud_color("#XYZ", hud_color));
  std::printf("  [ok] touch layout scaling, neon HUD preset and safe areas across landscape and tablet sizes\n");
}

void test_touch_multitouch_buttons_and_pedals() {
  carview::TouchControls tc;
  const float w = 1280.0f, h = 720.0f;
  const auto lay = carview::TouchControls::compute_layout(w, h);

  // Initially hidden in Auto mode before first touch.
  assert(!tc.visible(0.0));

  // Finger 1 presses Left steer; Finger 2 presses Throttle (upper part of pad -> near 1.0).
  assert(tc.on_finger_down(1, lay.steer_left.cx(), lay.steer_left.cy(), w, h, 1.0));
  assert(tc.on_finger_down(2, lay.throttle.cx(), lay.throttle.y0 + 0.02f, w, h, 1.0));
  assert(tc.visible(1.0));

  auto out = tc.output();
  assert(out.active);
  assert(out.steer < -0.9);
  assert(out.throttle > 0.9);
  assert(out.brake == 0.0);

  // Slide finger 1 right into right-steer pad without lifting!
  assert(tc.on_finger_motion(1, lay.steer_right.cx(), lay.steer_right.cy(), w, h, 1.1));
  out = tc.output();
  assert(out.steer > 0.9);

  // Finger 3 hits Handbrake + Finger 4 hits Shift Up + Quick actions (Rewind / Camera / Pause / Map / Radio).
  assert(tc.on_finger_down(3, lay.handbrake.cx(), lay.handbrake.cy(), w, h, 1.2));
  assert(tc.on_finger_down(4, lay.shift_up.cx(), lay.shift_up.cy(), w, h, 1.2));
  assert(tc.on_finger_down(5, lay.btn_rewind.cx(), lay.btn_rewind.cy(), w, h, 1.2));
  assert(tc.on_finger_down(6, lay.btn_camera.cx(), lay.btn_camera.cy(), w, h, 1.2));
  assert(tc.on_finger_down(7, lay.btn_map.cx(), lay.btn_map.cy(), w, h, 1.2));
  assert(tc.on_finger_down(8, lay.btn_pause.cx(), lay.btn_pause.cy(), w, h, 1.2));
  assert(tc.on_finger_down(9, lay.btn_radio.cx(), lay.btn_radio.cy(), w, h, 1.2));

  assert(tc.output().handbrake);
  const auto act = tc.consume_actions();
  assert(act.shift_up && act.rewind && act.camera && act.map && act.pause && act.radio_next);
  // Consumed actions are cleared on second read.
  const auto act2 = tc.consume_actions();
  assert(!act2.shift_up && !act2.rewind && !act2.pause);

  // Lift fingers -> neutral output.
  for (int id = 1; id <= 9; ++id) tc.on_finger_up(id, 2.0);
  out = tc.output();
  assert(out.steer == 0.0 && out.throttle == 0.0 && !out.handbrake);

  // Auto-hide after 20 s idle, and auto-hide immediately on gamepad input.
  assert(tc.visible(15.0));
  assert(!tc.visible(23.0));
  assert(tc.on_finger_down(10, lay.throttle.cx(), lay.throttle.cy(), w, h, 25.0));
  assert(tc.visible(25.0));
  tc.notify_gamepad_input(25.5);
  assert(!tc.visible(25.6));

  std::printf("  [ok] multi-touch buttons, pedals, actions & gamepad/timeout auto-hide\n");
}

void test_touch_thumbstick_tilt_and_overlay() {
  carview::TouchControls tc;
  const float w = 1280.0f, h = 720.0f;

  // Virtual floating thumbstick
  tc.set_steer_mode(carview::TouchSteerMode::kThumbstick);
  assert(tc.on_finger_down(1, 0.18f, 0.72f, w, h, 1.0));
  assert(tc.on_finger_motion(1, 0.23f, 0.72f, w, h, 1.05));
  assert(tc.output().steer > 0.45 && tc.output().steer < 0.65);
  assert(tc.on_finger_up(1, 1.1));
  assert(std::fabs(tc.output().steer) < 1e-6);

  // Tilt steering mode
  tc.set_steer_mode(carview::TouchSteerMode::kTilt);
  tc.set_tilt_roll(0.02f);  // inside deadzone
  assert(std::fabs(tc.output().steer) < 1e-6);
  tc.set_tilt_roll(-0.35f);
  assert(tc.output().steer < -0.5);

  // Overlay draws shapes into ui::List
  carview::ui::List list;
  tc.set_visibility(carview::TouchVisibility::kAlwaysOn);
  tc.build_overlay(list, w, h, 2.0, true);
  assert(!list.empty());

  std::printf("  [ok] virtual thumbstick, tilt steering & HUD overlay render\n");
}

void test_android_presets_and_turnip() {
  carview::GraphicsPresetSpec ps;
  assert(carview::resolve_graphics_preset("smooth-60", ps));
  assert(ps.msaa == 2 && ps.shadows == "low" && ps.bloom && ps.target_fps == 60);

  assert(carview::resolve_graphics_preset("quality-30", ps));
  assert(ps.msaa == 4 && ps.shadows == "low" && ps.target_fps == 30);

  assert(carview::resolve_graphics_preset("mali-balanced", ps));
  assert(ps.msaa == 1 && ps.shadows == "low" && ps.bloom && ps.target_fps == 60 && !ps.low_preset);

  assert(carview::resolve_graphics_preset("low-power", ps));
  assert(ps.msaa == 1 && !ps.bloom && ps.target_fps == 30);

  // Turnip driver auto-discovery under drivers/
  const auto root = std::filesystem::temp_directory_path() / "shift_turnip_test";
  std::error_code ec;
  std::filesystem::remove_all(root, ec);
  std::filesystem::create_directories(root / "turnip-gen8-v37");
  {
    std::ofstream f(root / "turnip-gen8-v37" / "libvulkan_freedreno.so");
    f << "so";
  }
  const auto auto_adreno = carview::resolve_android_gpu_driver("auto", root, "Adreno 740");
  assert(auto_adreno.using_custom_driver);
  assert(auto_adreno.driver_so.filename() == "libvulkan_freedreno.so");

  const auto sys_only = carview::resolve_android_gpu_driver("system", root, "Adreno 740");
  assert(!sys_only.using_custom_driver);

  const auto mali_auto = carview::resolve_android_gpu_driver("auto", root, "Mali-G710");
  assert(!mali_auto.using_custom_driver);

  // Vulkan 1.1 capability check
  const auto cap =
      carview::evaluate_vulkan_capabilities("Adreno 740 (Turnip)", (1u << 22) | (1u << 12), true, true, false);
  assert(cap.has_vulkan_1_1 && !cap.has_vulkan_1_3 && cap.eligible);
  assert(cap.report_line.find("VULKAN_CAPABILITY_REPORT") != std::string::npos);

  std::filesystem::remove_all(root, ec);
  std::printf("  [ok] Android presets (smooth-60/quality-30/low-power), Turnip hook & Vulkan 1.1 cap check\n");
}

void test_macos_shortcuts_and_portable() {
  using carview::PlatformShortcut;
  // On macOS, Cmd shortcuts match cleanly
  assert(carview::match_macos_shortcut(SDLK_COMMA, SDL_KMOD_LGUI, true) == PlatformShortcut::kSettings);
  assert(carview::match_macos_shortcut(SDLK_F, SDL_KMOD_LGUI | SDL_KMOD_LCTRL, true) ==
         PlatformShortcut::kToggleFullscreen);
  assert(carview::match_macos_shortcut(SDLK_P, SDL_KMOD_LGUI | SDL_KMOD_LSHIFT, true) == PlatformShortcut::kPhotoMode);
  assert(carview::match_macos_shortcut(SDLK_B, SDL_KMOD_LGUI | SDL_KMOD_LSHIFT, true) ==
         PlatformShortcut::kBugBookmark);
  assert(carview::match_macos_shortcut(SDLK_B, SDL_KMOD_LGUI, true) == PlatformShortcut::kNone);
  assert(carview::match_macos_shortcut(SDLK_B, SDL_KMOD_LGUI | SDL_KMOD_LSHIFT, false) == PlatformShortcut::kNone);
  assert(carview::match_macos_shortcut(SDLK_T, SDL_KMOD_RGUI, true) == PlatformShortcut::kTrainerOrTime);
  assert(carview::match_macos_shortcut(SDLK_Q, SDL_KMOD_LGUI, true) == PlatformShortcut::kQuit);
  // On non-macOS, Cmd/Win shortcuts do not fire
  assert(carview::match_macos_shortcut(SDLK_Q, SDL_KMOD_LGUI, false) == PlatformShortcut::kNone);

  // Portable mode resolution (standard + macOS .app bundle parent)
  const auto root = std::filesystem::temp_directory_path() / "shift_carview_portable_test";
  std::error_code ec;
  std::filesystem::remove_all(root, ec);
  const auto mac_bin = root / "Shift Engine.app" / "Contents" / "MacOS";
  std::filesystem::create_directories(mac_bin);
  assert(carview::resolve_portable_data_root(mac_bin, true).empty());
  {
    std::ofstream f(root / "portable.txt");
    f << "1\n";
  }
  assert(carview::resolve_portable_data_root(mac_bin, true) == root / "data");
  std::filesystem::remove_all(root, ec);

  // The save without --save: inside the portable folder in portable mode,
  // never the pref path (%APPDATA%) then; the pref path otherwise. (Checked
  // in release builds too, where assert is off.)
  auto require = [](bool ok, const char* what) {
    if (ok) return;
    std::printf("FAIL: %s\n", what);
    std::exit(1);
  };
  const std::filesystem::path portable_data = root / "data", pref = root / "appdata" / "shift-engine" / "drive";
  require(carview::resolve_default_save_path(portable_data, pref) == portable_data / "drive" / "save.txt",
          "portable save stays in the portable folder");
  require(carview::resolve_default_save_path({}, pref) == pref / "save.txt", "pref path save without portable.txt");
  require(carview::resolve_default_save_path({}, {}).empty(), "no save folder known");

  std::printf("  [ok] macOS Cmd shortcuts & portable-path resolution\n");
}

void test_android_lifecycle_and_world_polish() {
  // P0-8: Android WILL/DID_ENTER_BACKGROUND, FOREGROUND, LOW_MEMORY lifecycle state machine.
  carview::AppLifecycleState lc;
  assert(!lc.backgrounded);

  auto a1 = lc.handle_event(SDL_EVENT_WILL_ENTER_BACKGROUND, /*audio_was_running=*/true);
  assert(a1.handled && lc.backgrounded && lc.background_count == 1);
  assert(a1.pause_audio && a1.flush_save && a1.wait_gpu_idle && !a1.resume_audio);

  auto a2 = lc.handle_event(SDL_EVENT_DID_ENTER_BACKGROUND, /*audio_was_running=*/false);
  assert(a2.handled && lc.backgrounded && !a2.pause_audio);

  auto a3 = lc.handle_event(SDL_EVENT_LOW_MEMORY, /*audio_was_running=*/false);
  assert(a3.handled && a3.trim_memory && lc.low_memory_count == 1);

  auto a4 = lc.handle_event(SDL_EVENT_WILL_ENTER_FOREGROUND, /*audio_was_running=*/false);
  assert(a4.handled && a4.recreate_swapchain);

  auto a5 = lc.handle_event(SDL_EVENT_DID_ENTER_FOREGROUND, /*audio_was_running=*/false);
  assert(a5.handled && !lc.backgrounded && lc.foreground_count == 1);
  assert(a5.recreate_swapchain && a5.resume_audio && a5.reset_frame_clock);

  // Touch normalized -> live window/pixel coordinates helper.
  const auto pt = carview::touch_norm_to_coords(0.5f, 0.25f, 1920, 1080);
  assert(std::fabs(pt.x - 960.0f) < 0.01f && std::fabs(pt.y - 270.0f) < 0.01f);

  // BUG-13: Compact smashable signs/posts are eligible for draw-level hiding;
  // long merged roadside fence batches (36 m), buildings, roads, terrain, and sky are protected
  // so smashing a sign never hides an adjacent intact fence whose collision remains.
  assert(carview::Showroom::is_smashable_prop_draw(1u, 0u, 3.0f, 2.0f, 1.0f));    // small sign
  assert(!carview::Showroom::is_smashable_prop_draw(1u, 0u, 36.0f, 2.2f, 0.8f));  // 36 m merged fence batch protected!
  assert(!carview::Showroom::is_smashable_prop_draw(1u, 0u, 22.0f, 14.0f, 18.0f));       // tall building protected
  assert(!carview::Showroom::is_smashable_prop_draw(2u, 0u, 5.0f, 2.0f, 5.0f));          // sky protected
  assert(!carview::Showroom::is_smashable_prop_draw(1048576u, 0u, 10.0f, 1.0f, 10.0f));  // road protected
  assert(!carview::Showroom::is_smashable_prop_draw(8u, 0u, 10.0f, 1.0f, 10.0f));        // splat terrain protected
  assert(!carview::Showroom::is_smashable_prop_draw(1u, 1u, 6.0f, 0.1f, 6.0f));          // decal protected

  // P1: Showroom::Instance defaults fade_alpha = 1.0f and stores smooth fade values.
  carview::Showroom::Instance inst{};
  assert(inst.fade_alpha == 1.0f);
  inst.fade_alpha = 0.35f;
  assert(std::fabs(inst.fade_alpha - 0.35f) < 1e-6f);

  std::printf("  [ok] Android lifecycle, touch coords, >12m fence hiding & smooth traffic fade\n");
}

void test_android_touch_parity_fixes() {
  // 1) 20:9 phone HudLayout unprojection (P0-2): 2400x1080 with 16:9 HUD lock
  //    (origin_x=240, virtual_w=1920, scale=1.0) maps window edges accurately.
  {
    carview::TouchHudViewport vp{};
    vp.phys_w = 2400.0f;
    vp.phys_h = 1080.0f;
    vp.origin_x = 240.0f;
    vp.origin_y = 0.0f;
    vp.scale = 1.0f;
    vp.virtual_w = 1920.0f;
    vp.virtual_h = 1080.0f;
    const auto p0 = carview::window_to_ui_point(240.0f, 0.0f, 2400, 1080, vp);
    const auto p1 = carview::window_to_ui_point(2160.0f, 1080.0f, 2400, 1080, vp);
    assert(std::fabs(p0.x - 0.0f) < 0.01f && std::fabs(p0.y - 0.0f) < 0.01f);
    assert(std::fabs(p1.x - 1920.0f) < 0.01f && std::fabs(p1.y - 1080.0f) < 0.01f);

    // Physical-edge overlay build uses full 2400px span (negative virtual X on left pillar).
    carview::TouchControls tc;
    tc.set_visibility(carview::TouchVisibility::kAlwaysOn);
    carview::ui::List list;
    tc.build_overlay(list, vp.virtual_w, vp.virtual_h, 1.0, false, &vp);
    assert(!list.empty());
    bool saw_left_pillar = false;
    for (const auto& it : list.items()) {
      if (it.rect[0] < 0.0f) {
        saw_left_pillar = true;
        break;
      }
    }
    assert(saw_left_pillar);
  }

  // 2) Safe-area insets + compact top band + GPS-pin clearance.
  {
    const auto insets = carview::touch_safe_insets_from_rect(96, 36, 2208, 1000, 2400, 1080);
    assert(insets.left > 0.035f && insets.top > 0.03f && insets.right > 0.035f && insets.bottom > 0.035f);
    const auto lay = carview::TouchControls::compute_layout(2400.0f, 1080.0f, insets, 1.0f);
    assert(lay.steer_left.x0 >= insets.left + 0.01f);
    assert(lay.throttle.x1 <= 1.0f - insets.right - 0.01f);
    // The six compact actions stay in the top band; the score banner can share
    // this band in free-roam, as the reference layout intentionally does.
    assert(lay.btn_mode.y0 >= lay.setup_pill.y1);
    assert(lay.btn_photo.y1 < 0.19f);
    assert(lay.performance.x0 > lay.btn_photo.x1);
    assert(std::fabs(lay.btn_look.w() * (w / h) - lay.btn_look.h()) < 0.02f);
    carview::TouchRect mm, tach;
    carview::TouchControls::hud_safe_rects(2400.0f, 1080.0f, mm, tach, insets, 1.0f);
    assert(lay.steer_left.y0 - mm.y1 >= 0.045f);
  }

  // 3) Blind first-tap in kAuto wakes HUD without blindly firing Pause/Map/Rewind.
  {
    carview::TouchControls tc;
    const auto lay = carview::TouchControls::compute_layout(1280.0f, 720.0f);
    assert(!tc.visible(1.0));
    tc.on_finger_down(1, lay.btn_pause.cx(), lay.btn_pause.cy(), 1280.0f, 720.0f, 1.0);
    assert(tc.visible(1.0));
    auto act = tc.consume_actions();
    assert(!act.pause);
    tc.on_finger_up(1, 1.1);
    // Second tap while visible fires Pause normally.
    assert(tc.on_finger_down(2, lay.btn_pause.cx(), lay.btn_pause.cy(), 1280.0f, 720.0f, 1.2));
    act = tc.consume_actions();
    assert(act.pause);
  }

  // 4) Contextual Activate (X) button, Auto-Accelerate, GAS->BRK slide, shift-paddle hiding, haptics,
  //    and 4:3 tablet on_finger_up aspect preservation.
  {
    carview::TouchControls tc;
    tc.set_visibility(carview::TouchVisibility::kAlwaysOn);
    int haptic_calls = 0;
    tc.set_haptic_callback([&](int s) { haptic_calls += s; });
    tc.set_show_shift_paddles(false);
    const float w = 2048.0f, h = 1536.0f;  // 4:3 tablet
    const auto lay = carview::TouchControls::compute_layout(w, h);
    // Shift paddles hidden in Automatic transmission -> tap does not fire shift_up.
    assert(!tc.on_finger_down(1, lay.shift_up.cx(), lay.shift_up.cy(), w, h, 1.0));
    assert(!tc.consume_actions().shift_up);
    // Activate prompt visible -> tap fires activate + haptic!
    tc.set_activate_prompt("ENTER");
    assert(tc.on_finger_down(2, lay.btn_activate.cx(), lay.btn_activate.cy(), w, h, 1.1));
    assert(tc.consume_actions().activate);
    assert(haptic_calls >= 2);
    tc.on_finger_up(2, 1.2);
    // GAS -> BRK slide without lifting finger.
    assert(tc.on_finger_down(3, lay.throttle.cx(), lay.throttle.cy(), w, h, 1.3));
    assert(tc.output().throttle > 0.25 && tc.output().brake == 0.0);
    assert(tc.on_finger_motion(3, lay.brake.cx(), lay.brake.cy(), w, h, 1.4));
    assert(tc.output().brake > 0.25 && tc.output().throttle == 0.0);
    tc.on_finger_up(3, 1.5);
    // Auto-accelerate holds throttle=1.0 unless braking.
    tc.set_auto_accelerate(true);
    tc.update(1.6);
    assert(tc.output().active && tc.output().throttle > 0.99);
    assert(tc.on_finger_down(4, lay.brake.cx(), lay.brake.cy(), w, h, 1.7));
    assert(tc.output().throttle == 0.0 && tc.output().brake > 0.25);
    tc.on_finger_up(4, 1.8);
    tc.set_auto_accelerate(false);
    // 4:3 tablet: hold inner-right edge of steer_left + throttle, lift throttle -> steer stays -1.0!
    assert(tc.on_finger_down(5, lay.steer_left.x1 - 0.004f, lay.steer_left.cy(), w, h, 2.0));
    assert(tc.on_finger_down(6, lay.throttle.cx(), lay.throttle.cy(), w, h, 2.0));
    assert(tc.output().steer < -0.9 && tc.output().digital_steer);
    tc.on_finger_up(6, 2.1);
    assert(tc.output().steer < -0.9);
    tc.on_finger_up(5, 2.2);
  }

  // 5) Tilt display orientation + kOff / gamepad hijack protection (P0-8).
  {
    const float r_left = carview::compute_tilt_roll_rad(-9.0f, +3.5f, 0.0f, SDL_ORIENTATION_LANDSCAPE, false);
    const float r_flip = carview::compute_tilt_roll_rad(+9.0f, -3.5f, 0.0f, SDL_ORIENTATION_LANDSCAPE_FLIPPED, false);
    assert(r_left > 0.3f && r_flip > 0.3f);
    // Landscape-natural tablet held level (ax=0, ay=+9.81) -> ~0 roll; tilted right (ax=-3.5) -> positive roll.
    const float tab_lvl = carview::compute_tilt_roll_rad(0.0f, 9.81f, 0.0f, SDL_ORIENTATION_LANDSCAPE, true);
    const float tab_rt = carview::compute_tilt_roll_rad(-3.5f, 9.0f, 0.0f, SDL_ORIENTATION_LANDSCAPE, true);
    assert(std::fabs(tab_lvl) < 0.01f && tab_rt > 0.3f);

    carview::TouchControls tc;
    tc.set_steer_mode(carview::TouchSteerMode::kTilt);
    tc.set_visibility(carview::TouchVisibility::kOff);
    tc.set_tilt_roll(0.45f);
    assert(!tc.output().active && std::fabs(tc.output().steer) < 1e-6);

    tc.set_visibility(carview::TouchVisibility::kAuto);
    tc.on_finger_down(1, 0.5f, 0.5f, 1280.0f, 720.0f, 1.0);
    tc.on_finger_up(1, 1.1);
    tc.notify_gamepad_input(1.2);
    tc.set_tilt_roll(0.45f);
    assert(!tc.output().active && std::fabs(tc.output().steer) < 1e-6);
  }

  std::printf("  [ok] Android touch P0-P2 fixes (20:9 HudLayout, safe insets, blind wake, Activate, slide, tilt)\n");
}


void test_ultra_minimal_touch_hud() {
  carview::TouchHudPreset preset = carview::TouchHudPreset::kNeon;
  assert(carview::parse_touch_hud_preset("ultra-minimal", preset) &&
         preset == carview::TouchHudPreset::kMinimal);

  const float w = 1600.0f, h = 720.0f;
  const auto neon = carview::TouchControls::compute_layout(w, h, {}, 1.0f, carview::TouchHudPreset::kNeon);
  const auto ultra = carview::TouchControls::compute_layout(w, h, {}, 1.0f, carview::TouchHudPreset::kMinimal);
  assert(ultra.btn_menu.x1 < ultra.btn_pause.x0);
  assert(ultra.btn_mode.y0 > ultra.btn_menu.y1);       // utilities live in the tray below •••
  assert(ultra.btn_camera.w() == 0.0f);                // no duplicate CAM side button
  assert(ultra.performance.w() < neon.performance.w());  // compact FPS pill
  assert(ultra.steer_left.h() > neon.steer_left.h());    // larger ghost steering targets
  assert(ultra.throttle.h() > neon.throttle.h());

  carview::TouchControls tc;
  tc.set_visibility(carview::TouchVisibility::kAlwaysOn);
  tc.set_hud_preset(carview::TouchHudPreset::kMinimal);
  assert(!tc.utility_menu_open());
  // Tray actions are inert while ••• is closed.
  assert(!tc.on_finger_down(1, ultra.btn_map.cx(), ultra.btn_map.cy(), w, h, 1.0));
  assert(!tc.consume_actions().map);
  tc.on_finger_up(1, 1.1);
  // Open tray, fire MAP, tray closes.
  assert(tc.on_finger_down(2, ultra.btn_menu.cx(), ultra.btn_menu.cy(), w, h, 1.2));
  tc.on_finger_up(2, 1.3);
  assert(tc.utility_menu_open());
  assert(tc.on_finger_down(3, ultra.btn_map.cx(), ultra.btn_map.cy(), w, h, 1.4));
  assert(tc.consume_actions().map);
  assert(!tc.utility_menu_open());
  tc.on_finger_up(3, 1.5);
  // Mode cycling keeps the tray open for BTN/STICK/TILT feedback.
  assert(tc.on_finger_down(4, ultra.btn_menu.cx(), ultra.btn_menu.cy(), w, h, 1.6));
  tc.on_finger_up(4, 1.7);
  assert(tc.on_finger_down(5, ultra.btn_mode.cx(), ultra.btn_mode.cy(), w, h, 1.8));
  assert(tc.steer_mode() == carview::TouchSteerMode::kThumbstick);
  assert(tc.utility_menu_open());
  tc.on_finger_up(5, 1.9);

  carview::ui::List list;
  tc.build_overlay(list, w, h, 2.0, false, nullptr, 60.0);
  assert(!list.empty());
  std::printf("  [ok] Ultra Minimal touch HUD layout, utility tray and compact FPS pill\n");
}

}  // namespace

int main() {
  std::printf("platform_touch_tests:\n");
  test_touch_layout_aspects();
  test_touch_multitouch_buttons_and_pedals();
  test_touch_thumbstick_tilt_and_overlay();
  test_ultra_minimal_touch_hud();
  test_android_touch_parity_fixes();
  test_android_presets_and_turnip();
  test_macos_shortcuts_and_portable();
  test_android_lifecycle_and_world_polish();
  std::printf("platform_touch_tests: all passed.\n");
  return 0;
}
