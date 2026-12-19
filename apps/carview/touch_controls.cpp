#include "touch_controls.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>

#include "ui4_chrome.h"

namespace carview {
namespace {

std::string lower_s(std::string s) {
  for (char& c : s) c = char(std::tolower(static_cast<unsigned char>(c)));
  return s;
}

constexpr uint32_t kHudPurple = ui::rgba(0xA8, 0x40, 0xFF);
constexpr uint32_t kHudCyan = ui::rgba(0x00, 0xD9, 0xFF);
constexpr uint32_t kHudGlass = ui::rgba(0x06, 0x06, 0x11, 108);
constexpr uint32_t kHudWhite = ui::rgba(0xF5, 0xF7, 0xFF);

TouchRect visual_rect(const TouchRect& r, bool pressed) {
  if (!pressed) return r;
  const float cx = r.cx(), cy = r.cy();
  const float scale = 0.96f;
  return {cx + (r.x0 - cx) * scale, cy + (r.y0 - cy) * scale, cx + (r.x1 - cx) * scale, cy + (r.y1 - cy) * scale};
}

void draw_touch_pad(ui::List& l, const TouchRect& r, float ox, float oy, float w, float h, std::string_view label,
                    bool pressed, float fill_frac, uint32_t active_col, float s, float opacity, bool glow,
                    bool ghost = false, float label_scale = 1.0f) {
  const TouchRect vr = visual_rect(r, pressed);
  const float x0 = ox + vr.x0 * w, y0 = oy + vr.y0 * h, x1 = ox + vr.x1 * w, y1 = oy + vr.y1 * h;
  const float op = std::clamp(opacity, 0.30f, 1.0f);
  const float radius = std::min((x1 - x0), (y1 - y0)) * 0.5f;
  const uint32_t accent = active_col;
  // Lightweight glass panel and SDF outlines; no textures or extra render pass.
  if (glow && !ghost)
    l.frame(x0 - s, y0 - s, x1 + s, y1 + s, ui::fade(accent, 0.22 * op), 2.8f * s, radius + s);
  l.rect(x0, y0, x1, y1, ui::fade(ghost ? ui::rgba(5, 12, 18, 72) : kHudGlass, op), radius);
  l.frame(x0, y0, x1, y1,
          ui::fade(accent, (ghost ? (pressed ? 0.78 : 0.38) : (pressed ? 0.96 : 0.72)) * op),
          (pressed ? 2.0f : 1.25f) * s, radius);
  if (fill_frac > 0.01f && (label == "GAS" || label == "AUTO")) {
    const float inset = std::max(3.0f * s, radius * 0.10f);
    const float inner_h = std::max(0.0f, y1 - y0 - inset * 2.0f);
    const float fh = inner_h * std::clamp(fill_frac, 0.0f, 1.0f);
    if (fh > 0.0f)
      l.rect(x0 + inset, y1 - inset - fh, x1 - inset, y1 - inset,
             ui::fade(accent, (ghost ? (pressed ? 0.20 : 0.10) : (pressed ? 0.36 : 0.20)) * op),
             std::min(radius * 0.6f, fh * 0.5f));
  }
  ui::TextStyle ts = ui4::style(ui::Font::kE, 15 * s * label_scale,
                                ui::fade(kHudWhite, (pressed ? 1.0 : 0.92) * op), ui::Align::kCenter);
  ui4::fit_text(label, ts, (x1 - x0) - 10 * s, 9 * s);
  l.text(0.5f * (x0 + x1), 0.5f * (y0 + y1) - 0.5f * ts.size, label, ts);
}

void draw_touch_chip(ui::List& l, const TouchRect& r, float ox, float oy, float w, float h, std::string_view label,
                     bool pressed, uint32_t accent, float s, float opacity, bool glow, bool ghost = false) {
  const TouchRect vr = visual_rect(r, pressed);
  const float x0 = ox + vr.x0 * w, y0 = oy + vr.y0 * h, x1 = ox + vr.x1 * w, y1 = oy + vr.y1 * h;
  const float op = std::clamp(opacity, 0.30f, 1.0f);
  const float radius = std::min((x1 - x0), (y1 - y0)) * 0.42f;
  if (glow && !ghost)
    l.frame(x0 - s, y0 - s, x1 + s, y1 + s, ui::fade(accent, 0.24 * op), 2.6f * s, radius + s);
  l.rect(x0, y0, x1, y1, ui::fade(ghost ? ui::rgba(5, 12, 18, 82) : kHudGlass, op), radius);
  l.frame(x0, y0, x1, y1,
          ui::fade(accent, (ghost ? (pressed ? 0.80 : 0.42) : (pressed ? 0.96 : 0.74)) * op),
          (pressed ? 1.8f : 1.25f) * s, radius);
  ui::TextStyle ts = ui4::style(ui::Font::kE, 11.5f * s, ui::fade(kHudWhite, op), ui::Align::kCenter);
  ui4::fit_text(label, ts, (x1 - x0) - 8 * s, 8 * s);
  l.text(0.5f * (x0 + x1), 0.5f * (y0 + y1) - 0.5f * ts.size, label, ts);
}

}  // namespace

float compute_tilt_roll_rad(float ax, float ay, float az, int sdl_display_orientation, bool landscape_natural_device) {
  if (landscape_natural_device) {
    // Landscape-natural tablets / handhelds: natural +X = right, +Y = up.
    // Tilting clockwise (steer right) yields -ax in normal landscape, +ax when flipped 180 deg.
    const float horiz = (sdl_display_orientation == SDL_ORIENTATION_LANDSCAPE_FLIPPED) ? ax : -ax;
    return std::atan2(horiz, std::hypot(ay, az));
  }
  // Portrait-natural phones: natural +Y = top.
  // In LANDSCAPE (90 deg CCW), +Y points left so steering right yields +ay.
  // In LANDSCAPE_FLIPPED (90 deg CW), +Y points right so steering right yields -ay.
  const float horiz = (sdl_display_orientation == SDL_ORIENTATION_LANDSCAPE_FLIPPED) ? -ay : ay;
  return std::atan2(horiz, std::hypot(ax, az));
}

bool parse_touch_hud_preset(std::string_view value, TouchHudPreset& out) {
  const std::string v = lower_s(std::string(value));
  if (v == "classic")
    out = TouchHudPreset::kClassic;
  else if (v == "neon")
    out = TouchHudPreset::kNeon;
  else if (v == "minimal" || v == "ultra-minimal" || v == "ultra")
    out = TouchHudPreset::kMinimal;
  else if (v == "performance")
    out = TouchHudPreset::kPerformance;
  else if (v == "custom")
    out = TouchHudPreset::kCustom;
  else
    return false;
  return true;
}

bool parse_touch_hud_color(std::string_view value, uint32_t& rgba_out) {
  if (!value.empty() && value.front() == '#') value.remove_prefix(1);
  if (value.size() != 6) return false;
  uint32_t rgb = 0;
  for (const char ch : value) {
    rgb <<= 4;
    if (ch >= '0' && ch <= '9')
      rgb |= uint32_t(ch - '0');
    else if (ch >= 'a' && ch <= 'f')
      rgb |= uint32_t(ch - 'a' + 10);
    else if (ch >= 'A' && ch <= 'F')
      rgb |= uint32_t(ch - 'A' + 10);
    else
      return false;
  }
  rgba_out = 0xFF000000u | rgb;
  return true;
}

const char* touch_steer_mode_name(TouchSteerMode m) {
  switch (m) {
    case TouchSteerMode::kButtons:
      return "BTN";
    case TouchSteerMode::kThumbstick:
      return "STICK";
    case TouchSteerMode::kTilt:
      return "TILT";
    default:
      return "BTN";
  }
}

bool parse_touch_visibility(const std::string& s, TouchVisibility& out) {
  const std::string l = lower_s(s);
  if (l == "auto") {
    out = TouchVisibility::kAuto;
    return true;
  }
  if (l == "on" || l == "always" || l == "1") {
    out = TouchVisibility::kAlwaysOn;
    return true;
  }
  if (l == "off" || l == "0") {
    out = TouchVisibility::kOff;
    return true;
  }
  return false;
}

bool parse_touch_steer_mode(const std::string& s, TouchSteerMode& out) {
  const std::string l = lower_s(s);
  if (l == "buttons" || l == "btn") {
    out = TouchSteerMode::kButtons;
    return true;
  }
  if (l == "stick" || l == "thumbstick" || l == "wheel") {
    out = TouchSteerMode::kThumbstick;
    return true;
  }
  if (l == "tilt" || l == "gyro") {
    out = TouchSteerMode::kTilt;
    return true;
  }
  return false;
}

void TouchControls::cycle_steer_mode() {
  steer_mode_ = TouchSteerMode((int(steer_mode_) + 1) % 3);
  pending_actions_.mode_changed = true;
}

void TouchControls::trigger_haptic(int strength) const {
  if (haptics_enabled_ && haptic_cb_) haptic_cb_(strength);
}

bool TouchControls::handle_sdl_event(const SDL_Event& e, float screen_w, float screen_h, double now_s) {
  if (visibility_ == TouchVisibility::kOff) return false;
  if (e.type == SDL_EVENT_FINGER_DOWN) {
    return on_finger_down(int64_t(e.tfinger.fingerID), e.tfinger.x, e.tfinger.y, screen_w, screen_h, now_s,
                          uint64_t(e.tfinger.touchID));
  }
  if (e.type == SDL_EVENT_FINGER_MOTION) {
    return on_finger_motion(int64_t(e.tfinger.fingerID), e.tfinger.x, e.tfinger.y, screen_w, screen_h, now_s,
                            uint64_t(e.tfinger.touchID));
  }
  if (e.type == SDL_EVENT_FINGER_UP || e.type == SDL_EVENT_FINGER_CANCELED) {
    return on_finger_up(int64_t(e.tfinger.fingerID), now_s, uint64_t(e.tfinger.touchID));
  }
  return false;
}

bool TouchControls::on_finger_down(int64_t finger_id, float nx, float ny, float screen_w, float screen_h, double now_s,
                                   uint64_t touch_id) {
  if (visibility_ == TouchVisibility::kOff) return false;
  nx = std::clamp(nx, 0.0f, 1.0f);
  ny = std::clamp(ny, 0.0f, 1.0f);
  last_screen_w_ = std::max(1.0f, screen_w);
  last_screen_h_ = std::max(1.0f, screen_h);
  last_update_s_ = now_s;

  // In kAuto mode, if the overlay was hidden before this tap, wake the HUD
  // cleanly without blindly firing edge-triggered quick actions (Pause/Map/Rewind/etc.),
  // while still letting immediate driving pads (steer/gas/brake) respond smoothly.
  const bool was_visible = visible(now_s);
  if (!was_visible) utility_menu_open_ = false;
  ever_touched_ = true;
  last_touch_s_ = now_s;

  const TouchLayout lay = compute_layout(last_screen_w_, last_screen_h_, safe_insets_, scale_, hud_preset_);
  TouchRect mm_safe, tach_safe;
  hud_safe_rects(last_screen_w_, last_screen_h_, mm_safe, tach_safe, safe_insets_, scale_, hud_preset_);

  Role role = Role::kNone;
  const bool ultra = hud_preset_ == TouchHudPreset::kMinimal;
  const bool utilities_visible = !ultra || utility_menu_open_;
  if (was_visible || visibility_ == TouchVisibility::kAlwaysOn) {
    if (!activate_prompt_.empty() && lay.btn_activate.contains(nx, ny)) {
      role = Role::kActivate;
      pending_actions_.activate = true;
    } else if (ultra && lay.btn_menu.contains(nx, ny)) {
      role = Role::kMenu;
      utility_menu_open_ = !utility_menu_open_;
    } else if (lay.btn_pause.contains(nx, ny)) {
      role = Role::kPause;
      pending_actions_.pause = true;
      utility_menu_open_ = false;
    } else if (utilities_visible && lay.btn_top_camera.contains(nx, ny)) {
      role = Role::kCamera;
      pending_actions_.camera = true;
      utility_menu_open_ = false;
    } else if (utilities_visible && lay.btn_top_reset.contains(nx, ny)) {
      role = Role::kReset;
      pending_actions_.reset = true;
      utility_menu_open_ = false;
    } else if (utilities_visible && lay.btn_map.contains(nx, ny)) {
      role = Role::kMap;
      pending_actions_.map = true;
      utility_menu_open_ = false;
    } else if (utilities_visible && lay.btn_camera.contains(nx, ny)) {
      role = Role::kCamera;
      pending_actions_.camera = true;
      utility_menu_open_ = false;
    } else if (utilities_visible && lay.btn_rewind.contains(nx, ny)) {
      role = Role::kRewind;
      pending_actions_.rewind = true;
      utility_menu_open_ = false;
    } else if (utilities_visible && lay.btn_radio.contains(nx, ny)) {
      role = Role::kRadio;
      pending_actions_.radio_next = true;
      utility_menu_open_ = false;
    } else if (utilities_visible && lay.btn_mode.contains(nx, ny)) {
      role = Role::kMode;
      cycle_steer_mode();  // Keep the tray open so BTN/STICK/TILT feedback is visible.
    } else if (show_shift_paddles_ && lay.shift_up.contains(nx, ny)) {
      role = Role::kShiftUp;
      pending_actions_.shift_up = true;
    } else if (show_shift_paddles_ && lay.shift_down.contains(nx, ny)) {
      role = Role::kShiftDown;
      pending_actions_.shift_down = true;
    } else if (utilities_visible && lay.btn_look.contains(nx, ny)) {
      role = Role::kLookBack;
    } else if (utilities_visible && lay.btn_reset.contains(nx, ny)) {
      role = Role::kReset;
      pending_actions_.reset = true;
      utility_menu_open_ = false;
    } else if (utilities_visible && lay.btn_photo.contains(nx, ny)) {
      role = Role::kPhoto;
      pending_actions_.photo = true;
      utility_menu_open_ = false;
    }
  }
  if (role == Role::kNone) {
    if (lay.throttle.contains(nx, ny))
      role = Role::kThrottle;
    else if (lay.brake.contains(nx, ny))
      role = Role::kBrake;
    else if (lay.handbrake.contains(nx, ny))
      role = Role::kHandbrake;
    else if (show_clutch_ && lay.clutch.contains(nx, ny))
      role = Role::kClutch;
    else if (steer_mode_ == TouchSteerMode::kButtons &&
             (lay.steer_left.contains(nx, ny) || lay.steer_right.contains(nx, ny))) {
      role = Role::kSteerButtons;
    } else if (steer_mode_ == TouchSteerMode::kThumbstick && lay.steer_zone.contains(nx, ny) &&
               !mm_safe.contains(nx, ny)) {
      role = Role::kThumbstick;
    }
  }

  // Remove any stale entry for same (touch_id, finger_id)
  fingers_.erase(std::remove_if(fingers_.begin(), fingers_.end(),
                                [&](const Finger& f) { return f.touch_id == touch_id && f.id == finger_id; }),
                 fingers_.end());
  fingers_.push_back({touch_id, finger_id, role, nx, ny, nx, ny});
  if (role != Role::kNone) {
    const int strength =
        (role == Role::kShiftUp || role == Role::kShiftDown || role == Role::kHandbrake || role == Role::kActivate) ? 2
                                                                                                                    : 1;
    trigger_haptic(strength);
  }
  recompute_output(last_screen_w_, last_screen_h_, now_s);
  return role != Role::kNone;
}

bool TouchControls::on_finger_motion(int64_t finger_id, float nx, float ny, float screen_w, float screen_h,
                                     double now_s, uint64_t touch_id) {
  if (visibility_ == TouchVisibility::kOff) return false;
  nx = std::clamp(nx, 0.0f, 1.0f);
  ny = std::clamp(ny, 0.0f, 1.0f);
  last_screen_w_ = std::max(1.0f, screen_w);
  last_screen_h_ = std::max(1.0f, screen_h);
  last_touch_s_ = now_s;
  last_update_s_ = now_s;

  const TouchLayout lay = compute_layout(last_screen_w_, last_screen_h_, safe_insets_, scale_, hud_preset_);
  for (auto& f : fingers_) {
    if (f.touch_id == touch_id && f.id == finger_id) {
      f.x = nx;
      f.y = ny;
      // Allow smooth thumb slide between GAS and BRK without lifting.
      if (f.role == Role::kThrottle && lay.brake.contains(nx, ny)) {
        f.role = Role::kBrake;
        trigger_haptic(1);
      } else if (f.role == Role::kBrake && lay.throttle.contains(nx, ny)) {
        f.role = Role::kThrottle;
        trigger_haptic(1);
      }
      recompute_output(last_screen_w_, last_screen_h_, now_s);
      return f.role != Role::kNone;
    }
  }
  return false;
}

bool TouchControls::on_finger_up(int64_t finger_id, double now_s, uint64_t touch_id) {
  if (visibility_ == TouchVisibility::kOff) return false;
  last_touch_s_ = now_s;
  last_update_s_ = now_s;
  bool consumed = false;
  for (auto it = fingers_.begin(); it != fingers_.end();) {
    if (it->touch_id == touch_id && it->id == finger_id) {
      if (it->role != Role::kNone) consumed = true;
      it = fingers_.erase(it);
    } else {
      ++it;
    }
  }
  recompute_output(last_screen_w_, last_screen_h_, now_s);
  return consumed;
}

void TouchControls::set_tilt_roll(float roll_rad, float deadzone_rad, float max_rad) {
  if (visibility_ == TouchVisibility::kOff) {
    tilt_steer_ = 0.0f;
    tilt_filtered_rad_ = 0.0f;
    tilt_filter_init_ = false;
    return;
  }
  // Adaptive low-pass filter: heavily damps small thumb-tap vibration while
  // keeping deliberate turns crisp and responsive.
  if (!tilt_filter_init_) {
    tilt_filtered_rad_ = roll_rad;
    tilt_filter_init_ = true;
  } else {
    const float delta = std::fabs(roll_rad - tilt_filtered_rad_);
    const float alpha = (delta < 0.08f) ? 0.35f : 0.90f;
    tilt_filtered_rad_ = alpha * roll_rad + (1.0f - alpha) * tilt_filtered_rad_;
  }
  const float eff_max = std::max(deadzone_rad + 0.08f, max_rad / std::clamp(tilt_sensitivity_, 0.50f, 2.00f));
  const float a = std::fabs(tilt_filtered_rad_);
  if (a <= deadzone_rad) {
    tilt_steer_ = 0.0f;
  } else {
    const float mag = std::clamp((a - deadzone_rad) / std::max(0.05f, eff_max - deadzone_rad), 0.0f, 1.0f);
    tilt_steer_ = tilt_filtered_rad_ >= 0.0f ? mag : -mag;
  }
  if (steer_mode_ == TouchSteerMode::kTilt) {
    recompute_output(last_screen_w_, last_screen_h_, last_update_s_);
  }
}

void TouchControls::notify_gamepad_input(double now_s) {
  last_gamepad_s_ = now_s;
  gamepad_connected_ = true;
  last_update_s_ = now_s;
  // Release tilt/auto-accel steering immediately when physical gamepad takes over.
  recompute_output(last_screen_w_, last_screen_h_, now_s);
}

void TouchControls::set_gamepad_connected(bool connected) {
  const bool was = gamepad_connected_;
  gamepad_connected_ = connected;
  if (was && !connected) {
    // Bluetooth gamepad disconnected: keep touch ready cleanly.
    recompute_output(last_screen_w_, last_screen_h_, last_update_s_);
  }
}

void TouchControls::update(double now_s) {
  last_update_s_ = now_s;
  if (!visible(now_s)) utility_menu_open_ = false;
  recompute_output(last_screen_w_, last_screen_h_, now_s);
}

bool TouchControls::visible(double now_s) const {
  if (visibility_ == TouchVisibility::kOff) return false;
  if (visibility_ == TouchVisibility::kAlwaysOn) return true;
  if (!ever_touched_) return false;
  // Auto-hide immediately when gamepad was used more recently than last touch.
  if (gamepad_connected_ && last_gamepad_s_ >= last_touch_s_) return false;
  return (now_s - last_touch_s_) <= kAutoHideSeconds;
}

TouchDriveOutput TouchControls::output() const {
  return out_;
}

TouchActions TouchControls::consume_actions() {
  TouchActions a = pending_actions_;
  pending_actions_ = {};
  return a;
}

void TouchControls::recompute_output(float screen_w, float screen_h, double now_s) {
  const TouchLayout lay = compute_layout(screen_w, screen_h, safe_insets_, scale_, hud_preset_);
  out_ = TouchDriveOutput{};
  if (visibility_ == TouchVisibility::kOff) return;

  const bool overlay_vis = visible(now_s);
  // Gate tilt steering strictly on visible(now_s) (never hijack gamepad or when hidden/kOff).
  const bool allow_tilt = (steer_mode_ == TouchSteerMode::kTilt) && overlay_vis;
  double steer = 0.0;
  bool steer_active = false;
  bool digital_steer = false;
  if (allow_tilt && std::fabs(tilt_steer_) > 0.01f) {
    steer = double(tilt_steer_);
    steer_active = true;
  }

  double throttle = 0.0;
  double brake = 0.0;
  double clutch = 0.0;
  bool hb = false;
  bool look_back = false;
  bool any = steer_active;

  // Iterate fingers; for simultaneous steer buttons, most-recently-pressed wins.
  for (const auto& f : fingers_) {
    if (f.role == Role::kSteerButtons) {
      any = true;
      steer_active = true;
      digital_steer = true;
      const float split_x = 0.5f * (lay.steer_left.x1 + lay.steer_right.x0);
      steer = (f.x < split_x) ? -1.0 : +1.0;
    } else if (f.role == Role::kThumbstick) {
      any = true;
      steer_active = true;
      digital_steer = false;
      constexpr float kRadius = 0.095f;
      constexpr float kDeadzone = 0.008f;  // ~8.4% inner deadzone
      const float dx = f.x - f.anchor_x;
      const float adx = std::fabs(dx);
      if (adx <= kDeadzone) {
        steer = 0.0;
      } else {
        const float mag = std::clamp((adx - kDeadzone) / (kRadius - kDeadzone), 0.0f, 1.0f);
        steer = (dx >= 0.0f) ? double(mag) : -double(mag);
      }
    } else if (f.role == Role::kThrottle) {
      any = true;
      // Smooth progressive analog pedal: bottom = 0.25 (gentle launch), top = 1.00.
      const float frac = std::clamp((lay.throttle.y1 - f.y) / std::max(0.01f, lay.throttle.h()), 0.0f, 1.0f);
      throttle = std::max(throttle, 0.25 + 0.75 * double(frac));
    } else if (f.role == Role::kBrake) {
      any = true;
      const float frac = std::clamp((lay.brake.y1 - f.y) / std::max(0.01f, lay.brake.h()), 0.0f, 1.0f);
      brake = std::max(brake, 0.25 + 0.75 * double(frac));
    } else if (f.role == Role::kHandbrake) {
      any = true;
      hb = true;
    } else if (f.role == Role::kClutch) {
      any = true;
      clutch = 1.0;
    } else if (f.role == Role::kLookBack) {
      any = true;
      look_back = true;
    }
  }

  // Auto-accelerate: holds full throttle while touch HUD is active unless braking/handbraking.
  if (auto_accelerate_ && overlay_vis && brake <= 0.01 && !hb) {
    throttle = std::max(throttle, 1.0);
    any = true;
  }

  out_.active = any;
  out_.steer_active = steer_active;
  out_.digital_steer = digital_steer;
  out_.steer = std::clamp(steer, -1.0, 1.0);
  out_.throttle = std::clamp(throttle, 0.0, 1.0);
  out_.brake = std::clamp(brake, 0.0, 1.0);
  out_.clutch = std::clamp(clutch, 0.0, 1.0);
  out_.handbrake = hb;
  out_.look_back = look_back;
}

void TouchControls::build_overlay(ui::List& l, float screen_w, float screen_h, double now_s, bool demo_active,
                                  const TouchHudViewport* vp, double fps) const {
  if (!demo_active && !visible(now_s)) return;
  float ox = 0.0f, oy = 0.0f, draw_w = screen_w, draw_h = screen_h;
  float phys_w = screen_w, phys_h = screen_h;
  if (vp && vp->phys_w > 1.0f && vp->phys_h > 1.0f) {
    const float hs = std::max(1e-4f, vp->scale);
    ox = -vp->origin_x / hs;
    oy = -vp->origin_y / hs;
    draw_w = vp->phys_w / hs;
    draw_h = vp->phys_h / hs;
    phys_w = vp->phys_w;
    phys_h = vp->phys_h;
  }
  TouchSafeInsets effective_insets = safe_insets_;
  if (vp) {
    effective_insets.left = std::clamp(std::max(effective_insets.left, vp->safe_inset_left), 0.0f, 0.15f);
    effective_insets.top = std::clamp(std::max(effective_insets.top, vp->safe_inset_top), 0.0f, 0.15f);
    effective_insets.right = std::clamp(std::max(effective_insets.right, vp->safe_inset_right), 0.0f, 0.15f);
    effective_insets.bottom = std::clamp(std::max(effective_insets.bottom, vp->safe_inset_bottom), 0.0f, 0.15f);
  }
  const TouchLayout lay = compute_layout(phys_w, phys_h, effective_insets, scale_, hud_preset_);
  const float s = std::min(draw_w / 1280.0f, draw_h / 720.0f);
  const float op = demo_active ? 1.0f : opacity_;
  const bool classic = hud_preset_ == TouchHudPreset::kClassic;
  const bool ultra = hud_preset_ == TouchHudPreset::kMinimal;
  const bool neutral = ultra || hud_preset_ == TouchHudPreset::kPerformance;
  const uint32_t hud_purple = ultra ? kHudWhite
                                    : hud_primary_ ? hud_primary_
                                                   : (classic   ? ui4::kPink
                                                      : neutral ? ui::rgba(155, 158, 174)
                                                                : kHudPurple);
  const uint32_t hud_cyan = ultra ? kHudWhite
                                  : hud_secondary_ ? hud_secondary_
                                                   : (classic   ? ui4::kBlue
                                                      : neutral ? ui::rgba(195, 199, 212)
                                                                : kHudCyan);
  if (show_fps_ && fps > 0.0) {
    const float x0 = ox + lay.performance.x0 * draw_w, y0 = oy + lay.performance.y0 * draw_h;
    const float x1 = ox + lay.performance.x1 * draw_w, y1 = oy + lay.performance.y1 * draw_h;
    const float radius = std::min(y1 - y0, x1 - x0) * (ultra ? 0.50f : 0.30f);
    l.rect(x0, y0, x1, y1, ui::fade(ultra ? ui::rgba(5, 12, 18, 105) : kHudGlass, op), radius);
    l.frame(x0, y0, x1, y1, ui::fade(hud_cyan, (ultra ? 0.30 : 0.55) * op), 1.0f * s, radius);
    std::array<char, 40> label{};
    if (ultra) {
      // D — Ultra Minimal FPS: status dot + number only, no frametime text.
      const uint32_t dot = fps >= 55.0 ? ui::rgba(70, 255, 160) : fps >= 30.0 ? ui::rgba(255, 200, 60)
                                                                               : ui::rgba(255, 70, 85);
      l.circle(x0 + 17.0f * s, (y0 + y1) * 0.5f, 4.5f * s, ui::fade(dot, op));
      std::snprintf(label.data(), label.size(), "%.0f FPS", fps);
      l.text(x0 + 29.0f * s, (y0 + y1) * 0.5f - 7.0f * s, label.data(),
             ui4::style(ui::Font::kB, 14.0f * s, ui::fade(kHudWhite, op), ui::Align::kLeft));
    } else {
      std::snprintf(label.data(), label.size(), "FPS %.0f  %.1f ms", fps, 1000.0 / fps);
      l.text((x0 + x1) * 0.5f, (y0 + y1) * 0.5f - 5.5f * s, label.data(),
             ui4::style(ui::Font::kB, 11.0f * s, ui::fade(kHudWhite, op), ui::Align::kCenter));
    }
  }

  const double steer = demo_active ? -0.45 : out_.steer;
  const double thr = demo_active ? 0.88 : out_.throttle;
  const double brk = demo_active ? 0.0 : out_.brake;
  const bool hb = demo_active ? false : out_.handbrake;

  // Steering controls (left side)
  if (steer_mode_ == TouchSteerMode::kButtons) {
    draw_touch_pad(l, lay.steer_left, ox, oy, draw_w, draw_h, "<", steer < -0.1, steer < -0.1 ? float(-steer) : 0.0f,
                   hud_purple, s, op, glow_enabled_, ultra, ultra ? 2.2f : 1.0f);
    draw_touch_pad(l, lay.steer_right, ox, oy, draw_w, draw_h, ">", steer > 0.1, steer > 0.1 ? float(steer) : 0.0f,
                   hud_purple, s, op, glow_enabled_, ultra, ultra ? 2.2f : 1.0f);
  } else if (steer_mode_ == TouchSteerMode::kThumbstick) {
    const float R = 68.0f * s * scale_;
    const float knob_r = 25.0f * s * scale_;
    const float max_travel = std::max(8.0f * s, R - knob_r * 0.65f);
    float cx = ox + (lay.steer_left.cx() + lay.steer_right.cx()) * 0.5f * draw_w;
    float cy = oy + lay.steer_left.cy() * draw_h;
    float kx = cx + float(steer) * max_travel;
    float ky = cy;
    // Match recompute_output: use the latest active thumbstick finger.
    for (auto it = fingers_.rbegin(); it != fingers_.rend(); ++it) {
      if (it->role == Role::kThumbstick) {
        cx = ox + it->anchor_x * draw_w;
        cy = oy + it->anchor_y * draw_h;
        kx = cx + float(steer) * max_travel;
        const float dy_norm = std::clamp((it->y - it->anchor_y) / 0.095f, -1.0f, 1.0f);
        ky = cy + dy_norm * (max_travel * 0.55f);
        break;
      }
    }
    l.circle(cx, cy, R, ui::rgba(16, 18, 24, uint8_t((ultra ? 58 : 130) * op)));
    l.arc(cx, cy, R, 2.2f * s, 0.0f, 6.28318f,
          ui::rgba(230, 236, 244, uint8_t((ultra ? 105 : 170) * op)));
    l.circle(kx, ky, knob_r,
             std::fabs(steer) > 0.05 ? ui::fade(ultra ? kHudWhite : ui4::kPink, (ultra ? 0.55 : 0.85) * op)
                                     : ui::rgba(220, 224, 232, uint8_t((ultra ? 105 : 165) * op)));
  } else {
    // Tilt steering indicator bar (sharp FH1 strip)
    const float tx0 = ox + lay.steer_left.x0 * draw_w;
    const float tx1 = ox + lay.steer_right.x1 * draw_w;
    const float ty0 = oy + lay.steer_left.cy() * draw_h - 14 * s;
    const float ty1 = ty0 + 28 * s;
    l.rect(tx0, ty0, tx1, ty1, ui::fade(ui4::kBrushBlack, (ultra ? 0.35 : 0.85) * op));
    l.frame(tx0, ty0, tx1, ty1, ui::fade(ultra ? kHudWhite : ui4::kPink, (ultra ? 0.45 : 1.0) * op), 1.5f * s);
    const float mid = 0.5f * (tx0 + tx1);
    const float kx = mid + float(steer) * (0.5f * (tx1 - tx0) - 10 * s);
    l.rect(kx - 4 * s, ty0 + 3 * s, kx + 4 * s, ty1 - 3 * s,
           ui::fade(ultra ? kHudWhite : ui4::kPink, (ultra ? 0.75 : 1.0) * op));
    if (!ultra)
      l.text(mid, ty0 - 18 * s, "TILT STEERING",
             ui4::style(ui::Font::kB, 11 * s, ui::fade(ui4::kYellow, op), ui::Align::kCenter));
  }

  // Right-side pedals & paddles
  draw_touch_pad(l, lay.throttle, ox, oy, draw_w, draw_h, auto_accelerate_ ? "AUTO" : "GAS", thr > 0.05, float(thr),
                 hud_cyan, s, op, glow_enabled_, ultra, ultra ? 1.15f : 1.0f);
  if (ultra) {
    const float gx = ox + lay.throttle.cx() * draw_w;
    const float gy = oy + (lay.throttle.y0 + 0.075f * scale_) * draw_h;
    l.arc(gx, gy, 27.0f * s * scale_, 2.0f * s, 2.35f, 2.35f + 3.65f * float(std::clamp(thr, 0.0, 1.0)),
          ui::fade(kHudWhite, (thr > 0.05 ? 0.72 : 0.38) * op));
  }
  draw_touch_pad(l, lay.brake, ox, oy, draw_w, draw_h, "BRK", brk > 0.05, float(brk), hud_purple, s, op, glow_enabled_,
                 ultra);
  draw_touch_pad(l, lay.handbrake, ox, oy, draw_w, draw_h, "HB", hb, hb ? 1.0f : 0.0f, hud_purple, s, op,
                 glow_enabled_, ultra);

  bool su_p = false, sd_p = false, cl_p = false, act_p = false;
  bool look_p = false, reset_p = false, photo_p = false;
  bool mode_p = false, rw_p = false, cam_p = false, rad_p = false, map_p = false, pause_p = false, menu_p = false;
  for (const auto& f : fingers_) {
    switch (f.role) {
      case Role::kShiftUp:
        su_p = true;
        break;
      case Role::kShiftDown:
        sd_p = true;
        break;
      case Role::kClutch:
        cl_p = true;
        break;
      case Role::kActivate:
        act_p = true;
        break;
      case Role::kLookBack:
        look_p = true;
        break;
      case Role::kReset:
        reset_p = true;
        break;
      case Role::kPhoto:
        photo_p = true;
        break;
      case Role::kMode:
        mode_p = true;
        break;
      case Role::kRewind:
        rw_p = true;
        break;
      case Role::kCamera:
        cam_p = true;
        break;
      case Role::kRadio:
        rad_p = true;
        break;
      case Role::kMap:
        map_p = true;
        break;
      case Role::kPause:
        pause_p = true;
        break;
      case Role::kMenu:
        menu_p = true;
        break;
      default:
        break;
    }
  }
  if (show_clutch_) {
    draw_touch_pad(l, lay.clutch, ox, oy, draw_w, draw_h, "CL", cl_p, cl_p ? 1.0f : 0.0f, hud_cyan, s, op,
                   glow_enabled_, ultra);
  }
  if (show_shift_paddles_) {
    draw_touch_pad(l, lay.shift_up, ox, oy, draw_w, draw_h, "+", su_p, su_p ? 1.0f : 0.0f, hud_cyan, s, op,
                   glow_enabled_, ultra);
    draw_touch_pad(l, lay.shift_down, ox, oy, draw_w, draw_h, "-", sd_p, sd_p ? 1.0f : 0.0f, hud_cyan, s, op,
                   glow_enabled_, ultra);
  }
  if (!activate_prompt_.empty()) {
    draw_touch_pad(l, lay.btn_activate, ox, oy, draw_w, draw_h, activate_prompt_, act_p, act_p ? 1.0f : 0.25f,
                   ultra ? kHudWhite : ui4::kPink, s, std::min(1.0f, op + 0.12f), glow_enabled_, ultra);
  }

  if (ultra) {
    // D — Ultra Minimal: ••• + pause only until the utility tray is opened.
    draw_touch_chip(l, lay.btn_menu, ox, oy, draw_w, draw_h, "...", menu_p || utility_menu_open_, kHudWhite, s, op,
                    false, true);
    draw_touch_chip(l, lay.btn_pause, ox, oy, draw_w, draw_h, "II", pause_p, kHudWhite, s, op, false, true);
    if (utility_menu_open_) {
      const float px0 = ox + (lay.btn_mode.x0 - 0.010f) * draw_w;
      const float py0 = oy + (lay.btn_mode.y0 - 0.012f) * draw_h;
      const float px1 = ox + (lay.btn_radio.x1 + 0.010f) * draw_w;
      const float py1 = oy + (lay.btn_look.y1 + 0.012f) * draw_h;
      l.rect(px0, py0, px1, py1, ui::fade(ui::rgba(5, 12, 18, 118), op), 18.0f * s);
      l.frame(px0, py0, px1, py1, ui::fade(kHudWhite, 0.28 * op), 1.0f * s, 18.0f * s);
      const char* mode_label = touch_steer_mode_name(steer_mode_);
      draw_touch_chip(l, lay.btn_mode, ox, oy, draw_w, draw_h, mode_label, mode_p, kHudWhite, s, op, false, true);
      draw_touch_chip(l, lay.btn_rewind, ox, oy, draw_w, draw_h, "RW", rw_p, kHudWhite, s, op, false, true);
      draw_touch_chip(l, lay.btn_radio, ox, oy, draw_w, draw_h, "RAD", rad_p, kHudWhite, s, op, false, true);
      draw_touch_chip(l, lay.btn_map, ox, oy, draw_w, draw_h, "MAP", map_p, kHudWhite, s, op, false, true);
      draw_touch_chip(l, lay.btn_reset, ox, oy, draw_w, draw_h, "RST", reset_p, kHudWhite, s, op, false, true);
      draw_touch_chip(l, lay.btn_photo, ox, oy, draw_w, draw_h, "PHO", photo_p, kHudWhite, s, op, false, true);
      draw_touch_chip(l, lay.btn_top_camera, ox, oy, draw_w, draw_h, "CAM", cam_p, kHudWhite, s, op, false, true);
      draw_touch_chip(l, lay.btn_top_reset, ox, oy, draw_w, draw_h, "CAR", reset_p, kHudWhite, s, op, false, true);
      draw_touch_chip(l, lay.btn_look, ox, oy, draw_w, draw_h, "LOOK", look_p, kHudWhite, s, op, false, true);
    }
  } else {
    // Neon top action bar; the original actions and bindings are unchanged.
    draw_touch_chip(l, lay.btn_mode, ox, oy, draw_w, draw_h, "BTN", mode_p, hud_purple, s, op, glow_enabled_);
    draw_touch_chip(l, lay.btn_rewind, ox, oy, draw_w, draw_h, "RW", rw_p, hud_purple, s, op, glow_enabled_);
    draw_touch_chip(l, lay.btn_camera, ox, oy, draw_w, draw_h, "CAM", cam_p, hud_cyan, s, op, glow_enabled_);
    draw_touch_chip(l, lay.btn_radio, ox, oy, draw_w, draw_h, "RAD", rad_p, hud_purple, s, op, glow_enabled_);
    draw_touch_chip(l, lay.btn_map, ox, oy, draw_w, draw_h, "MAP", map_p, hud_cyan, s, op, glow_enabled_);
    draw_touch_chip(l, lay.btn_pause, ox, oy, draw_w, draw_h, "II", pause_p, kHudWhite, s, op, glow_enabled_);
    draw_touch_chip(l, lay.btn_top_camera, ox, oy, draw_w, draw_h, "CAM", cam_p, hud_cyan, s, op, glow_enabled_);
    draw_touch_chip(l, lay.btn_top_reset, ox, oy, draw_w, draw_h, "CAR", reset_p, hud_purple, s, op, glow_enabled_);
    draw_touch_chip(l, lay.btn_look, ox, oy, draw_w, draw_h, "LOOK", look_p, hud_cyan, s, op, glow_enabled_);
    draw_touch_chip(l, lay.btn_reset, ox, oy, draw_w, draw_h, "RST", reset_p, hud_purple, s, op, glow_enabled_);
    draw_touch_chip(l, lay.btn_photo, ox, oy, draw_w, draw_h, "PHO", photo_p, hud_purple, s, op, glow_enabled_);
  }
}

AppLifecycleActions AppLifecycleState::handle_event(uint32_t sdl_event_type, bool audio_was_running) {
  AppLifecycleActions act{};
  switch (sdl_event_type) {
    case SDL_EVENT_WILL_ENTER_BACKGROUND:
      act.handled = true;
      if (!backgrounded) {
        backgrounded = true;
        ++background_count;
        act.flush_save = true;
        act.wait_gpu_idle = true;
        if (audio_was_running) {
          audio_paused_by_bg = true;
          act.pause_audio = true;
        }
      }
      break;
    case SDL_EVENT_DID_ENTER_BACKGROUND:
      act.handled = true;
      backgrounded = true;
      break;
    case SDL_EVENT_WILL_ENTER_FOREGROUND:
      act.handled = true;
      act.recreate_swapchain = true;
      break;
    case SDL_EVENT_DID_ENTER_FOREGROUND:
      act.handled = true;
      if (backgrounded) {
        backgrounded = false;
        ++foreground_count;
      }
      act.recreate_swapchain = true;
      act.reset_frame_clock = true;
      if (audio_paused_by_bg) {
        audio_paused_by_bg = false;
        act.resume_audio = true;
      }
      break;
    case SDL_EVENT_LOW_MEMORY:
      act.handled = true;
      ++low_memory_count;
      act.trim_memory = true;
      break;
    default:
      break;
  }
  return act;
}

}  // namespace carview
