// carview --drive: the on-screen HUD (speed, gear, rpm, ABS), drawn on the
// CPU into an opaque panel the renderer copies over each frame
// (Renderer::set_overlay). Ours: the game's own HUD is not specified.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <vector>

namespace carview {

struct HudState {
  double kmh = 0;        // shown as a magnitude
  int gear = 1;          // < 0 reverse, 0 neutral
  double rpm = 0;
  double redline_rpm = 7000;
  bool abs = false;
  // A line of text over the panel (the car, the picker's choice), shown in
  // upper case; empty: none.
  std::string banner;
  // The pause menu (ours): a title and its items at twice the size, above
  // the banner, the selected one marked; empty: closed.
  std::string menu_title;
  std::vector<std::string> menu;
  int menu_selected = 0;
  bool metric_units = true;  // true: km/h, false: mph
};

// The pause menu (925_PAUSE_MENU, docs/UI_SCENE_SCREENS.md): Esc or Start
// opens it on a unified scrollable list of the game's rows and engine screens
// (including CHEATS for the F10 trainer), which move with up and down and wrap;
// B resumes. MESSAGE CENTER and SPONSOR CHALLENGES open inside the menu and B
// returns from them.
struct PauseMenu {
  enum Action {
    kResume,
    kMap,
    kEvents,
    kGarage,
    kUpgrades,
    kPaint,
    kAutoshow,
    kCareer,
    kRally,
    kClub,
    kCarClub,
    kAchievements,
    kPhotoMode,
    kReplay,
    kSettings,
    kCheats,
    kReset,
    kRestartRace,
    kRestartChampionship,
    kDifficulty,
    kQuitRace,
    kQuitToTitle,
    kQuit,
    kMessageCentre,
    kSponsorChallenges,
    kMultiplayer,
    kCareerPage  // the engine's career board (MY PROFILE opens the original tree)
  };
  // What the open menu shows: its unified row list, or a screen/popup opened
  // from a row.
  // kOffline: MESSAGE CENTER offline, the NO NETWORK ACCESS popup over the
  // rows (29_message_center_offline_orig.png); kConfirm: QUIT's (and QUIT
  // RACE's) confirmation over the rows (28_quit_prompt_orig.png).
  enum class Screen { kList, kMessageCentre, kSponsorChallenges, kOffline, kConfirm, kMultiplayer };
  bool open = false;
  bool in_race = false;
  bool in_rally_world = false;
  bool can_restart_championship = false;
  // The 1000 Club and Horizon Rally packages are installed and on.
  bool has_club = false, has_rally = false;
  Screen screen = Screen::kList;
  std::string events_label;      // e.g. "COLLECT GREEN WRISTBAND!" or "RACE CENTRAL"
  std::string difficulty_label;  // e.g. "< DIFFICULTY: MED (+5%) >"
  int selected = 0;              // in rows()
  int list_selected = 0;         // the menu row kept while a subscreen is open
  int sponsor_selected = 0;      // Sponsor Challenges' selected sponsor
  Action confirm_action = kResume;  // what kConfirm's A does (kQuitToTitle, kQuitRace)
  // The selection the HUD last drew and when it changed (the cross-fade);
  // kept by the drawing side, hence mutable.
  mutable int shown_selected = -1, shown_from = -1;
  mutable double shown_at = -1e9;

  // Unified pause menu rows (925_PAUSE_MENU's Option_List, scrolled via
  // window_first): retail rows plus engine screens and CHEATS (F10 trainer),
  // with QUIT / QUIT RACE anchored at the bottom. Without a package neither
  // 1000 CLUB nor HORIZON RALLY shows anywhere (V4-22); in the Rally world
  // RALLY HUB stays reachable.
  std::vector<Action> items() const {
    if (in_race) {
      if (in_rally_world) {
        std::vector<Action> v = {kRestartRace};
        if (can_restart_championship) v.push_back(kRestartChampionship);
        for (Action a : {kSettings, kDifficulty, kCheats, kPhotoMode, kCareer, kQuitRace}) v.push_back(a);
        return v;
      }
      return {kRestartRace, kMap,    kSettings,          kDifficulty, kCheats,
              kPhotoMode,   kReplay, kSponsorChallenges, kCareer,     kQuitRace};
    }
    std::vector<Action> v = {kMap};
#ifdef __ANDROID__
    v.push_back(kMultiplayer);  // ONLINE FREEROAM is Android-only; desktop menu unchanged
#endif
    if (!in_rally_world && has_club) v.push_back(kClub);
    if (!in_rally_world && has_rally) v.push_back(kRally);
    for (Action a : {kSettings, kCheats, kPhotoMode, kMessageCentre, kSponsorChallenges, kCareer}) v.push_back(a);
    v.push_back(kEvents);
    if (in_rally_world && has_rally) v.push_back(kRally);
    for (Action a : {kGarage, kUpgrades, kPaint, kAutoshow, kCareerPage, kCarClub, kAchievements, kReplay})
      v.push_back(a);
    v.push_back(kQuitToTitle);
    return v;
  }
  std::vector<Action> rows() const { return items(); }
  Action selected_action() const {
    const auto list = rows();
    if (list.empty()) return kResume;
    return list[size_t(std::clamp(selected, 0, int(list.size()) - 1))];
  }
  std::string label(Action a) const;
  void show(bool racing = false) {
    open = true;
    in_race = racing;
    screen = Screen::kList;
    selected = 0;
    list_selected = 0;
    shown_selected = -1;
  }
  void move(int by) {
    const int n = int(rows().size());
    if (n > 0) selected = ((selected + by) % n + n) % n;
  }
  // Opens a screen from a row (MESSAGE CENTER, SPONSOR CHALLENGES).
  void open_screen(Screen s) {
    list_selected = selected;
    screen = s;
    sponsor_selected = 0;
  }
  // A popup over the rows (they stay drawn, the selection kept).
  bool popup_open() const { return open && (screen == Screen::kOffline || screen == Screen::kConfirm); }
  void open_confirm(Action a) {
    open_screen(Screen::kConfirm);
    confirm_action = a;
  }
  // B: back to the rows from a screen/popup (true), or resume (false: closes).
  bool back() {
    if (screen != Screen::kList) {
      screen = Screen::kList;
      selected = list_selected;
      return true;
    }
    open = false;
    return false;
  }
  // Notes the selection drawn at time `t` (the row cross-fade's start).
  void note_shown(double t) const {
    if (selected == shown_selected) return;
    shown_from = shown_selected;
    shown_selected = selected;
    shown_at = shown_from < 0 ? -1e9 : t;
  }
  // Fills the HUD's menu fields (nothing while closed).
  void fill(HudState& st) const;
};

// Deterministic Left-Stick -> cardinal menu direction translator with
// engage/release hysteresis, axis-dominance lock (prevents diagonal bleed),
// and initial/steady auto-repeat.
struct MenuStickNav {
  enum class Dir : int { kNone = 0, kUp, kDown, kLeft, kRight };

  double engage_threshold = 0.55;
  double release_threshold = 0.35;
  double dominance_ratio = 1.25;
  double initial_delay_s = 0.38;
  double repeat_interval_s = 0.11;

  Dir held = Dir::kNone;
  double next_fire_s = 0.0;
  bool latched_neutral = false;

  void reset() {
    held = Dir::kNone;
    next_fire_s = 0.0;
    latched_neutral = false;
  }

  void latch_until_neutral() {
    held = Dir::kNone;
    next_fire_s = 0.0;
    latched_neutral = true;
  }

  // `lx`, `ly` in [-1, 1] (SDL convention: +x right, +y down).
  Dir update(double lx, double ly, double now_s) {
    const double ax = std::fabs(lx);
    const double ay = std::fabs(ly);

    if (latched_neutral) {
      if (ax < release_threshold && ay < release_threshold) latched_neutral = false;
      return Dir::kNone;
    }

    if (held != Dir::kNone) {
      bool still_held = false;
      switch (held) {
        case Dir::kUp: still_held = (ly <= -release_threshold); break;
        case Dir::kDown: still_held = (ly >= release_threshold); break;
        case Dir::kLeft: still_held = (lx <= -release_threshold); break;
        case Dir::kRight: still_held = (lx >= release_threshold); break;
        case Dir::kNone: break;
      }
      if (!still_held) {
        held = Dir::kNone;
      } else {
        if (now_s >= next_fire_s) {
          next_fire_s = now_s + repeat_interval_s;
          return held;
        }
        return Dir::kNone;
      }
    }

    Dir cand = Dir::kNone;
    if (ay >= engage_threshold && ay >= ax * dominance_ratio) {
      cand = (ly > 0.0) ? Dir::kDown : Dir::kUp;
    } else if (ax >= engage_threshold && ax >= ay * dominance_ratio) {
      cand = (lx > 0.0) ? Dir::kRight : Dir::kLeft;
    }

    if (cand != Dir::kNone) {
      held = cand;
      next_fire_s = now_s + initial_delay_s;
      return held;
    }
    return Dir::kNone;
  }
};

struct HudImage {
  std::vector<uint8_t> rgba;  // sRGB-encoded RGBA8, opaque
  uint32_t width = 0, height = 0;
};

// `scale` is the size of one font pixel in screen pixels (1 or more).
HudImage draw_hud(const HudState& state, int scale);

// The scale for a window `height` pixels tall: the panel takes about a
// ninth of it.
int hud_scale(int height);

// The radio's popup (SPEC-RADIO "HUD"): the station's logo, the track's
// title and its artist on a pink label, right-aligned; RADIO OFF beside the
// off logo. `alpha` fades the content over the panel (the overlay is
// opaque). The logo is about 44 pixels tall at 720.
struct RadioPopupState {
  const uint8_t* logo = nullptr;  // straight-alpha RGBA, or null
  uint32_t logo_width = 0, logo_height = 0;
  std::string title, artist;
  bool off = false;
  double alpha = 1;
};
HudImage draw_radio_popup(const RadioPopupState& state, int height);

}  // namespace carview
