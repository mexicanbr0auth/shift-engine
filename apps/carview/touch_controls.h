// Multi-touch driving HUD & input controller for Android (and touchscreens).
// Processes SDL_EVENT_FINGER_DOWN/MOTION/UP/CANCELED events in normalized [0..1]
// screen space, scales safely across phones (20:9), handhelds/Odin (16:9), and
// tablets (4:3/16:10) with real safe-area insets, auto-hides when a physical
// gamepad is active or after inactivity, and renders an FH1-styled translucent
// overlay via carview::ui::List aligned 1:1 with the physical viewport.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

#include "ui.h"

union SDL_Event;

namespace carview {

enum class TouchSteerMode : int {
  kButtons = 0,     // Left / Right directional pads on bottom-left
  kThumbstick = 1,  // Floating virtual steering thumbstick on left half
  kTilt = 2,        // Accelerometer / gyro roll steering
};

enum class TouchHudPreset : int { kClassic = 0, kNeon = 1, kMinimal = 2, kPerformance = 3, kCustom = 4 };

enum class TouchVisibility : int {
  kAuto = 0,      // Appears on first touch, hides on gamepad or after 20 s idle
  kAlwaysOn = 1,  // Always visible (e.g. demo/testing or accessibility)
  kOff = 2,       // Never shown or processed
};

struct TouchRect {
  float x0 = 0, y0 = 0, x1 = 0, y1 = 0;  // normalized [0..1]
  bool contains(float x, float y) const { return x >= x0 && x <= x1 && y >= y0 && y <= y1; }
  float cx() const { return 0.5f * (x0 + x1); }
  float cy() const { return 0.5f * (y0 + y1); }
  float w() const { return x1 - x0; }
  float h() const { return y1 - y0; }
};

struct TouchSafeInsets {
  float left = 0.0f;    // normalized [0..0.15]
  float top = 0.0f;     // normalized [0..0.15]
  float right = 0.0f;   // normalized [0..0.15]
  float bottom = 0.0f;  // normalized [0..0.15]
};

// Converts a safe-area pixel/logical rectangle (e.g. from SDL_GetWindowSafeArea
// or Android DisplayCutout) into normalized clamped edge insets.
inline TouchSafeInsets touch_safe_insets_from_rect(int safe_x, int safe_y, int safe_w, int safe_h, int full_w,
                                                   int full_h) {
  TouchSafeInsets out{};
  if (full_w <= 0 || full_h <= 0 || safe_w <= 0 || safe_h <= 0) return out;
  const float fw = float(full_w);
  const float fh = float(full_h);
  out.left = std::clamp(float(safe_x) / fw, 0.0f, 0.15f);
  out.top = std::clamp(float(safe_y) / fh, 0.0f, 0.15f);
  out.right = std::clamp(float(full_w - (safe_x + safe_w)) / fw, 0.0f, 0.15f);
  out.bottom = std::clamp(float(full_h - (safe_y + safe_h)) / fh, 0.0f, 0.15f);
  return out;
}

// Viewport + HudLayout projection parameters matching renderer_ui.cpp so UI
// hit-testing and physical-viewport TouchControls rendering never drift on
// 20:9/21:9 phones, scaled HUDs, or safe zones.
struct TouchHudViewport {
  float phys_w = 1280.0f;
  float phys_h = 720.0f;
  float origin_x = 0.0f;
  float origin_y = 0.0f;
  float scale = 1.0f;
  float virtual_w = 1280.0f;
  float virtual_h = 720.0f;
  // Optional normalized [0..0.15] notch / display-cutout safe-area insets.
  float safe_inset_left = 0.0f;
  float safe_inset_top = 0.0f;
  float safe_inset_right = 0.0f;
  float safe_inset_bottom = 0.0f;
};

struct TouchPixelPoint {
  float x = 0.0f;
  float y = 0.0f;
};

// Maps normalized SDL3 finger coordinates [0..1] to live window/pixel coordinates.
inline TouchPixelPoint touch_norm_to_coords(float nx, float ny, int live_w, int live_h) {
  return {std::clamp(nx, 0.0f, 1.0f) * float(std::max(1, live_w)),
          std::clamp(ny, 0.0f, 1.0f) * float(std::max(1, live_h))};
}

// Unprojects SDL window coordinates (mx, my) into renderer_ui.cpp virtual UI
// coordinates accounting for DPI scaling, 16:9 pillarboxing, hud_scale, and safe_zone.
inline TouchPixelPoint window_to_ui_point(float mx, float my, int win_w, int win_h, const TouchHudViewport& vp) {
  const float dpx = (win_w > 0 && vp.phys_w > 0.0f) ? (vp.phys_w / float(win_w)) : 1.0f;
  const float dpy = (win_h > 0 && vp.phys_h > 0.0f) ? (vp.phys_h / float(win_h)) : 1.0f;
  const float px = mx * dpx;
  const float py = my * dpy;
  const float hs = std::max(1e-4f, vp.scale);
  return {(px - vp.origin_x) / hs, (py - vp.origin_y) / hs};
}

// Computes steering roll angle (radians; positive = steer right) from raw
// SDL_SENSOR_ACCEL (ax, ay, az), accounting for SDL display orientation and
// portrait-natural phones vs landscape-natural tablets/handhelds.
bool parse_touch_hud_preset(std::string_view value, TouchHudPreset& out);
bool parse_touch_hud_color(std::string_view value, uint32_t& rgba_out);

float compute_tilt_roll_rad(float ax, float ay, float az, int sdl_display_orientation,
                            bool landscape_natural_device = false);

struct TouchLayout {
  TouchRect steer_left;
  TouchRect steer_right;
  TouchRect steer_zone;  // floating thumbstick activation region
  TouchRect throttle;
  TouchRect brake;
  TouchRect handbrake;
  TouchRect clutch;  // Manual + Clutch pedal (shown when shifting == 2)
  TouchRect shift_up;
  TouchRect shift_down;
  TouchRect btn_activate;  // contextual Activate / Enter / H2H (X) button
  TouchRect btn_look;      // holdable Look Back button
  TouchRect btn_reset;     // Reset Car to Road button
  TouchRect btn_photo;     // Photo Mode quick button
  TouchRect btn_pause;
  TouchRect btn_map;
  TouchRect btn_camera;
  TouchRect btn_rewind;
  TouchRect btn_radio;
  TouchRect btn_mode;  // cycles Buttons / Thumbstick / Tilt
  TouchRect btn_top_camera;
  TouchRect btn_top_reset;
  TouchRect btn_menu;  // Ultra Minimal utility tray toggle (•••)
  TouchRect setup_pill;   // Android top-center safe-bar SETUP pill
  TouchRect performance;  // compact, optional frame-rate readout
};

struct TouchDriveOutput {
  bool active = false;
  bool steer_active = false;
  bool digital_steer = false;  // true when steering via kButtons (preserves speed-sensitive curve)
  double steer = 0.0;          // -1..+1
  double throttle = 0.0;       // 0..1
  double brake = 0.0;          // 0..1
  double clutch = 0.0;         // 0..1
  bool handbrake = false;
  bool look_back = false;
};

struct TouchActions {
  bool pause = false;
  bool map = false;
  bool camera = false;
  bool rewind = false;
  bool radio_next = false;
  bool shift_up = false;
  bool shift_down = false;
  bool activate = false;
  bool reset = false;
  bool photo = false;
  bool mode_changed = false;
};

class TouchControls {
 public:
  static constexpr double kAutoHideSeconds = 20.0;

  void set_visibility(TouchVisibility v) {
    visibility_ = v;
    if (visibility_ == TouchVisibility::kOff) {
      clear_fingers();
      tilt_steer_ = 0.0f;
      tilt_filtered_rad_ = 0.0f;
    }
  }
  TouchVisibility visibility() const { return visibility_; }

  void set_steer_mode(TouchSteerMode m) { steer_mode_ = m; }
  TouchSteerMode steer_mode() const { return steer_mode_; }
  void cycle_steer_mode();

  void set_hud_preset(TouchHudPreset preset) {
    hud_preset_ = preset;
    if (hud_preset_ != TouchHudPreset::kMinimal) utility_menu_open_ = false;
  }
  TouchHudPreset hud_preset() const { return hud_preset_; }
  bool utility_menu_open() const { return utility_menu_open_; }
  void set_show_fps(bool show) { show_fps_ = show; }
  bool show_fps() const { return show_fps_; }
  void set_hud_colors(uint32_t primary, uint32_t secondary) {
    hud_primary_ = primary;
    hud_secondary_ = secondary;
  }
  void set_hud_primary(uint32_t color) { hud_primary_ = color; }
  void set_hud_secondary(uint32_t color) { hud_secondary_ = color; }
  void set_glow_enabled(bool enabled) { glow_enabled_ = enabled; }
  bool glow_enabled() const { return glow_enabled_; }

  void set_auto_accelerate(bool on) { auto_accelerate_ = on; }
  bool auto_accelerate() const { return auto_accelerate_; }

  void set_scale(float s) { scale_ = std::clamp(s, 0.80f, 1.30f); }
  float scale() const { return scale_; }

  void set_opacity(float o) { opacity_ = std::clamp(o, 0.30f, 1.00f); }
  float opacity() const { return opacity_; }

  void set_tilt_sensitivity(float s) { tilt_sensitivity_ = std::clamp(s, 0.50f, 2.00f); }
  float tilt_sensitivity() const { return tilt_sensitivity_; }

  void set_haptics(bool on) { haptics_enabled_ = on; }
  bool haptics() const { return haptics_enabled_; }
  void set_haptic_callback(std::function<void(int)> cb) { haptic_cb_ = std::move(cb); }

  void set_safe_insets(TouchSafeInsets insets) {
    safe_insets_.left = std::clamp(insets.left, 0.0f, 0.15f);
    safe_insets_.top = std::clamp(insets.top, 0.0f, 0.15f);
    safe_insets_.right = std::clamp(insets.right, 0.0f, 0.15f);
    safe_insets_.bottom = std::clamp(insets.bottom, 0.0f, 0.15f);
  }
  void set_safe_insets(float left, float top, float right, float bottom) {
    set_safe_insets(TouchSafeInsets{left, top, right, bottom});
  }
  TouchSafeInsets safe_insets() const { return safe_insets_; }

  void set_show_shift_paddles(bool show) { show_shift_paddles_ = show; }
  bool show_shift_paddles() const { return show_shift_paddles_; }

  void set_show_clutch(bool show) { show_clutch_ = show; }
  bool show_clutch() const { return show_clutch_; }

  // Contextual world prompt (e.g. "ENTER", "SIGN UP", "CHALLENGE"); empty hides the X button.
  void set_activate_prompt(std::string label) { activate_prompt_ = std::move(label); }
  const std::string& activate_prompt() const { return activate_prompt_; }

  // Computes aspect-ratio-aware layout (safe-area margins for phones, tablets, Odin).
  static inline TouchLayout compute_layout(float screen_w, float screen_h, TouchSafeInsets insets = {},
                                           float user_scale = 1.0f,
                                           TouchHudPreset preset = TouchHudPreset::kNeon) {
    TouchLayout lay;
    const float aspect = (screen_h > 1.0f) ? (screen_w / screen_h) : (16.0f / 9.0f);
    const float sc = std::clamp(user_scale, 0.80f, 1.30f);
    const float base_mx = aspect >= 2.0f ? 0.045f : (aspect <= 1.5f ? 0.025f : 0.030f);
    const float base_my = aspect <= 1.5f ? 0.036f : 0.040f;
    const float in_l = std::clamp(insets.left, 0.0f, 0.15f);
    const float in_t = std::clamp(insets.top, 0.0f, 0.15f);
    const float in_r = std::clamp(insets.right, 0.0f, 0.15f);
    const float in_b = std::clamp(insets.bottom, 0.0f, 0.15f);
    const float mx_l = std::max(base_mx, in_l + 0.012f);
    const float mx_r = std::max(base_mx, in_r + 0.012f);
    const float my_b = std::max(base_my, in_b + 0.014f);
    const float pad_w = (aspect >= 2.0f ? 0.086f : (aspect <= 1.5f ? 0.110f : 0.095f)) * sc;

    // Compact circular steering buttons at the lower left, as in the mobile HUD reference.
    const float steer_d = (aspect >= 2.0f ? 0.132f : 0.142f) * sc;
    const float steer_y1 = 1.0f - my_b;
    const float steer_y0 = steer_y1 - steer_d;
    const float steer_gap = 0.012f * sc;
    lay.steer_left = {mx_l, steer_y0, mx_l + steer_d / aspect, steer_y1};
    lay.steer_right = {lay.steer_left.x1 + steer_gap, steer_y0, lay.steer_left.x1 + steer_gap + steer_d / aspect,
                       steer_y1};
    lay.steer_zone = {0.0f, std::min(0.62f, steer_y0 - 0.08f), 0.45f, 1.0f};

    const float tx1 = 1.0f - mx_r;
    const float tx0 = tx1 - pad_w * 0.92f;
    const float pedal_y1 = 1.0f - my_b;
    const float gas_h = (aspect >= 2.0f ? 0.245f : 0.28f) * sc;
    lay.throttle = {tx0, pedal_y1 - gas_h, tx1, pedal_y1};

    // Brake and handbrake use round hit targets beside the tall accelerator.
    const float round_d = 0.108f * sc;
    const float bx1 = tx0 - 0.018f;
    const float bx0 = bx1 - round_d / aspect;
    lay.brake = {bx0, pedal_y1 - 0.105f * sc, bx1, pedal_y1};
    lay.handbrake = {bx0, lay.brake.y0 - 0.018f - 0.095f * sc, bx1, lay.brake.y0 - 0.018f};

    const float sh_w = pad_w * 0.56f;
    const float sh_h = 0.082f * sc;
    const float sh_x1 = bx0 - 0.014f;
    const float sh_x0 = sh_x1 - sh_w;
    lay.clutch = {sh_x0, lay.handbrake.y0, sh_x1, lay.handbrake.y1};
    lay.shift_up = {sh_x0, lay.brake.y0 - 0.012f, sh_x1, lay.brake.y0 - 0.012f + sh_h};
    lay.shift_down = {sh_x0, lay.shift_up.y1 + 0.014f, sh_x1, lay.shift_up.y1 + 0.014f + sh_h};

    // Contextual Activate / Enter (X) button centered cleanly in the lower
    // mid-screen safe gap, clear of both steer pads and right-side shift/brake.
    const float act_w = aspect >= 2.0f ? 0.145f : (aspect <= 1.5f ? 0.185f : 0.165f);
    const float act_h = 0.084f;
    const float act_y1 = 1.0f - my_b - 0.012f;
    lay.btn_activate = {0.5f - act_w * 0.5f, act_y1 - act_h, 0.5f + act_w * 0.5f, act_y1};

    // Android SETUP pill stays in its existing top-center safe strip.
    const float pill_w = aspect >= 2.0f ? 0.072f : (aspect <= 1.5f ? 0.110f : 0.088f);
    const float pill_y0 = std::max(0.008f, in_t + 0.004f);
    lay.setup_pill = {0.5f - pill_w * 0.5f, pill_y0, 0.5f + pill_w * 0.5f, pill_y0 + 0.056f};
    lay.performance = {1.0f - in_r - 0.158f, std::max(0.008f, in_t + 0.010f), 1.0f - in_r - 0.012f,
                       std::max(0.008f, in_t + 0.075f)};

    // Three round utility buttons at top-left, matching the supplied HUD concept.
    const float icon_h = 0.092f * sc;
    const float icon_w = icon_h / std::max(1.0f, aspect);
    const float icon_gap = 0.010f * sc;
    const float icon_x0 = mx_l;
    const float icon_y0 = std::max(base_my, in_t + 0.012f);
    lay.btn_pause = {icon_x0, icon_y0, icon_x0 + icon_w, icon_y0 + icon_h};
    lay.btn_top_camera = {icon_x0 + icon_w + icon_gap, icon_y0, icon_x0 + 2.0f * icon_w + icon_gap, icon_y0 + icon_h};
    lay.btn_top_reset = {icon_x0 + 2.0f * (icon_w + icon_gap), icon_y0, icon_x0 + 3.0f * icon_w + 2.0f * icon_gap,
                         icon_y0 + icon_h};

    // Compact single row near the top edge. The previous row was pushed down
    // over the road to avoid the center score HUD, which made this HUD look misplaced.
    const float top_y0 = std::max({base_my, in_t + 0.012f, lay.setup_pill.y1 + 0.012f});
    const float top_y1 = top_y0 + 0.060f;
    const float cw = aspect <= 1.5f ? 0.070f : (aspect >= 2.0f ? 0.060f : 0.066f);
    const float cg = 0.005f;
    const float row_w = 6.0f * cw + 5.0f * cg;
    const float row_x0 = 0.5f - 0.5f * row_w;
    lay.btn_mode = {row_x0 + 0 * (cw + cg), top_y0, row_x0 + 0 * (cw + cg) + cw, top_y1};
    lay.btn_rewind = {row_x0 + 1 * (cw + cg), top_y0, row_x0 + 1 * (cw + cg) + cw, top_y1};
    lay.btn_radio = {row_x0 + 2 * (cw + cg), top_y0, row_x0 + 2 * (cw + cg) + cw, top_y1};
    lay.btn_map = {row_x0 + 3 * (cw + cg), top_y0, row_x0 + 3 * (cw + cg) + cw, top_y1};
    // The center bar is BTN / RW / RAD / MAP / RST / PHO.
    // On the right of the tachometer, pair look-back with camera as in the reference.
    const float side_d = 0.094f * sc;
    const float side_w = side_d / std::max(1.0f, aspect);
    const float side_x1 = std::min(0.80f, 1.0f - mx_r - 0.15f);
    const float side_x0 = side_x1 - side_w;
    const float look_y0 = std::max(0.34f, in_t + 0.30f);
    lay.btn_look = {side_x0, look_y0, side_x1, look_y0 + side_d};
    lay.btn_camera = {side_x0, look_y0 + side_d + 0.018f, side_x1, look_y0 + 2.0f * side_d + 0.018f};
    // Reset and photo occupy the final two slots in the center bar.
    lay.btn_reset = {row_x0 + 4 * (cw + cg), top_y0, row_x0 + 4 * (cw + cg) + cw, top_y1};
    lay.btn_photo = {row_x0 + 5 * (cw + cg), top_y0, row_x0 + 5 * (cw + cg) + cw, top_y1};

    if (preset == TouchHudPreset::kMinimal) {
      // D — Ultra Minimal: only driving pads, pause, the ••• utility toggle and
      // a compact FPS pill stay on screen. Secondary actions move into a
      // 3x3 tray under the toggle and are hit-tested only while it is open.
      const float ultra_steer_d = 0.200f * sc;
      const float ultra_steer_y1 = 1.0f - my_b;
      const float ultra_steer_y0 = ultra_steer_y1 - ultra_steer_d;
      const float ultra_steer_gap = 0.018f * sc;
      lay.steer_left = {mx_l, ultra_steer_y0, mx_l + ultra_steer_d / aspect, ultra_steer_y1};
      lay.steer_right = {lay.steer_left.x1 + ultra_steer_gap, ultra_steer_y0,
                         lay.steer_left.x1 + ultra_steer_gap + ultra_steer_d / aspect, ultra_steer_y1};
      lay.steer_zone = {0.0f, std::min(0.56f, ultra_steer_y0 - 0.06f), 0.45f, 1.0f};

      const float ultra_tx1 = 1.0f - mx_r;
      const float ultra_tx0 = ultra_tx1 - 0.095f * sc;
      const float ultra_pedal_y1 = 1.0f - my_b;
      lay.throttle = {ultra_tx0, ultra_pedal_y1 - 0.340f * sc, ultra_tx1, ultra_pedal_y1};
      const float ultra_brake_d = 0.155f * sc;
      const float ultra_bx1 = ultra_tx0 - 0.018f;
      const float ultra_bx0 = ultra_bx1 - ultra_brake_d / aspect;
      lay.brake = {ultra_bx0, ultra_pedal_y1 - ultra_brake_d, ultra_bx1, ultra_pedal_y1};
      const float ultra_hb_d = 0.115f * sc;
      const float ultra_hb_cx = 0.5f * (ultra_bx0 + ultra_bx1);
      lay.handbrake = {ultra_hb_cx - ultra_hb_d / (2.0f * aspect), lay.brake.y0 - 0.020f - ultra_hb_d,
                       ultra_hb_cx + ultra_hb_d / (2.0f * aspect), lay.brake.y0 - 0.020f};
      lay.clutch = {sh_x0, lay.handbrake.y0, sh_x1, lay.handbrake.y1};
      lay.shift_up = {sh_x0, lay.brake.y0 - 0.012f, sh_x1, lay.brake.y0 - 0.012f + sh_h};
      lay.shift_down = {sh_x0, lay.shift_up.y1 + 0.014f, sh_x1, lay.shift_up.y1 + 0.014f + sh_h};

      lay.btn_menu = {icon_x0, icon_y0, icon_x0 + icon_w, icon_y0 + icon_h};
      lay.btn_pause = {icon_x0 + icon_w + icon_gap, icon_y0, icon_x0 + 2.0f * icon_w + icon_gap,
                       icon_y0 + icon_h};
      const float tray_w = (aspect <= 1.5f ? 0.078f : 0.060f) * sc;
      const float tray_h = 0.064f * sc;
      const float tray_gap = 0.008f * sc;
      const float tray_x0 = mx_l;
      const float tray_y0 = icon_y0 + icon_h + 0.018f;
      auto tray_rect = [&](int col, int row) {
        const float x0 = tray_x0 + float(col) * (tray_w + tray_gap);
        const float y0 = tray_y0 + float(row) * (tray_h + tray_gap);
        return TouchRect{x0, y0, x0 + tray_w, y0 + tray_h};
      };
      lay.btn_mode = tray_rect(0, 0);
      lay.btn_rewind = tray_rect(1, 0);
      lay.btn_radio = tray_rect(2, 0);
      lay.btn_map = tray_rect(0, 1);
      lay.btn_reset = tray_rect(1, 1);
      lay.btn_photo = tray_rect(2, 1);
      lay.btn_top_camera = tray_rect(0, 2);
      lay.btn_top_reset = tray_rect(1, 2);
      lay.btn_look = tray_rect(2, 2);
      lay.btn_camera = {};  // CAM lives once in the tray; no duplicate side button.
      lay.performance = {1.0f - in_r - 0.124f, std::max(0.008f, in_t + 0.010f), 1.0f - in_r - 0.012f,
                         std::max(0.008f, in_t + 0.065f)};
    }
    return lay;
  }

  // Non-overlapping normalized [0..1] safe regions for the driving minimap and
  // tachometer when touch controls are visible (guaranteed clear of all pads).
  static inline bool rects_overlap(const TouchRect& a, const TouchRect& b) {
    return a.x0 < b.x1 && a.x1 > b.x0 && a.y0 < b.y1 && a.y1 > b.y0;
  }

  // Normalized [0..1] bounding box reserved by the top-right HUD (position, timer, player bar).
  static inline TouchRect top_right_hud_rect(float screen_w, float screen_h, TouchSafeInsets insets = {}) {
    const float aspect = (screen_h > 1.0f) ? (screen_w / screen_h) : (16.0f / 9.0f);
    const float right = std::clamp(insets.right, 0.0f, 0.15f);
    const float top = std::clamp(insets.top, 0.0f, 0.15f);
    const float w = aspect <= 1.5f ? 0.30f : 0.26f;
    return {std::max(0.55f, 1.0f - right - w), top, 1.0f - right, std::min(1.0f, top + 0.24f)};
  }

  // Normalized [0..1] bounding box reserved by the top-left HUD (laps, progress, filter bar).
  static inline TouchRect top_left_hud_rect(float screen_w, float screen_h, TouchSafeInsets insets = {}) {
    const float aspect = (screen_h > 1.0f) ? (screen_w / screen_h) : (16.0f / 9.0f);
    const float left = std::clamp(insets.left, 0.0f, 0.15f);
    const float top = std::clamp(insets.top, 0.0f, 0.15f);
    const float w = aspect <= 1.5f ? 0.26f : 0.24f;
    return {left, top, std::min(0.45f, left + w), std::min(1.0f, top + 0.20f)};
  }

  // Normalized [0..1] bounding box reserved by the FH1 Popularity Disc / Skill Chain center HUD.
  static inline TouchRect top_center_hud_rect(TouchSafeInsets insets = {}) {
    const float top = std::clamp(insets.top, 0.0f, 0.15f);
    return {0.43f, 0.04f + top, 0.57f, std::min(1.0f, 0.19f + top)};
  }

  // Normalized [0..1] bounding box of the Android top-center SETUP pill.
  static inline TouchRect android_setup_pill_rect(float screen_w, float screen_h, TouchSafeInsets insets = {}) {
    return compute_layout(screen_w, screen_h, insets).setup_pill;
  }

  static inline void hud_safe_rects(float screen_w, float screen_h, TouchRect& minimap_out, TouchRect& tach_out,
                                    TouchSafeInsets insets = {}, float user_scale = 1.0f,
                                    TouchHudPreset preset = TouchHudPreset::kNeon) {
    const TouchLayout lay = compute_layout(screen_w, screen_h, insets, user_scale, preset);
    const float aspect = (screen_h > 1.0f) ? (screen_w / screen_h) : (16.0f / 9.0f);
    const float mx = lay.steer_left.x0;
    // Leave 0.048 vertical clearance above steer pads so the GPS distance pin
    // ("2.6 MI") below the minimap never overlaps `<` / `>`.
    const float mm_gap = 0.048f;
    const float tach_gap = 0.032f;

    const float mm_y1 = lay.steer_left.y0 - mm_gap;
    const float mm_top_bound = preset == TouchHudPreset::kMinimal ? lay.btn_pause.y1 : lay.btn_mode.y1;
    float mm_h = std::min(0.24f, std::max(0.14f, mm_y1 - (mm_top_bound + 0.04f)));
    float mm_w = mm_h / std::max(0.5f, aspect);
    // Clamp width on narrow portrait screens so minimap & tach stay cleanly separated.
    if (mm_w > 0.42f) {
      mm_h *= (0.42f / mm_w);
      mm_w = 0.42f;
    }

    const float right_top = std::min({lay.handbrake.y0, lay.throttle.y0, lay.shift_up.y0});
    const float tach_y1 = right_top - tach_gap;
    float tach_h = std::min(0.25f, std::max(0.16f, tach_y1 - (lay.btn_pause.y1 + 0.04f)));
    float tach_w = (tach_h / std::max(0.5f, aspect)) * 1.12f;
    if (tach_w > 0.42f) {
      tach_h *= (0.42f / tach_w);
      tach_w = 0.42f;
    }
    const float tx1 = lay.throttle.x1;
    const float max_combined_w = std::max(0.10f, (tx1 - mx) - 0.02f);
    if (mm_w + tach_w > max_combined_w) {
      const float shrink = max_combined_w / std::max(1e-4f, mm_w + tach_w);
      mm_w *= shrink;
      mm_h *= shrink;
      tach_w *= shrink;
      tach_h *= shrink;
    }
    minimap_out = {mx, mm_y1 - mm_h, mx + mm_w, mm_y1};
    tach_out = {tx1 - tach_w, tach_y1 - tach_h, tx1, tach_y1};
  }

  // Processes an SDL finger event; returns true if consumed by touch controls.
  bool handle_sdl_event(const SDL_Event& e, float screen_w, float screen_h, double now_s);

  // Direct normalized [0..1] finger entry points (used by SDL handler & unit tests).
  bool on_finger_down(int64_t finger_id, float nx, float ny, float screen_w, float screen_h, double now_s,
                      uint64_t touch_id = 0);
  bool on_finger_motion(int64_t finger_id, float nx, float ny, float screen_w, float screen_h, double now_s,
                        uint64_t touch_id = 0);
  bool on_finger_up(int64_t finger_id, double now_s, uint64_t touch_id = 0);

  // Releases all active touch fingers cleanly (e.g. when entering pause/menus or background).
  void clear_fingers() {
    fingers_.clear();
    out_ = {};
    utility_menu_open_ = false;
  }

  // Updates accelerometer/gyro roll angle (radians; positive = right turn) for Tilt mode.
  void set_tilt_roll(float roll_rad, float deadzone_rad = 0.06f, float max_rad = 0.55f);

  // Call when physical gamepad connects or sends input (auto-hides touch overlay).
  void notify_gamepad_input(double now_s);
  void set_gamepad_connected(bool connected);

  // Advances inactivity timer and refreshes continuous output.
  void update(double now_s);

  bool visible(double now_s) const;
  TouchDriveOutput output() const;
  TouchActions consume_actions();

  // Renders translucent FH1-styled touch controls into `list`.
  // When `vp` is provided, draws in full physical viewport space inverted
  // through HudLayout so drawn pads match [0..1] touch hitboxes 1:1 on 20:9 phones.
  void build_overlay(ui::List& list, float screen_w, float screen_h, double now_s, bool demo_active = false,
                     const TouchHudViewport* vp = nullptr, double fps = 0.0) const;

 private:
  enum class Role {
    kNone,
    kSteerButtons,
    kThumbstick,
    kThrottle,
    kBrake,
    kHandbrake,
    kClutch,
    kShiftUp,
    kShiftDown,
    kActivate,
    kLookBack,
    kReset,
    kPhoto,
    kPause,
    kMap,
    kCamera,
    kRewind,
    kRadio,
    kMode,
    kMenu,
  };

  struct Finger {
    uint64_t touch_id = 0;
    int64_t id = 0;
    Role role = Role::kNone;
    float anchor_x = 0, anchor_y = 0;
    float x = 0, y = 0;
  };

  void recompute_output(float screen_w, float screen_h, double now_s);
  void trigger_haptic(int strength) const;

  TouchVisibility visibility_ = TouchVisibility::kAuto;
  TouchSteerMode steer_mode_ = TouchSteerMode::kButtons;
#ifdef __ANDROID__
  TouchHudPreset hud_preset_ = TouchHudPreset::kMinimal;  // D — Ultra Minimal is the Android default.
#else
  TouchHudPreset hud_preset_ = TouchHudPreset::kNeon;
#endif
  bool utility_menu_open_ = false;
  bool show_fps_ = true;
  bool glow_enabled_ = true;
  uint32_t hud_primary_ = 0;
  uint32_t hud_secondary_ = 0;
  bool auto_accelerate_ = false;
  float scale_ = 1.0f;
  float opacity_ = 0.85f;
  float tilt_sensitivity_ = 1.0f;
  bool haptics_enabled_ = true;
  bool show_shift_paddles_ = true;
  bool show_clutch_ = false;
  TouchSafeInsets safe_insets_{};
  std::string activate_prompt_;
  std::function<void(int)> haptic_cb_;

  bool gamepad_connected_ = false;
  bool ever_touched_ = false;
  double last_touch_s_ = -1000.0;
  double last_gamepad_s_ = -1000.0;
  double last_update_s_ = 0.0;
  float last_screen_w_ = 1280.0f;
  float last_screen_h_ = 720.0f;
  float tilt_steer_ = 0.0f;
  float tilt_filtered_rad_ = 0.0f;
  bool tilt_filter_init_ = false;
  std::vector<Finger> fingers_;
  TouchDriveOutput out_;
  TouchActions pending_actions_;
};

const char* touch_steer_mode_name(TouchSteerMode m);
bool parse_touch_visibility(const std::string& s, TouchVisibility& out);
bool parse_touch_steer_mode(const std::string& s, TouchSteerMode& out);

// Android / mobile SDL3 app lifecycle state machine (P0-8): cleanly pauses audio
// & GPU submission on WILL/DID_ENTER_BACKGROUND, flushes saves, trims caches on
// LOW_MEMORY, and schedules swapchain recreation + audio resume on foreground.
struct AppLifecycleActions {
  bool pause_audio = false;
  bool resume_audio = false;
  bool flush_save = false;
  bool wait_gpu_idle = false;
  bool recreate_swapchain = false;
  bool reset_frame_clock = false;
  bool trim_memory = false;
  bool handled = false;
};

struct AppLifecycleState {
  bool backgrounded = false;
  bool audio_paused_by_bg = false;
  uint32_t background_count = 0;
  uint32_t foreground_count = 0;
  uint32_t low_memory_count = 0;

  AppLifecycleActions handle_event(uint32_t sdl_event_type, bool audio_was_running);
};

}  // namespace carview
