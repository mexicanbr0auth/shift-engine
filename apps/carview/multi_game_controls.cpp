#include "multi_game_controls.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <string_view>
#include <chrono>

namespace carview {
namespace {

std::string to_lower_ascii(std::string_view text) {
  std::string out(text);
  for (char& c : out) {
    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  }
  return out;
}

bool name_looks_like_wheel(std::string_view name) {
  if (name.empty()) return false;
  const std::string lower = to_lower_ascii(name);
  static constexpr std::string_view kKeywords[] = {
      "wheel",      "g25",           "g27",      "g29",      "g920",     "g923",
      "t150",       "t248",          "t300",     "t500",     "t818",     "ts-pc",
      "ts-xw",      "thrustmaster",  "fanatec",  "csl dd",   "dd pro",   "moza",
      "simucube",   "simagic",       "driving force",
  };
  for (std::string_view kw : kKeywords) {
    if (lower.find(kw) != std::string::npos) return true;
  }
  return false;
}

float normalize_signed_axis(Sint16 raw) {
  if (raw <= -32767) return -1.0f;
  return std::clamp(static_cast<float>(raw) / 32767.0f, -1.0f, 1.0f);
}

float normalize_trigger_axis(Sint16 raw, float deadzone = 0.03f) {
  const float v = std::clamp(static_cast<float>(raw) / 32767.0f, 0.0f, 1.0f);
  if (v <= deadzone) return 0.0f;
  return std::clamp((v - deadzone) / (1.0f - deadzone), 0.0f, 1.0f);
}

float apply_symmetric_deadzone(float raw, float deadzone) {
  if (!std::isfinite(raw)) return 0.0f;
  const float dz = std::clamp(deadzone, 0.0f, 0.95f);
  const float mag = std::fabs(raw);
  if (mag <= dz) return 0.0f;
  const float scaled = std::clamp((mag - dz) / (1.0f - dz), 0.0f, 1.0f);
  return raw < 0.0f ? -scaled : scaled;
}

}  // namespace

float shape_analog_steer(float raw_axis, double speed_mps, float deadzone) {
  if (!std::isfinite(raw_axis)) return 0.0f;
  const float dz = std::clamp(deadzone, 0.0f, 0.95f);
  const float clamped = std::clamp(raw_axis, -1.0f, 1.0f);
  const float abs_raw = std::fabs(clamped);
  if (abs_raw <= dz) return 0.0f;

  const float mag = std::clamp((abs_raw - dz) / (1.0f - dz), 0.0f, 1.0f);
  // Smooth cubic-linear blend: fine center precision, progressive ramp to full lock.
  const float curved = 0.35f * mag + 0.65f * mag * mag * mag;

  // Speed-sensitive steering authority: 1.0 below 12 m/s, tapering smoothly to 0.45 at 85+ m/s.
  const float spd = std::isfinite(speed_mps) ? static_cast<float>(std::fabs(speed_mps)) : 0.0f;
  const float speed_t = std::clamp((spd - 12.0f) / (85.0f - 12.0f), 0.0f, 1.0f);
  const float smooth_t = speed_t * speed_t * (3.0f - 2.0f * speed_t);
  const float speed_scale = 1.0f - 0.55f * smooth_t;

  const float sign = clamped < 0.0f ? -1.0f : 1.0f;
  return std::clamp(sign * curved * speed_scale, -1.0f, 1.0f);
}

MultiGameInputHost::~MultiGameInputHost() {
  shutdown();
}

void MultiGameInputHost::init() {
  shutdown();
#if defined(__ANDROID__)
  touch_.set_visibility(TouchVisibility::kAlwaysOn);
  touch_.set_hud_preset(TouchHudPreset::kMinimal);
#endif
  if (!SDL_WasInit(SDL_INIT_GAMEPAD) && !SDL_WasInit(SDL_INIT_JOYSTICK)) {
    return;
  }

  if (SDL_WasInit(SDL_INIT_GAMEPAD)) {
    int count = 0;
    SDL_JoystickID* ids = SDL_GetGamepads(&count);
    if (ids) {
      for (int i = 0; i < count; ++i) {
        open_gamepad_by_id(ids[i]);
      }
      SDL_free(ids);
    }
  }

  if (SDL_WasInit(SDL_INIT_JOYSTICK)) {
    int jcount = 0;
    SDL_JoystickID* jids = SDL_GetJoysticks(&jcount);
    if (jids) {
      for (int i = 0; i < jcount; ++i) {
        if (!SDL_IsGamepad(jids[i])) {
          open_wheel_by_id(jids[i]);
        }
      }
      SDL_free(jids);
    }
  }
}

void MultiGameInputHost::shutdown() {
  for (auto& entry : pads_) {
    if (entry.pad) SDL_CloseGamepad(entry.pad);
  }
  pads_.clear();

  for (auto& entry : wheels_) {
    if (entry.joy) SDL_CloseJoystick(entry.joy);
  }
  wheels_.clear();

  mouse_dragging_ = false;
  stick_nav_x_ = 0;
  stick_nav_y_ = 0;
  last_hat_value_ = SDL_HAT_CENTERED;
}

void MultiGameInputHost::open_gamepad_by_id(SDL_JoystickID id) {
  if (id == 0) return;
  for (const auto& existing : pads_) {
    if (existing.id == id) return;
  }
  SDL_Gamepad* pad = SDL_OpenGamepad(id);
  if (!pad) return;

  PadEntry entry{};
  entry.id = id;
  entry.pad = pad;
  const char* raw_name = SDL_GetGamepadName(pad);
  entry.name = raw_name ? raw_name : "SDL Gamepad";
  const SDL_JoystickType jtype = SDL_GetJoystickTypeForID(id);
  entry.is_wheel = (jtype == SDL_JOYSTICK_TYPE_WHEEL) || name_looks_like_wheel(entry.name);
  pads_.push_back(std::move(entry));
}

void MultiGameInputHost::close_gamepad_by_id(SDL_JoystickID id) {
  for (auto it = pads_.begin(); it != pads_.end(); ++it) {
    if (it->id == id) {
      if (it->pad) SDL_CloseGamepad(it->pad);
      pads_.erase(it);
      return;
    }
  }
}

void MultiGameInputHost::open_wheel_by_id(SDL_JoystickID id) {
  if (id == 0) return;
  for (const auto& existing : wheels_) {
    if (existing.id == id) return;
  }
  const SDL_JoystickType jtype = SDL_GetJoystickTypeForID(id);
  const char* raw_name = SDL_GetJoystickNameForID(id);
  const std::string name = raw_name ? raw_name : "";
  if (jtype != SDL_JOYSTICK_TYPE_WHEEL && !name_looks_like_wheel(name)) {
    return;
  }

  SDL_Joystick* joy = SDL_OpenJoystick(id);
  if (!joy) return;

  WheelEntry entry{};
  entry.id = id;
  entry.joy = joy;
  entry.name = !name.empty() ? name : "Steering Wheel";
  wheels_.push_back(std::move(entry));
}

void MultiGameInputHost::close_wheel_by_id(SDL_JoystickID id) {
  for (auto it = wheels_.begin(); it != wheels_.end(); ++it) {
    if (it->id == id) {
      if (it->joy) SDL_CloseJoystick(it->joy);
      wheels_.erase(it);
      return;
    }
  }
}

const MultiGameInputHost::PadEntry* MultiGameInputHost::primary_pad() const {
  return pads_.empty() ? nullptr : &pads_.front();
}

const MultiGameInputHost::WheelEntry* MultiGameInputHost::primary_wheel() const {
  return wheels_.empty() ? nullptr : &wheels_.front();
}

bool MultiGameInputHost::has_gamepad() const {
  return !pads_.empty() || !wheels_.empty();
}

std::string MultiGameInputHost::gamepad_name() const {
  if (const auto* pad = primary_pad()) return pad->name;
  if (const auto* wheel = primary_wheel()) return wheel->name;
  return {};
}

void MultiGameInputHost::handle_event(const SDL_Event& ev, MultiGameControlActions& actions, bool shell_open) {
  if (!shell_open) {
    stick_nav_x_ = 0;
    stick_nav_y_ = 0;
    last_hat_value_ = SDL_HAT_CENTERED;
  }

  switch (ev.type) {
    case SDL_EVENT_QUIT:
    case SDL_EVENT_TERMINATING:
      actions.quit = true;
      break;

    case SDL_EVENT_GAMEPAD_ADDED:
      open_gamepad_by_id(ev.gdevice.which);
      break;

    case SDL_EVENT_GAMEPAD_REMOVED:
      close_gamepad_by_id(ev.gdevice.which);
      break;

    case SDL_EVENT_JOYSTICK_ADDED:
      if (!SDL_IsGamepad(ev.jdevice.which)) {
        open_wheel_by_id(ev.jdevice.which);
      }
      break;

    case SDL_EVENT_JOYSTICK_REMOVED:
      close_wheel_by_id(ev.jdevice.which);
      break;

    case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
      if (shell_open) {
        switch (ev.gbutton.button) {
          case SDL_GAMEPAD_BUTTON_DPAD_UP:
            actions.shell_nav = 1;  // kUp
            break;
          case SDL_GAMEPAD_BUTTON_DPAD_DOWN:
            actions.shell_nav = 2;  // kDown
            break;
          case SDL_GAMEPAD_BUTTON_DPAD_LEFT:
            actions.shell_nav = 3;  // kLeft
            break;
          case SDL_GAMEPAD_BUTTON_DPAD_RIGHT:
            actions.shell_nav = 4;  // kRight
            break;
          case SDL_GAMEPAD_BUTTON_SOUTH:  // A / Cross
          case SDL_GAMEPAD_BUTTON_START:
            actions.shell_nav = 5;  // kConfirm
            break;
          case SDL_GAMEPAD_BUTTON_EAST:  // B / Circle
            actions.shell_nav = 6;  // kBack
            break;
          case SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER:  // RB
            actions.shell_nav = 7;  // kTabNext
            break;
          case SDL_GAMEPAD_BUTTON_LEFT_SHOULDER:  // LB
            actions.shell_nav = 8;  // kTabPrev
            break;
          default:
            break;
        }
      } else {
        switch (ev.gbutton.button) {
          case SDL_GAMEPAD_BUTTON_NORTH:  // Y
            actions.cycle_camera = true;
            break;
          case SDL_GAMEPAD_BUTTON_DPAD_RIGHT:
            actions.next_radio = true;
            break;
          case SDL_GAMEPAD_BUTTON_DPAD_LEFT:
            actions.prev_radio = true;
            break;
          case SDL_GAMEPAD_BUTTON_DPAD_DOWN:
            actions.cycle_telemetry = true;
            break;
          case SDL_GAMEPAD_BUTTON_START:
            actions.toggle_pause = true;
            break;
          case SDL_GAMEPAD_BUTTON_BACK:
            actions.toggle_map_season = true;
            break;
          case SDL_GAMEPAD_BUTTON_LEFT_SHOULDER:
            actions.drive_input.shift = -1;
            break;
          case SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER:
            actions.drive_input.shift = +1;
            break;
          default:
            break;
        }
      }
      break;

    case SDL_EVENT_GAMEPAD_AXIS_MOTION:
      if (shell_open) {
        constexpr float kEngage = 0.55f;
        constexpr float kRelease = 0.30f;
        const float v = normalize_signed_axis(ev.gaxis.value);
        if (ev.gaxis.axis == SDL_GAMEPAD_AXIS_LEFTX) {
          if (v <= -kEngage && stick_nav_x_ != -1) {
            stick_nav_x_ = -1;
            actions.shell_nav = 3;  // kLeft
          } else if (v >= kEngage && stick_nav_x_ != 1) {
            stick_nav_x_ = 1;
            actions.shell_nav = 4;  // kRight
          } else if (std::fabs(v) <= kRelease) {
            stick_nav_x_ = 0;
          }
        } else if (ev.gaxis.axis == SDL_GAMEPAD_AXIS_LEFTY) {
          if (v <= -kEngage && stick_nav_y_ != -1) {
            stick_nav_y_ = -1;
            actions.shell_nav = 1;  // kUp
          } else if (v >= kEngage && stick_nav_y_ != 1) {
            stick_nav_y_ = 1;
            actions.shell_nav = 2;  // kDown
          } else if (std::fabs(v) <= kRelease) {
            stick_nav_y_ = 0;
          }
        }
      }
      break;

    case SDL_EVENT_JOYSTICK_HAT_MOTION:
      if (shell_open && !SDL_IsGamepad(ev.jhat.which)) {
        const uint8_t cur_hat = ev.jhat.value;
        const uint8_t newly_pressed = static_cast<uint8_t>(cur_hat & static_cast<uint8_t>(~last_hat_value_));
        last_hat_value_ = cur_hat;
        if ((newly_pressed & SDL_HAT_UP) != 0) {
          actions.shell_nav = 1;  // kUp
        } else if ((newly_pressed & SDL_HAT_DOWN) != 0) {
          actions.shell_nav = 2;  // kDown
        } else if ((newly_pressed & SDL_HAT_LEFT) != 0) {
          actions.shell_nav = 3;  // kLeft
        } else if ((newly_pressed & SDL_HAT_RIGHT) != 0) {
          actions.shell_nav = 4;  // kRight
        }
      }
      break;

    case SDL_EVENT_KEY_DOWN:
      if (ev.key.repeat) break;
      switch (ev.key.scancode) {
        case SDL_SCANCODE_ESCAPE:
          actions.toggle_pause = true;
          break;
        case SDL_SCANCODE_F2:
          actions.cycle_ui_screen = true;
          break;
        case SDL_SCANCODE_F1:
          actions.toggle_shell = true;
          break;
        case SDL_SCANCODE_UP:
          actions.shell_nav = 1;
          break;
        case SDL_SCANCODE_DOWN:
          actions.shell_nav = 2;
          break;
        case SDL_SCANCODE_LEFT:
          actions.shell_nav = 3;
          break;
        case SDL_SCANCODE_RIGHT:
          actions.shell_nav = 4;
          break;
        case SDL_SCANCODE_BACKSPACE:
          actions.shell_nav = 6;
          break;
        case SDL_SCANCODE_TAB:
          actions.shell_nav = ((ev.key.mod & SDL_KMOD_SHIFT) != 0) ? 8 : 7;
          break;
        case SDL_SCANCODE_F9:
          actions.toggle_mute = true;
          break;
        case SDL_SCANCODE_F5:
          actions.request_pit = true;
          break;
        case SDL_SCANCODE_F6:
          actions.toggle_photo_mode = true;
          break;
        case SDL_SCANCODE_F7:
          actions.toggle_replay = true;
          break;
        case SDL_SCANCODE_L:
          actions.cycle_braking_line = true;
          break;
        case SDL_SCANCODE_F:
          actions.photo_cycle_preset = true;
          break;
        case SDL_SCANCODE_RETURN:
          actions.photo_capture = true;
          actions.shell_nav = 5;
          break;
        case SDL_SCANCODE_C:
          actions.cycle_camera = true;
          break;
        case SDL_SCANCODE_1:
          actions.direct_camera = 0;
          break;
        case SDL_SCANCODE_2:
          actions.direct_camera = 1;
          break;
        case SDL_SCANCODE_3:
          actions.direct_camera = 2;
          break;
        case SDL_SCANCODE_4:
          actions.direct_camera = 3;
          break;
        case SDL_SCANCODE_5:
          actions.direct_camera = 4;
          break;
        case SDL_SCANCODE_6:
          actions.direct_camera = 5;
          break;
        case SDL_SCANCODE_T:
          actions.cycle_telemetry = true;
          break;
        case SDL_SCANCODE_R:
          actions.next_radio = true;
          break;
        case SDL_SCANCODE_M:
          if ((ev.key.mod & (SDL_KMOD_CTRL | SDL_KMOD_ALT | SDL_KMOD_SHIFT)) != 0) {
            actions.toggle_mute = true;
          } else {
            actions.toggle_map_season = true;
            actions.toggle_mute = true;
          }
          break;
        case SDL_SCANCODE_LEFTBRACKET:
          actions.hot_swap_car_delta -= 1;
          break;
        case SDL_SCANCODE_RIGHTBRACKET:
          actions.hot_swap_car_delta += 1;
          break;
        case SDL_SCANCODE_P:
          actions.hot_swap_track_delta -= 1;
          break;
        case SDL_SCANCODE_N:
          actions.hot_swap_track_delta += 1;
          break;
        case SDL_SCANCODE_Q:
          actions.drive_input.shift = -1;
          break;
        case SDL_SCANCODE_E:
          actions.drive_input.shift = +1;
          break;
        case SDL_SCANCODE_PAUSE:
          actions.toggle_pause = true;
          break;
        default:
          break;
      }
      break;

    case SDL_EVENT_MOUSE_BUTTON_DOWN:
      if (ev.button.which != SDL_TOUCH_MOUSEID) {
        if (shell_open) {
          mouse_dragging_ = false;
          if (ev.button.button == SDL_BUTTON_LEFT) {
            actions.mouse_x = ev.button.x;
            actions.mouse_y = ev.button.y;
            actions.mouse_clicked = true;
          }
        } else if (ev.button.button == SDL_BUTTON_LEFT || ev.button.button == SDL_BUTTON_RIGHT) {
          mouse_dragging_ = true;
        }
      }
      break;

    case SDL_EVENT_MOUSE_BUTTON_UP:
      if (ev.button.which != SDL_TOUCH_MOUSEID &&
          (ev.button.button == SDL_BUTTON_LEFT || ev.button.button == SDL_BUTTON_RIGHT)) {
        mouse_dragging_ = false;
      }
      break;

    case SDL_EVENT_MOUSE_MOTION:
      if (ev.motion.which != SDL_TOUCH_MOUSEID) {
        if (shell_open) {
          mouse_dragging_ = false;
          actions.mouse_x = ev.motion.x;
          actions.mouse_y = ev.motion.y;
          actions.mouse_moved = true;
        } else if (mouse_dragging_ || (ev.motion.state & (SDL_BUTTON_LMASK | SDL_BUTTON_RMASK)) != 0) {
          actions.orbit_yaw_delta += -ev.motion.xrel * 0.008f;
          actions.orbit_pitch_delta += ev.motion.yrel * 0.006f;
        }
      }
      break;

    case SDL_EVENT_MOUSE_WHEEL:
      if (ev.wheel.which != SDL_TOUCH_MOUSEID) {
        actions.zoom_delta += -ev.wheel.y * 0.45f;
      }
      break;

#if defined(__ANDROID__)
    case SDL_EVENT_FINGER_DOWN:
    case SDL_EVENT_FINGER_MOTION:
    case SDL_EVENT_FINGER_UP:
    case SDL_EVENT_FINGER_CANCELED: {
      if (!shell_open) {
        const double now_s =
            std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
        touch_.handle_sdl_event(ev, 1600.0f, 720.0f, now_s);
        const TouchActions ta = touch_.consume_actions();
        if (ta.pause) actions.toggle_pause = true;
        if (ta.map) actions.toggle_map_season = true;
        if (ta.camera) actions.cycle_camera = true;
        if (ta.radio_next) actions.next_radio = true;
        if (ta.photo) actions.toggle_photo_mode = true;
        if (ta.shift_up) actions.drive_input.shift = +1;
        if (ta.shift_down) actions.drive_input.shift = -1;
      } else {
        touch_.clear_fingers();
        if (ev.type == SDL_EVENT_FINGER_DOWN) {
          actions.mouse_x = ev.tfinger.x * 1600.0f;
          actions.mouse_y = ev.tfinger.y * 720.0f;
          actions.mouse_clicked = true;
          actions.mouse_moved = true;
        }
      }
      break;
    }
#endif
    default:
      break;
  }
}

void MultiGameInputHost::sample_continuous(double vehicle_speed_mps, MultiGameControlActions& actions) {
  double kb_throttle = 0.0;
  double kb_brake = 0.0;
  double kb_steer = 0.0;
  double kb_clutch = 0.0;
  bool kb_handbrake = false;

  int num_keys = 0;
  const bool* keys = SDL_GetKeyboardState(&num_keys);
  auto key_down = [keys, num_keys](SDL_Scancode sc) -> bool {
    return keys != nullptr && static_cast<int>(sc) < num_keys && keys[sc];
  };

  if (key_down(SDL_SCANCODE_W) || key_down(SDL_SCANCODE_UP)) kb_throttle = 1.0;
  if (key_down(SDL_SCANCODE_S) || key_down(SDL_SCANCODE_DOWN)) kb_brake = 1.0;
  if (key_down(SDL_SCANCODE_A) || key_down(SDL_SCANCODE_LEFT)) kb_steer -= 1.0;
  if (key_down(SDL_SCANCODE_D) || key_down(SDL_SCANCODE_RIGHT)) kb_steer += 1.0;
  if (key_down(SDL_SCANCODE_SPACE)) kb_handbrake = true;
  if (key_down(SDL_SCANCODE_LSHIFT) || key_down(SDL_SCANCODE_RSHIFT)) kb_clutch = 1.0;
  if (key_down(SDL_SCANCODE_V)) actions.look_back = true;
  if (key_down(SDL_SCANCODE_BACKSPACE)) actions.rewind_hold = true;

  double pad_throttle = 0.0;
  double pad_brake = 0.0;
  double pad_steer = 0.0;
  double pad_clutch = 0.0;
  bool pad_handbrake = false;
  bool pad_linear_steer = false;

  if (const PadEntry* entry = primary_pad(); entry && entry->pad) {
    SDL_Gamepad* pad = entry->pad;
    pad_throttle = normalize_trigger_axis(SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER));
    pad_brake = normalize_trigger_axis(SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_LEFT_TRIGGER));

    const float raw_lx = normalize_signed_axis(SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_LEFTX));
    if (entry->is_wheel) {
      pad_steer = static_cast<double>(apply_symmetric_deadzone(raw_lx, 0.01f));
      pad_linear_steer = true;
    } else {
      pad_steer = static_cast<double>(shape_analog_steer(raw_lx, vehicle_speed_mps, 0.08f));
    }

    const float rx = apply_symmetric_deadzone(normalize_signed_axis(SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_RIGHTX)), 0.14f);
    const float ry = apply_symmetric_deadzone(normalize_signed_axis(SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_RIGHTY)), 0.14f);
    if (rx != 0.0f) actions.orbit_yaw_delta += -rx * 0.045f;
    if (ry != 0.0f) actions.orbit_pitch_delta += ry * 0.035f;

    if (SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_SOUTH) || SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_EAST)) {
      pad_handbrake = true;
    }
    if (SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_WEST)) {
      pad_clutch = 1.0;
    }
    if (SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_RIGHT_STICK)) {
      actions.look_back = true;
    }
  } else if (const WheelEntry* whe = primary_wheel(); whe && whe->joy) {
    SDL_Joystick* joy = whe->joy;
    const int axes = SDL_GetNumJoystickAxes(joy);
    if (axes >= 1) {
      const float raw_steer = normalize_signed_axis(SDL_GetJoystickAxis(joy, 0));
      pad_steer = static_cast<double>(apply_symmetric_deadzone(raw_steer, 0.01f));
      pad_linear_steer = true;
    }
    if (axes >= 2) {
      // Standard combined/inverted pedal axis on racing wheels (-1 full throttle, +1 full brake when combined).
      const float pedal1 = normalize_signed_axis(SDL_GetJoystickAxis(joy, 1));
      if (axes >= 3) {
        const float pedal2 = normalize_signed_axis(SDL_GetJoystickAxis(joy, 2));
        pad_throttle = std::clamp(static_cast<double>(-pedal1), 0.0, 1.0);
        pad_brake = std::clamp(static_cast<double>(-pedal2), 0.0, 1.0);
        if (axes >= 4) {
          const float pedal3 = normalize_signed_axis(SDL_GetJoystickAxis(joy, 3));
          pad_clutch = std::clamp(static_cast<double>(-pedal3), 0.0, 1.0);
        }
      } else {
        if (pedal1 < -0.04f) pad_throttle = std::clamp(static_cast<double>(-pedal1), 0.0, 1.0);
        if (pedal1 > 0.04f) pad_brake = std::clamp(static_cast<double>(pedal1), 0.0, 1.0);
      }
    }
  }

  // Merge continuous controls while preserving discrete actions (e.g., shift) set in handle_event().
  actions.drive_input.throttle = std::clamp(std::max(kb_throttle, pad_throttle), 0.0, 1.0);
  actions.drive_input.brake = std::clamp(std::max(kb_brake, pad_brake), 0.0, 1.0);
  actions.drive_input.handbrake = kb_handbrake || pad_handbrake;
  actions.drive_input.clutch = std::clamp(std::max(kb_clutch, pad_clutch), 0.0, 1.0);

  if (std::fabs(pad_steer) > 1e-4) {
    actions.drive_input.steer = std::clamp(pad_steer, -1.0, 1.0);
    actions.drive_input.linear_steer = pad_linear_steer;
    actions.drive_input.wheel_900 = pad_linear_steer;
    actions.drive_input.input_is_keyboard = false;
  } else if (std::fabs(kb_steer) > 1e-4) {
    actions.drive_input.steer = std::clamp(kb_steer, -1.0, 1.0);
    actions.drive_input.linear_steer = false;
    actions.drive_input.input_is_keyboard = true;
  } else {
    actions.drive_input.steer = 0.0;
    actions.drive_input.linear_steer = pad_linear_steer;
    actions.drive_input.wheel_900 = pad_linear_steer;
    actions.drive_input.input_is_keyboard = !has_gamepad();
  }
#if defined(__ANDROID__)
  {
    const double now_s =
        std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
    touch_.update(now_s);
    const TouchDriveOutput to = touch_.output();
    if (to.active) {
      actions.drive_input.throttle = std::clamp(std::max(actions.drive_input.throttle, to.throttle), 0.0, 1.0);
      actions.drive_input.brake = std::clamp(std::max(actions.drive_input.brake, to.brake), 0.0, 1.0);
      actions.drive_input.clutch = std::clamp(std::max(actions.drive_input.clutch, to.clutch), 0.0, 1.0);
      actions.drive_input.handbrake = actions.drive_input.handbrake || to.handbrake;
      if (to.look_back) actions.look_back = true;
      if (to.steer_active) {
        actions.drive_input.steer = std::clamp(to.steer, -1.0, 1.0);
        actions.drive_input.linear_steer = false;
        actions.drive_input.input_is_keyboard = true;
      }
    }
  }
#endif
}

}  // namespace carview
