// Full SDL3 Gamepad + Steering Wheel + Keyboard input host for Multi-Game Titles (FH2 & FM3).
// Implements FM3-10 / FH2-08 interactive driving controls, camera orbit/zoom, hot-swap shortcuts,
// radio/telemetry toggles, and speed-sensitive analog steering curve shaping.
#pragma once

#include <SDL3/SDL.h>

#include <cstdint>
#include <string>
#include <vector>

#include "drive/vehicle.h"
#include "touch_controls.h"
#include "ui.h"

namespace carview {

struct MultiGameControlActions {
  drive::Input drive_input{};  // merged keyboard + gamepad/wheel throttle, brake, steer, handbrake, clutch, shift
  bool quit = false;
  bool cycle_camera = false;
  int direct_camera = -1;      // 0..5 from keys 1..6
  bool look_back = false;
  float orbit_yaw_delta = 0.0f;
  float orbit_pitch_delta = 0.0f;
  float zoom_delta = 0.0f;
  bool cycle_telemetry = false;
  bool next_radio = false;
  bool prev_radio = false;
  bool toggle_mute = false;
  int hot_swap_car_delta = 0;    // -1 '[', +1 ']'
  int hot_swap_track_delta = 0;  // -1 'P', +1 'N'
  bool toggle_pause = false;
  bool toggle_map_season = false;
  bool cycle_ui_screen = false;
  bool rewind_hold = false;       // Backspace or Gamepad Back/Y hold
  bool request_pit = false;       // F5: request pit stop on circuit tracks
  bool toggle_photo_mode = false; // F6: toggle free-cam Photo Mode
  bool toggle_replay = false;     // F7: toggle Replay Director with TV cams
  bool cycle_braking_line = false;  // L: cycle 3D braking line (Off/Braking/Full)
  bool photo_capture = false;     // Space/Enter in Photo Mode: capture HUD-free PNG
  bool photo_cycle_preset = false;  // F in Photo Mode: cycle color grade preset
  bool toggle_shell = false;      // F1: toggle interactive career/garage/upgrade/tuning shell
  uint8_t shell_nav = 0;          // maps cleanly to ShellNavInput (1=Up,2=Down,3=Left,4=Right,5=Confirm,6=Back,7=TabNext,8=TabPrev)
  float mouse_x = -1.0f;          // pointer X in window/framebuffer pixels when shell is open
  float mouse_y = -1.0f;          // pointer Y in window/framebuffer pixels when shell is open
  bool mouse_moved = false;       // true when SDL_EVENT_MOUSE_MOTION occurred while shell is open
  bool mouse_clicked = false;     // true when left mouse button pressed while shell is open
};

// Pure headless-testable analog steering shaper (no SDL window/device required).
// Applies inner deadzone, smooth nonlinear center-precision curve, and high-speed attenuation.
float shape_analog_steer(float raw_axis, double speed_mps, float deadzone = 0.08f);

class MultiGameInputHost {
 public:
  MultiGameInputHost() = default;
  ~MultiGameInputHost();
  MultiGameInputHost(const MultiGameInputHost&) = delete;
  MultiGameInputHost& operator=(const MultiGameInputHost&) = delete;

  // Scans connected SDL_GetGamepads() (and dedicated steering wheel joysticks) and opens the primary device.
  void init();

  // Closes all open gamepads/joysticks and clears internal transient state.
  void shutdown();

  // Handles discrete SDL3 events (gamepad hotplug/buttons, keyboard shortcuts, mouse orbit/zoom or shell pointer).
  // When `shell_open` is true, routes gamepad D-pad/stick/face/shoulder/Start to `actions.shell_nav`
  // and mouse motion/left-click to `actions.mouse_*` without clobbering driving or camera orbit controls.
  void handle_event(const SDL_Event& ev, MultiGameControlActions& actions, bool shell_open = false);

  // Samples continuous keyboard, gamepad, and steering wheel axes/buttons and merges into `actions`.
  void sample_continuous(double vehicle_speed_mps, MultiGameControlActions& actions);

  bool has_gamepad() const;
  // Android touch driving overlay (Ultra Minimal): always visible on
  // Android so multi-game titles are playable without keyboard/gamepad.
  void build_touch_overlay(ui::List& list, float screen_w, float screen_h, double now_s, double fps) const {
#if defined(__ANDROID__)
    touch_.build_overlay(list, screen_w, screen_h, now_s, false, nullptr, fps);
#else
    (void)list; (void)screen_w; (void)screen_h; (void)now_s; (void)fps;
#endif
  }
  std::string gamepad_name() const;

 private:
  struct PadEntry {
    SDL_JoystickID id = 0;
    SDL_Gamepad* pad = nullptr;
    bool is_wheel = false;
    std::string name;
  };

  struct WheelEntry {
    SDL_JoystickID id = 0;
    SDL_Joystick* joy = nullptr;
    std::string name;
  };

  void open_gamepad_by_id(SDL_JoystickID id);
  void close_gamepad_by_id(SDL_JoystickID id);
  void open_wheel_by_id(SDL_JoystickID id);
  void close_wheel_by_id(SDL_JoystickID id);
  const PadEntry* primary_pad() const;
  const WheelEntry* primary_wheel() const;

  TouchControls touch_;
  std::vector<PadEntry> pads_;
  std::vector<WheelEntry> wheels_;
  bool mouse_dragging_ = false;
  int8_t stick_nav_x_ = 0;       // -1 left, 0 neutral, +1 right (shell discrete left-stick latch)
  int8_t stick_nav_y_ = 0;       // -1 up, 0 neutral, +1 down (shell discrete left-stick latch)
  uint8_t last_hat_value_ = 0;   // previous joystick hat bitmask for discrete shell nav edges
};

}  // namespace carview
