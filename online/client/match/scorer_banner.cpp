// EASHL scorer banner state (online/client/match/scorer_banner.h).

#include "online/client/match/scorer_banner.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/types.h>

#include "generated/default/nhllegacy_init.h"
#include "online/client/match/goal_camera.h"
#include "online/client/netplay/sim_pass.h"
#include "online/client/profile/name_tags.h"
#include "shared/diagnostics/test_events.h"
#include "shared/gameplay/threes_score.h"
#include "shared/gameplay/arcade_threes.h"
#include "online/client/network/online.h"

REX_EXTERN(__imp__sub_83408820);
REX_EXTERN(__imp__sub_833BC458);

namespace nhl::scorer_banner {
static std::atomic<uint32_t> goal_sequence{0};
uint32_t GoalSequence() { return goal_sequence.load(std::memory_order_relaxed); }

namespace {

using Clock = std::chrono::steady_clock;

std::mutex g_mutex;
std::optional<Banner> g_latest;
// The latest cut-in, while the goal camera's hold keeps it off the screen: the card does not react yet.
bool g_shot_waiting = false, g_shot_off_scorer = false;
std::chrono::steady_clock::time_point g_latest_at;  // when g_latest was published
uint64_t g_serial = 0;
std::unordered_map<std::string, int> g_goals_this_game;  // by lowercased gamertag
// Lines fetched this game, by lowercased gamertag: the banner shows at once with them.
std::unordered_map<std::string, name_tags::OtpLine> g_lines;
std::unordered_set<std::string> g_fetching;  // lowercased gamertags whose line was asked for
// Gamertags on the ice this game: by their key (Comparable), the gamertag as written.
std::unordered_map<std::string, std::string> g_on_ice;
// The gamertag on each global player's indicator (team * 20 + roster index), "" none seen.
std::string g_player_tag[40];
bool g_was_team_play = false;
// The last goal the sim reported, so a goal handled twice (a resync) shows one banner.
uint32_t g_last_scorer = 0;
Clock::time_point g_last_goal_at;

// The game's indicator table (sub_83665BC0 fills it every frame, sub_8365FC48 hangs each
// on-ice label from it): 14 entries of 16 bytes at renderer + 3488, {float x, float y, u32
// placed (1), u32 indicator id}, x and y in -1..1 over the screen; the indicator's global
// player is the s8 at renderer + 2448 + 24 * id (the label draw's lookup).
constexpr uint32_t kIndicatorTable = 3488, kIndicatorPlayer = 2448;
// The indicator update (sub_83665BC0, r4 = view) projects a player's head the same way for each
// label: view-projection = 4 rows of 4 floats at view + 864 + 256 * u32(view + 5360); the point is
// bone 8's translation (bone matrices at *(player + 128), 64 bytes each, translation at +48) plus a
// head-room height (f32 at 0x82014BE8, added to y), w = 1, divided by w (sub_83611040).
constexpr uint32_t kViewMatrices = 864, kViewIndex = 5360, kBones = 128, kHeadBone = 8;
constexpr uint32_t kHeadRoom = 0x82014BE8;
// The scorer's player object (the goal event's +48): only to know a new goal came. Its body (the
// object with bones) comes from the same lookup the indicator update makes: vf+72 of
// sub_8289F7A0()'s object, with the global player (render thread, inside the indicator update).
std::atomic<uint32_t> g_scorer_object{0};
constexpr uint32_t kPlayers = 0x83B6DDE8, kBodyOfPlayerSlot = 72;  // sub_8289F7A0 returns *kPlayers

// r3 of the guest call fn(r3, r4), made on a copy of ctx with its own frame below the caller's.
uint32_t GuestCall(PPCContext& outer, uint8_t* base, uint32_t fn, uint32_t r3, uint32_t r4) {
  PPCContext c = outer;
  c.r1.u64 = (outer.r1.u32 - 256u) & ~15u;
  c.r3.u64 = r3;
  c.r4.u64 = r4;
  {
    PPCContext& ctx = c;  // REX_CALL_INDIRECT_FUNC calls with `ctx`
    REX_CALL_INDIRECT_FUNC(fn);
  }
  return c.r3.u32;
}
struct Placed {
  ScreenPoint at;
  Clock::time_point when;
};
std::mutex g_screen_mutex;
Placed g_screen[40];
Placed g_scorer_screen;   // under g_screen_mutex
WorldPoint g_scorer_head;  // under g_screen_mutex: that head in the rink, also while it is out of the picture
Clock::time_point g_scorer_head_at;
int g_scorer_player = -1;  // under g_screen_mutex: whose head g_scorer_screen is

bool AnyMode() {
  static const bool on = [] {
    const char* v = std::getenv("NHL_SCORER_BANNER_ANYMODE");
    return v && *v && *v != '0';
  }();
  return on;
}

// A name to compare: upper case, no spaces.
std::string Comparable(const std::string& s) {
  std::string out;
  for (unsigned char c : s)
    if (!std::isspace(c)) out += char(std::toupper(c));
  return out;
}

std::string Key(std::string s) {
  for (auto& c : s) c = char(std::tolower(static_cast<unsigned char>(c)));
  return s;
}

// Fills the banner's career line: the server counts finished games, so this game's goals go on top.
void SetLine(Banner& b, const name_tags::OtpLine& line) {
  b.games = line.games;
  b.goals = line.goals >= 0 ? line.goals + b.goals_this_game : -1;
  b.assists = line.assists;
  b.points = line.points + b.goals_this_game;
  b.level = line.level;
}

// NHL_SCORER_BANNER_LEVEL: a level for every banner (previews of the badge's tiers).
void TestLevel(Banner& b) {
  static const char* v = std::getenv("NHL_SCORER_BANNER_LEVEL");
  if (!v || !*v) return;
  static int next = 0;
  static constexpr int kCycle[] = {1, 20, 40, 60, 80, 100};
  b.level = std::string_view(v) == "cycle" ? kCycle[next++ % 6] : std::clamp(std::atoi(v), 1, 100);
}

// Asks the match server for a gamertag's career line once per game, in the background. A banner
// already up for that player gets it when it comes in. Call with g_mutex held.
void FetchLocked(const std::string& gamertag) {
  const std::string key = Key(gamertag);
  if (g_lines.count(key) || !g_fetching.insert(key).second) return;
  std::thread([gamertag, key] {
    const auto line = name_tags::FetchOtpLine(gamertag, 5000);
    std::lock_guard lock(g_mutex);
    g_fetching.erase(key);
    if (!line) return;
    g_lines[key] = *line;
    if (g_latest && Key(g_latest->gamertag) == key && g_latest->games < 0) {
      const int level = g_latest->level;
      SetLine(*g_latest, *line);
      if (std::getenv("NHL_SCORER_BANNER_LEVEL")) g_latest->level = level;  // the preview's level stays
      ++g_latest->revision;
      REXLOG_INFO("[scorer-banner] {} career line in: G {} A {} PTS {} GP {}", gamertag, g_latest->goals,
                  g_latest->assists, g_latest->points, g_latest->games);
    }
  }).detach();
}

void StartTest() {
  const char* name = std::getenv("NHL_SCORER_BANNER_TEST");
  if (!name || !*name) return;
  const char* every_env = std::getenv("NHL_SCORER_BANNER_TEST_SECONDS");
  const int every = std::max(3, every_env ? std::atoi(every_env) : 20);
  std::thread([tag = std::string(name), every] {
    for (;;) {
      std::this_thread::sleep_for(std::chrono::seconds(every));
      OnGoal(tag);
    }
  }).detach();
}

// A new EASHL game: per-game goal counts and lines start again. The UI thread notices the mode
// change (OnTextLaid), the sim's goal hook checks too, whichever comes first.
void CheckGameStart() {
  const bool team_play = nhl::online::TeamPlayGame();
  bool start = false;
  {
    std::lock_guard lock(g_mutex);
    if (team_play != g_was_team_play) {
      g_was_team_play = team_play;
      start = team_play;
    }
  }
  if (start) OnGameStart();
}

// ---- The goal, from the simulation ----
//
// sub_83408820 is the game's goal handler: the moment the puck goes in, it adds the goal to the
// teams' stats (goals for / against, the period's goals) and the players'. It finds the goal's
// event with sub_833BC458(events, &type, 0), type 34; the event holds the scorer's player object at
// +48 (in that: +48 his team, 0 home / 1 away; +57 his global index, team * 20 + roster index, into
// the 40 players at 0x83C1D278). The game's goal overlay ("NAME (N)" over "1:16   Even
// Strength Goal") comes 5 to 9 s later, after the celebration, and not at all when the
// presentation is skipped: the banner used to wait for it.
constexpr uint32_t kGoalEventType = 34;
constexpr uint32_t kGameData = 0x83BFE99C;  // +0x68 + 4 * team: the team's lineup (shared/gameplay/overtime.cpp)
thread_local bool t_in_goal = false;
thread_local bool t_goal_seen = false;

// Whether the player with roster index `roster` of `team` is a human's: the lineup holds each
// human to a roster player (shared/gameplay/overtime.cpp TeamPlayHumans).
bool HumansPlayer(uint8_t* base, int team, int roster) {
  if (team != 0 && team != 1) return false;
  const uint32_t gd = REX_LOAD_U32(kGameData);
  const uint32_t lineup = gd ? REX_LOAD_U32(gd + 0x68 + 4 * uint32_t(team)) : 0;
  for (uint32_t entry = 0; lineup && entry < 6; ++entry) {
    const uint32_t at = lineup + 48 * entry;
    if (REX_LOAD_U32(at) == 0xFFFFFFFFu) continue;
    if (int32_t(REX_LOAD_U32(at + 0x28)) == roster % 20) return true;
  }
  return false;
}

void OnSimGoal(uint8_t* base, uint32_t event, uint32_t scorer) {
  CheckGameStart();
  if (!Enabled() || (!nhl::online::TeamPlayGame() && !AnyMode())) return;
  const auto now = Clock::now();
  {
    std::lock_guard lock(g_mutex);
    if (scorer == g_last_scorer && now - g_last_goal_at < std::chrono::seconds(3)) return;
    g_last_scorer = scorer;
    g_scorer_object.store(scorer, std::memory_order_relaxed);
    g_last_goal_at = now;
  }
  const int team = int8_t(REX_LOAD_U8(scorer + 48));
  const int player = int8_t(REX_LOAD_U8(scorer + 57));  // the global player, team * 20 + roster index
  const bool human = HumansPlayer(base, team, player % 20);
  {
    std::lock_guard lock(g_screen_mutex);
    g_scorer_player = player;
    g_scorer_screen = {};
    g_scorer_head_at = {};
  }
  std::string gamertag;
  {
    std::lock_guard lock(g_mutex);
    if (player >= 0 && player < 40) gamertag = g_player_tag[player];  // the gamertag his indicator showed
  }
  // Offline tests (no gamertags): the player's number in the game.
  if (gamertag.empty() && AnyMode()) gamertag = "PLAYER " + std::to_string(player);
  REXLOG_INFO("[scorer-banner] goal: player {} (team {}{}) -> {}", player, team, human ? ", human" : "",
              gamertag.empty() ? std::string(human ? "human with no gamertag seen, no banner" : "CPU, no banner") : gamertag);
  if (AnyMode()) {
    // Probe: the goal event's words (assisters?) and the scorer's screen point.
    // The goal event: +48 the scorer, +52 / +56 the assisters (0 for none), all player objects in
    // the game heap (0xA0000000 up). Only those are read: other words are floats and flags.
    std::string assists;
    for (uint32_t off = 52; off <= 56; off += 4) {
      const uint32_t p = REX_LOAD_U32(event + off);
      if (p >= 0xA0000000u && p < 0xC0000000u)
        assists += fmt::format(" player {} (team {})", int8_t(REX_LOAD_U8(p + 57)), int8_t(REX_LOAD_U8(p + 48)));
    }
    REXLOG_INFO("[scorer-banner] probe: assists:{}", assists.empty() ? std::string(" none") : assists);
    const auto at = PlayerScreen(player);
    REXLOG_INFO("[scorer-banner] probe: scorer on screen {}", at ? fmt::format("x {:.3f} y {:.3f}", at->x, at->y) : std::string("unknown"));
  }
  if (!gamertag.empty()) OnGoal(gamertag, player);
}

}  // namespace

bool Enabled() {
  static const bool on = [] {
    const char* v = std::getenv("NHL_SCORER_BANNER");
    if (v && std::strcmp(v, "0") == 0) return false;
    StartTest();
    return true;
  }();
  return on;
}

void OnGameStart() {
  std::lock_guard lock(g_mutex);
  g_goals_this_game.clear();
  g_lines.clear();
  g_on_ice.clear();
  for (auto& t : g_player_tag) t.clear();
  g_latest.reset();
}

void NoteGamertag(const std::string& gamertag, int player) {
  if (gamertag.empty()) return;
  std::lock_guard lock(g_mutex);
  if (player >= 0 && player < 40 && g_player_tag[player] != gamertag) {
    g_player_tag[player] = gamertag;
    REXLOG_INFO("[scorer-banner] player {} is {}", player, gamertag);
  }
  if (g_on_ice.size() >= 64 || !g_on_ice.emplace(Comparable(gamertag), gamertag).second) return;
  // Ask for the line now, so a goal's banner has it at once.
  if (g_was_team_play && Enabled()) FetchLocked(gamertag);
}

void OnTextLaid(const std::string& text, float font) {
  (void)text;
  (void)font;
  if (Enabled()) CheckGameStart();
}

void LogLineup(uint8_t* base) {
  // Each team's humans by the global player the lineup holds them to, once per change: the
  // indicator's player (NoteGamertag) should be one of them.
  static std::string last;
  std::string now;
  for (int team = 0; team < 2; ++team) {
    const uint32_t gd = REX_LOAD_U32(kGameData);
    const uint32_t lineup = gd ? REX_LOAD_U32(gd + 0x68 + 4 * uint32_t(team)) : 0;
    for (uint32_t entry = 0; lineup && entry < 6; ++entry) {
      const uint32_t at = lineup + 48 * entry;
      if (REX_LOAD_U32(at) == 0xFFFFFFFFu) continue;
      const int held = int32_t(REX_LOAD_U32(at + 0x28));
      if (held >= 0 && held < 20) now += " " + std::to_string(team * 20 + held);
    }
  }
  std::lock_guard lock(g_mutex);
  if (now == last) return;
  last = now;
  REXLOG_INFO("[scorer-banner] lineup humans:{}", now.empty() ? std::string(" none") : now);
}

// The scorer's head on screen through the camera the indicators use this frame: works in every
// shot, celebration cut-ins included, and for players with no indicator (CPUs).
std::optional<ScreenPoint> ProjectHead(uint8_t* base, uint32_t view, uint32_t player_object, std::optional<WorldPoint>* world) {
  const auto f = [base](uint32_t at) {
    const uint32_t bits = REX_LOAD_U32(at);
    float v;
    std::memcpy(&v, &bits, 4);
    return v;
  };
  const auto guest = [](uint32_t p) { return p >= 0x40000000u && p < 0xC0000000u; };
  // Once per scorer: what the projection read (the goal test's log shows why a card was not placed).
  static uint32_t logged_for = 0;
  const bool log = player_object && player_object != logged_for;
  if (log) logged_for = player_object;
  if (!guest(view) || !guest(player_object)) {
    if (log) REXLOG_INFO("[scorer-banner] head: view {:08X} player {:08X} not guest pointers", view, player_object);
    return std::nullopt;
  }
  const uint32_t index = REX_LOAD_U32(view + kViewIndex);
  const uint32_t bones = REX_LOAD_U32(player_object + kBones);
  if (index > 15 || !guest(bones)) {
    if (log) REXLOG_INFO("[scorer-banner] head: view {:08X} index {} bones {:08X}: unusable", view, index, bones);
    return std::nullopt;
  }
  const uint32_t m = view + kViewMatrices + 256 * index, head = bones + 64 * kHeadBone + 48;
  const float p[4] = {f(head), f(head + 4) + f(kHeadRoom), f(head + 8), 1.0f};
  if (std::isfinite(p[0] + p[1] + p[2])) *world = WorldPoint{p[0], p[1], p[2]};
  float clip[4] = {};
  for (int row = 0; row < 4; ++row)
    for (int k = 0; k < 4; ++k) clip[k] += p[row] * f(m + 16 * row + 4 * k);
  if (log)
    REXLOG_INFO("[scorer-banner] head: view {:08X} index {} bones {:08X} head {:.2f} {:.2f} {:.2f} clip {:.3f} {:.3f} {:.3f} {:.3f}",
                view, index, bones, p[0], p[1], p[2], clip[0], clip[1], clip[2], clip[3]);
  if (!(clip[3] > 1e-4f)) return std::nullopt;  // behind the camera (or junk)
  const ScreenPoint s{clip[0] / clip[3], clip[1] / clip[3]};
  if (!(std::abs(s.x) < 4.0f && std::abs(s.y) < 4.0f)) return std::nullopt;
  return s;
}

void NoteIndicators(PPCContext& ctx, uint8_t* base, uint32_t renderer, uint32_t view) {
  if (!renderer || !Enabled()) return;
  static bool seen = false;
  if (!seen) {
    seen = true;
    REXLOG_INFO("[scorer-banner] indicator update seen (renderer {:08X} view {:08X})", renderer, view);
  }
  const auto now = Clock::now();
  // The scorer's body, while a card can be up.
  uint32_t body = 0;
  int scorer = -1;
  {
    std::lock_guard lock(g_screen_mutex);
    scorer = g_scorer_player;
  }
  {
    std::lock_guard lock(g_mutex);
    const float after = std::chrono::duration<float>(now - g_last_goal_at).count();
    if (after > kLongest) scorer = -1;
    // Play and the time right after a goal are SITCOM 4 and 5; then come a story, a replay or the faceoff.
    const uint32_t sitcom = ReadPlayState(base).sitcom;
    if (g_latest && !g_latest->over && after > 1.0f && sitcom != 4 && sitcom != 5) {
      REXLOG_INFO("[scorer-banner] celebration over {:.2f} s after the goal (state {})", after, sitcom);
      g_latest->over = true;
      ++g_latest->revision;
    }
  }
  if (scorer >= 0 && scorer < 40 && g_scorer_object.load(std::memory_order_relaxed)) {
    const uint32_t players = REX_LOAD_U32(kPlayers);
    const uint32_t vt = players ? REX_LOAD_U32(players) : 0;
    const uint32_t fn = vt >= 0x82000000u && vt < 0x84000000u ? REX_LOAD_U32(vt + kBodyOfPlayerSlot) : 0;
    if (fn >= 0x82000000u && fn < 0x84000000u) {
      static uint32_t logged_scorer = ~0u;
      if (logged_scorer != uint32_t(scorer)) REXLOG_INFO("[scorer-banner] body lookup for player {} (fn {:08X})", scorer, fn);
      body = GuestCall(ctx, base, fn, players, uint32_t(scorer));
      if (logged_scorer != uint32_t(scorer)) REXLOG_INFO("[scorer-banner] body of player {}: {:08X}", scorer, body);
      logged_scorer = uint32_t(scorer);
    }
  }
  std::optional<WorldPoint> world;
  const auto head = body ? ProjectHead(base, view, body, &world) : std::nullopt;
  std::lock_guard lock(g_screen_mutex);
  if (head) g_scorer_screen = {*head, now};
  if (world) g_scorer_head = *world, g_scorer_head_at = now;
  for (uint32_t i = 0; i < 14; ++i) {
    const uint32_t entry = renderer + kIndicatorTable + 16 * i;
    if (REX_LOAD_U32(entry + 8) != 1) continue;
    const uint32_t id = REX_LOAD_U32(entry + 12);
    if (id >= 14) continue;
    const int player = int8_t(REX_LOAD_U8(renderer + kIndicatorPlayer + 24 * id));
    if (player < 0 || player >= 40) continue;
    float xy[2];
    for (int k = 0; k < 2; ++k) {
      const uint32_t bits = REX_LOAD_U32(entry + 4 * k);
      std::memcpy(&xy[k], &bits, 4);
    }
    if (!(std::abs(xy[0]) < 4.0f && std::abs(xy[1]) < 4.0f)) continue;  // NaN or far off screen
    g_screen[player] = {{xy[0], xy[1]}, now};
  }
}

std::optional<ScreenPoint> PlayerScreen(int player) {
  if (player < 0 || player >= 40) return std::nullopt;
  std::lock_guard lock(g_screen_mutex);
  // The projected head first: it follows the scorer into every shot.
  if (player == g_scorer_player && Clock::now() - g_scorer_screen.when <= std::chrono::milliseconds(250))
    return g_scorer_screen.at;
  const Placed& p = g_screen[player];
  if (Clock::now() - p.when > std::chrono::milliseconds(250)) return std::nullopt;
  return p.at;
}

std::optional<WorldPoint> ScorerHead(int player) {
  std::lock_guard lock(g_screen_mutex);
  if (player < 0 || player != g_scorer_player || Clock::now() - g_scorer_head_at > std::chrono::milliseconds(250))
    return std::nullopt;
  return g_scorer_head;
}

void OnGoal(const std::string& gamertag, int player) {
  if (!Enabled() || gamertag.empty()) return;
  std::lock_guard lock(g_mutex);
  const std::string key = Key(gamertag);
  Banner b;
  b.serial = ++g_serial;
  b.gamertag = gamertag;
  b.player = player;
  b.goals_this_game = ++g_goals_this_game[key];
  if (const auto it = g_lines.find(key); it != g_lines.end())
    SetLine(b, it->second);
  else
    FetchLocked(gamertag);  // the banner shows now; its numbers follow
  TestLevel(b);
  REXLOG_INFO("[scorer-banner] {} scored (goal {} this game): career G {} A {} PTS {} GP {} LVL {}", gamertag,
              b.goals_this_game, b.goals, b.assists, b.points, b.games, b.level);
  g_latest = std::move(b);
  g_shot_waiting = false;
  g_latest_at = Clock::now();
}

void OnCutIn(uint8_t* base, int id, uint32_t target) {
  if (id == 0) {
    // The cut-in ended (back to the main camera): a card hidden for another player's shot returns
    // over the scorer, popping in as after any cut.
    std::lock_guard lock(g_mutex);
    if (g_shot_waiting) g_shot_off_scorer = false;
    if (!g_latest || !g_latest->off_scorer) return;
    REXLOG_INFO("[scorer-banner] cut-in ended: the card is back over the scorer");
    g_latest->off_scorer = false;
    ++g_latest->cuts;
    ++g_latest->revision;
    return;
  }
  // Whose shot: the target is a global player (team * 20 + roster index), or a player object like the
  // goal event's +48 (game heap, 0xA0000000 up; +57 its global player). Anything else counts as the
  // scorer's.
  const uint32_t scorer_object = g_scorer_object.load(std::memory_order_relaxed);
  int target_player = -1;
  if (target < 40)
    target_player = int(target);
  else if (target >= 0xA0000000u && target < 0xC0000000u)
    target_player = int8_t(REX_LOAD_U8(target + 57));
  const bool held = nhl::goal_camera::Armed();
  std::lock_guard lock(g_mutex);
  if (!g_latest) return;
  const float after = std::chrono::duration<float>(Clock::now() - g_latest_at).count();
  if (after > kLongest) return;  // not this goal's
  const bool on_scorer = target == scorer_object || target_player < 0 || target_player >= 40 ||
                         g_latest->player < 0 || target_player == g_latest->player;
  REXLOG_INFO("[scorer-banner] cut-in {} {:.2f} s after the goal on {:08X} (player {}, scorer {}): {}", id, after,
              target, target_player, g_latest->player,
              held        ? "not on screen yet, the goal camera holds"
              : on_scorer ? "the card follows the scorer into it"
                          : "another player's shot, the card hides");
  g_shot_waiting = held;
  g_shot_off_scorer = !on_scorer;
  if (held) return;
  g_latest->off_scorer = !on_scorer;
  ++g_latest->cuts;
  ++g_latest->revision;
}

void OnShotShown() {
  std::lock_guard lock(g_mutex);
  if (!std::exchange(g_shot_waiting, false) || !g_latest) return;
  REXLOG_INFO("[scorer-banner] shot on screen {:.2f} s after the goal: {}",
              std::chrono::duration<float>(Clock::now() - g_latest_at).count(),
              g_shot_off_scorer ? "another player's shot, the card hides" : "the card follows the scorer into it");
  g_latest->off_scorer = g_shot_off_scorer;
  ++g_latest->cuts;
  ++g_latest->revision;
}

std::optional<Banner> Latest() {
  std::lock_guard lock(g_mutex);
  return g_latest;
}

}  // namespace nhl::scorer_banner

// The goal handler, and inside it its lookup of the goal's event (OnSimGoal above).
extern "C" REX_FUNC(sub_833BC458) {
  const uint32_t type_ptr = ctx.r4.u32;
  const uint32_t type = type_ptr ? REX_LOAD_U32(type_ptr) : 0;
  __imp__sub_833BC458(ctx, base);
  using namespace nhl::scorer_banner;
  if (!t_in_goal || t_goal_seen || type != kGoalEventType || !ctx.r3.u32) return;
  t_goal_seen = true;
  const uint32_t scorer = REX_LOAD_U32(ctx.r3.u32 + 48);
  if (scorer >= 0x40000000u) {
    REXLOG_INFO("[scorer-banner] goal by {}'s player", int8_t(REX_LOAD_U8(scorer + 0x22C)) < 0 ? "the CPU" : "a human");
    if (nhl::online::ArcadeThrees()) nhl::arcade::Goal(base, scorer);
    nhl::goal_camera::OnGoal(base, int8_t(REX_LOAD_U8(scorer + 57)));  // his global player
    OnSimGoal(base, ctx.r3.u32, scorer);
  }
}

extern "C" REX_FUNC(sub_83408820) {
  using namespace nhl::scorer_banner;
  t_in_goal = true;
  t_goal_seen = false;
  goal_sequence.fetch_add(1, std::memory_order_relaxed);
  nhl::test_events::OnGoalHandler();
  __imp__sub_83408820(ctx, base);
  t_in_goal = false;
  if (nhl::online::ArcadeThrees()) nhl::arcade::CountGoal(base);
}
