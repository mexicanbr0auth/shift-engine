// The pause menu drawn from the game's own scene, 925_PAUSE_MENU (the pilot
// of docs/UI_SCENE_SCREENS.md), with its two screens: Sponsor Challenges
// (H_SPONSOR_CHALLENGE_STATUS) and Message Centre (802_MESSAGE_CENTER).
#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "hud.h"
#include "scene_screen.h"

namespace carview {

struct DriveHud;
struct SponsorChallengeRow;

inline constexpr std::string_view kPauseScene = "925_PAUSE_MENU";
inline constexpr std::string_view kSponsorScene = "H_SPONSOR_CHALLENGE_STATUS";
inline constexpr std::string_view kMessageScene = "802_MESSAGE_CENTER";

// A pause row's (or extra's) text: the PauseMenu table for the retail rows,
// an engine label for the extras.
StringRef pause_row_text(PauseMenu::Action a, bool in_race);

// The strings the three screens bind (titles, help prompts, headers): every
// one is checked against the tables by the corpus test.
namespace pause_text {
inline constexpr StringRef kSelect{"HelpButtons", "IDS_Select", 0, "SELECT"};
inline constexpr StringRef kResume{"HelpButtons", "IDS_Resume", 0, "RESUME"};
inline constexpr StringRef kBack{"HelpButtons", "IDS_Back", 0, "BACK"};
inline constexpr StringRef kCollectWristband{"InGame", "IDS_CollectWristband", 0, "COLLECT {0} WRISTBAND"};
inline constexpr StringRef kCredits{"UnitStrings", "IDS_Units_Credits", 0, "{0} Cr"};
inline constexpr StringRef kSponsorTitle{"SponsorChallengeScreen", "IDS_ScreenTitle", 0, "SPONSOR CHALLENGES"};
inline constexpr StringRef kPopularityChart{"SponsorChallengeScreen", {}, 0x17D6, "POPULARITY CHART POSITION"};
inline constexpr StringRef kRank{"SponsorChallengeScreen", "IDS_Rank", 0, "RANK"};
inline constexpr StringRef kReward{"SponsorChallengeScreen", {}, 0x36B1, "REWARD"};
inline constexpr StringRef kDetails{"SponsorChallengeScreen", {}, 0xFF40, "DETAILS"};
inline constexpr StringRef kChallengeCompleted{"SponsorChallengeScreen", "IDS_ChallengeCompleted", 0,
                                               "CHALLENGE COMPLETED"};
inline constexpr StringRef kMessageTitle{"ScreenTitles", {}, 0x9864, "MESSAGE CENTER"};
inline constexpr StringRef kNoMessages{"MessageCenter", {}, 0xD6BA, "NO MESSAGES"};
inline constexpr StringRef kYouHaveNoMessages{"MessageCenter", {}, 0xEC26, "YOU HAVE NO MESSAGES"};
inline constexpr StringRef kCheckBackLater{"MessageCenter", {}, 0x27F8, "Please check back later."};
// The popups over the rows: MESSAGE CENTER offline and QUIT's confirmation
// (28_quit_prompt_orig.png: QUIT, the single-player line, A EXIT SINGLE
// PLAYER, B CANCEL).
inline constexpr StringRef kNoNetworkTitle{"LiveStrings", "IDS_Not_Connected_To_Live_PopUp_Title", 0,
                                           "NO NETWORK ACCESS"};
inline constexpr StringRef kNoNetworkBody{"LiveStrings", "IDS_Not_Connected_To_Live_PopUp_Body", 0,
                                          "This option is not available because you are not signed into Xbox LIVE."};
inline constexpr StringRef kQuitTitle{"PauseMenu", "IDS_Quit", 0, "QUIT"};
inline constexpr StringRef kQuitDesc{"PauseMenu", "IDS_QuitRace_Desc_SinglePlayer", 0,
                                     "Are you sure you want to quit Horizon single player? You will be taken back to "
                                     "the title screen."};
inline constexpr StringRef kQuitRaceTitle{"PauseMenu", "IDS_QuitRace", 0, "QUIT RACE"};
inline constexpr StringRef kQuitRaceDesc{"PauseMenu", "IDS_QuitRace_Desc_Career", 0,
                                         "Are you sure you want to quit the race and return to free roam?"};
inline constexpr StringRef kQuitRaceRallyDesc{
    "PauseMenu", "IDS_QuitRace_Desc_Rally", 0x49DC,
    "Are you sure you want to quit the race and return to the Horizon Rally menu?"};
inline constexpr StringRef kExitSinglePlayer{"HelpButtons", "IDS_Quit_QuitSinglePlayer", 0, "EXIT SINGLE PLAYER"};
inline constexpr StringRef kQuitButton{"HelpButtons", "IDS_Quit", 0, "QUIT"};
inline constexpr StringRef kCancel{"HelpButtons", "IDS_Cancel", 0, "CANCEL"};
inline constexpr StringRef kOk{"HelpButtons", "IDS_OK", 0, "OK"};
}  // namespace pause_text

// Everything the pause screens draw for one frame.
struct PauseScreenHud {
  PauseMenu::Screen screen = PauseMenu::Screen::kList;
  bool in_race = false;
  std::vector<std::string> rows;  // the current list's texts
  int selected = 0;
  int from = -1;          // the row the selection left (cross-fading out)
  double fade = 1.0;      // 0..1 of the selection cross-fade
  const std::vector<SponsorChallengeRow>* sponsors = nullptr;
  int sponsor_selected = 0;
  std::string band_texture;  // WRISTBANDS/<COLOUR>; empty: the scene's
  bool confirm_race = false;  // kConfirm asks for QUIT RACE (else QUIT)
  bool in_rally_world = false;
  bool rally_champion = false;
  std::vector<std::string> network_lines;
  int network_selection = 0;
};

// The popup over the rows (kOffline, kConfirm): its title, message and help
// prompts; false for the other screens.
bool pause_popup_text(const PauseScreenHud& ps, std::string& title, std::string& message,
                      std::vector<std::pair<std::string, std::string>>& prompts);

// Binds a scene's PlayerBar (the pause menu's, shared by H_EVENT_SUMMARY):
// the wristband objective, the car and its class, the credits.
// band_texture: the wristband's texture (empty: from the HUD), or
// kNoPlayerBarTopRow for a bar without its wristband row.
inline constexpr const char* kNoPlayerBarTopRow = "-";
void bind_player_bar(SceneScreen& sc, const DriveHud& st, const std::string& band_texture = {},
                     bool rally_mode = false, bool rally_champion = false);

// Fills `out` from the menu (the rows' texts resolved now).
void fill_pause_screen(const PauseMenu& menu, double now, PauseScreenHud& out);

// The selection cross-fade (measured on the original: about three frames)
// and the focused row's size step (MAP's text 116x38 unfocused in
// 29_message_center_offline_orig.png, 140x46 focused in 07_pause_menu_orig.png).
inline constexpr double kPauseFadeSeconds = 0.10;
inline constexpr float kPauseFocusScale = 1.21f;

// Binds a scene's PlayerBar (the pause menu's and H_MAP's share its node
// names): the wristband objective, the car and the credits. `band_texture`:
// WRISTBANDS/<COLOUR>; empty: from the HUD.
void bind_pause_player_bar(SceneScreen& sc, const DriveHud& st, const std::string& band_texture);

// Draws the pause screens over the game (null scene: nothing, false).
bool draw_pause_screen(ui::List& l, const DriveHud& st, const PauseScreenHud& ps, float w, float h);

}  // namespace carview
