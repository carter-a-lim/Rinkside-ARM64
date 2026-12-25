// EASHL scorer banner: when a human player scores in an EASHL game, a banner slides
// up at the bottom of the screen with their gamertag, Discord picture and career
// EASHL line (goals, assists, points, games), like Rocket League's "SCORED BY".
//
// The goal and its scorer come from the game's goal handler the moment the puck goes in
// (online/client/match/scorer_banner.cpp hooks sub_83408820); the career line from the match server's /api/players/<name>/otp
// (online/client/profile/name_tags.h FetchOtpLine, asked for as soon as a gamertag shows on the ice), which
// counts finished games only, so the goals this game has seen so far are added on top. The overlay is
// online/client/ui/nhl_scorer_banner.cpp.
//
//   NHL_SCORER_BANNER=0       off
//   NHL_SCORER_BANNER_TEST=<gamertag>  a banner for that player every 20 s (preview)
//   NHL_SCORER_BANNER_TEST_SECONDS=<n>  ... every n s instead
//   NHL_SCORER_BANNER_ANYMODE=1         every mode, any scorer (offline tests: NHL players' names)
//   NHL_SCORER_BANNER_LEVEL=<n>|cycle   every banner shows level n (previews); "cycle": 1, 20, 40,
//                                       60, 80, 100 in turn
#pragma once

#include <cstdint>
#include <optional>
#include <string>

struct PPCContext;

namespace nhl::scorer_banner {

struct Banner {
  uint64_t serial = 0;    // a new banner has a new serial
  uint32_t revision = 0;  // the same banner, updated (its career line came in)
  std::string gamertag;   // the scorer
  int goals = -1, assists = -1, points = -1, games = -1;  // career (-1: unknown)
  int level = -1;           // the scorer's player level 1..100 (-1: unknown), the card's badge
  int goals_this_game = 0;  // the scorer's goals in this game, this one counted
  int player = -1;          // the scorer's global player (team * 20 + roster index), -1 unknown
  uint32_t cuts = 0;        // camera cut-ins since the goal (celebration shots): the card jumps, not glides
  bool off_scorer = false;  // the latest cut-in is on another player (the beaten goalie): no card in that shot
  bool over = false;        // the game went on to the next thing (story, faceoff): the card stops waiting for its shot
};

// Where a player is on screen: the game's own indicator table (the point its on-ice label
// hangs from), x and y in -1..1 over the screen.
struct ScreenPoint {
  float x = 0, y = 0;
};

// The scorer's head-room point in the world (metres; y up).
struct WorldPoint {
  float x = 0, y = 0, z = 0;
};

// The longest a card stays from its goal. It is readable for kReadable of that (the overlay's hold):
// time in shots without the scorer does not count.
constexpr float kReadable = 6.0f, kLongest = 10.0f;

bool Enabled();

// The sim's goal handler fires for offline CPU goals as well as human scorers.
uint32_t GoalSequence();

// `gamertag` scored in an EASHL game: the banner shows at once, with their line when it
// was fetched already, else the line fills in when it comes.
void OnGoal(const std::string& gamertag, int player = -1);

// The camera director started cut-in `id` on `target` (vf+0xC4 sub_834677A0 r4 / r5,
// shared/gameplay/camera_director_lock.cpp): one in the seconds after a goal is a celebration shot. On the
// scorer, the card moves straight to his new place on screen instead of gliding there; on another
// player (the beaten goalie) the card stays hidden for that shot.
void OnCutIn(uint8_t* base, int id, uint32_t target);
// The goal camera's hold is over: the cut-ins it kept off the screen reach the card now.
void OnShotShown();

// A new EASHL game started: per-game goal counts start again.
void OnGameStart();

// Inputs (online/client/lobby/lobby_pictures.cpp, online/client/profile/name_tag_hooks.cpp): a text field the game lays out
// (only used to notice a new EASHL game), and a gamertag on an on-ice indicator (a scorer's
// name that is one is that player; its career line is fetched ahead of a goal).
void OnTextLaid(const std::string& text, float font);
// `player`: the global player (team * 20 + roster index) the indicator is drawn over, -1 unknown.
void NoteGamertag(const std::string& gamertag, int player = -1);
// Logs the lineup's human players when it changes (checks NoteGamertag's player numbers).
void LogLineup(uint8_t* base);

// The indicator renderer updated its table (online/client/profile/name_tag_hooks.cpp, after sub_83665BC0).
void NoteIndicators(PPCContext& ctx, uint8_t* base, uint32_t renderer, uint32_t view);
// `player`'s point on screen, when the game placed his indicator in the last quarter second.
std::optional<ScreenPoint> PlayerScreen(int player);
// The last scorer's place in the last quarter second, when `player` is him (online/client/match/goal_camera.cpp).
std::optional<WorldPoint> ScorerHead(int player);

// The banner to show now, if any (the overlay keeps it up for its own time).
std::optional<Banner> Latest();

}  // namespace nhl::scorer_banner
